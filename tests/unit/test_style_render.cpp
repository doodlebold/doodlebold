#include "ThreadCheck.h"
#include "core/document/LayerOps.h"
#include "core/layers/BlendOps.h"
#include "core/layers/Compositor.h"
#include "core/layers/StyleRender.h"
#include "core/selection/SelectionOps.h"

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <random>

using namespace doodlebold;
using styles::StyleCache;

namespace {

constexpr QSize kCanvas(320, 256);
constexpr QRect kPaint(100, 80, 90, 70);  // over the edges of several tiles
const QColor kPaper(200, 196, 180);
const QColor kInk(200, 90, 40);

QImage dots() {
    QImage out(5, 7, QImage::Format_ARGB32);
    for (int y = 0; y < 7; ++y)
        for (int x = 0; x < 5; ++x)
            out.setPixel(x, y, (x + y) % 3 ? 0xff30a060 : 0x80ffff20);
    return out;
}

LayerStyles everyStyle() {
    LayerStyles s;
    s.dropShadow.on = s.outerGlow.on = s.innerGlow.on = s.innerShadow.on = s.stroke.on = s.bevel.on = s.pattern.on = true;
    s.pattern.picture = PatternPicture::make(QStringLiteral("dots"), dots());
    return s;
}

// Each style alone.
std::vector<std::pair<const char*, LayerStyles>> eachStyle() {
    const LayerStyles all = everyStyle();
    std::vector<std::pair<const char*, LayerStyles>> out(7);
    out[0] = {"drop shadow", {}};
    out[0].second.dropShadow = all.dropShadow;
    out[1] = {"outer glow", {}};
    out[1].second.outerGlow = all.outerGlow;
    out[2] = {"pattern", {}};
    out[2].second.pattern = all.pattern;
    out[3] = {"inner glow", {}};
    out[3].second.innerGlow = all.innerGlow;
    out[4] = {"inner shadow", {}};
    out[4].second.innerShadow = all.innerShadow;
    out[5] = {"stroke", {}};
    out[5].second.stroke = all.stroke;
    out[6] = {"bevel", {}};
    out[6].second.bevel = all.bevel;
    return out;
}

LayerNode painted(LayerStack& stack, const QRect& r, const QColor& colour, const LayerStyles& styles = {}) {
    LayerNode n = stack.makeRaster(QStringLiteral("painted"));
    n.pixels.fill(r, colour);
    n.props.styles = styles;
    return n;
}

LayerStack onePainted(const LayerStyles& styles, const QColor& ink = kInk) {
    LayerStack stack(kCanvas);
    stack.insert(painted(stack, kPaint, ink, styles), kNoLayer, -1);
    return stack;
}

QImage shown(const LayerStack& stack, StyleCache* cache = nullptr, int level = 0) {
    QImage out(QSize(kCanvas.width() >> level, kCanvas.height() >> level), QImage::Format_RGBA8888_Premultiplied);
    std::vector<QPoint> tiles;
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 5; ++x)
            tiles.emplace_back(x, y);
    if (level == 0)
        Compositor::renderDisplayTiles(stack, tiles, CanvasBackground::fromPaper(kPaper), &out, cache);
    else
        Compositor::renderDisplayTilesReduced(stack, tiles, CanvasBackground::fromPaper(kPaper), level, &out, nullptr, cache);
    return out;
}

// The most any channel differs, and where.
struct Difference {
    int most = 0;
    QPoint at;
    double mean = 0.0;
};

Difference between(const QImage& a, const QImage& b) {
    Difference d;
    double sum = 0.0;
    for (int y = 0; y < a.height(); ++y)
        for (int x = 0; x < a.width(); ++x) {
            const QRgb p = a.pixel(x, y), q = b.pixel(x, y);
            for (const int v : {qRed(p) - qRed(q), qGreen(p) - qGreen(q), qBlue(p) - qBlue(q), qAlpha(p) - qAlpha(q)}) {
                sum += std::abs(v);
                if (std::abs(v) > d.most)
                    d = {std::abs(v), QPoint(x, y), 0.0};
            }
        }
    d.mean = sum / (3.0 * a.width() * a.height());
    return d;
}

LayerId onlyLayer(const LayerStack& s) {
    return s.root().children.front().props.id;
}

}

TEST(StyleRender, EachStyleShows) {
    const QImage plain = shown(onePainted({}));
    for (const auto& [name, styles] : eachStyle())
        EXPECT_GT(between(shown(onePainted(styles)), plain).most, 20) << name;
}

TEST(StyleRender, SwitchedOffDrawsNothing) {
    LayerStyles off = everyStyle();
    off.dropShadow.on = off.outerGlow.on = off.innerGlow.on = off.innerShadow.on = off.stroke.on = off.bevel.on = off.pattern.on = false;
    EXPECT_EQ(shown(onePainted(off)), shown(onePainted({})));
}

// The user's decision of 2026-12-23: see-through paint shows the canvas under it, not its own shadow or glow.
TEST(StyleRender, UnderPaintIsHidden) {
    QColor half = kInk;
    half.setAlphaF(0.5f);
    const QImage plain = shown(onePainted({}, half));
    for (const std::size_t which : {std::size_t{0}, std::size_t{1}}) {
        const auto [name, styles] = eachStyle()[which];
        const QImage styled = shown(onePainted(styles, half));
        EXPECT_EQ(styled.copy(kPaint), plain.copy(kPaint)) << name;
        EXPECT_GT(between(styled, plain).most, 5) << name << " shows round the paint";
    }
}

// Paint fading to nothing over a dark shadow of its own: nothing between the two is lighter than both sides of it would be.
TEST(StyleRender, NoRimAtASoftEdge) {
    LayerStyles s;
    s.dropShadow = {true, {BlendMode::Normal, 0xff000000, 100}, {false, 180}, 20, 0, 0};
    LayerStack stack(kCanvas);
    LayerNode n = painted(stack, QRect(0, 0, 120, 256), Qt::black, s);
    for (const int width : {1, 4, 12}) {
        for (int x = 0; x < width; ++x) {
            QColor c(Qt::black);
            c.setAlphaF(1.0f - (static_cast<float>(x) + 0.5f) / static_cast<float>(width));
            n.pixels.fill(QRect(120 + x, 0, 1, 256), c);
        }
        LayerStack one(kCanvas);
        one.insert(n, kNoLayer, -1);
        const QImage out = shown(one);
        for (int x = 100; x < 120 + 18; ++x)
            EXPECT_LE(qRed(out.pixel(x, 128)), 4) << "black paint fading over " << width << " px, over its black shadow, at " << x - 120;
    }
}

TEST(StyleRender, TilesAloneOrTogether) {
    const LayerStack stack = onePainted(everyStyle());
    const QImage whole = shown(stack);
    QImage alone(kCanvas, QImage::Format_RGBA8888_Premultiplied);
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 5; ++x)
            Compositor::renderDisplayTiles(stack, {QPoint(x, y)}, CanvasBackground::fromPaper(kPaper), &alone);
    EXPECT_EQ(alone, whole);
}

// A pattern has no edge to find, and reads no paint round its tiles to find one in: looking for it there once read outside the paint.
TEST(StyleRender, PatternAloneFindsNoEdges) {
    LayerStyles s;
    s.pattern = everyStyle().pattern;
    StyleCache cache;
    EXPECT_NE(shown(onePainted(s), &cache), shown(onePainted({})));
    EXPECT_EQ(cache.takeCounts().first, 0);
}

// Any styles at all are made from the paint they say they read (readsAt) and no more: more of it round them changes nothing. Under the
// address sanitizer a read outside the paint given shows too.
TEST(StyleRender, StylesReadWhatTheySay) {
    constexpr int kChoices = 128;  // which of the seven are on, a bit each
    constexpr int kStyles = thread_check::rounds(400, kChoices);  // sets of styles tried
    constexpr int kMore = 40;  // px more paint each way than they read
    constexpr int kBlobs = 6, kMostBlob = 60;  // pieces of paint, and their longest side in px: some reach a tile, some only its surround
    using S = LayerStyles;
    std::mt19937 rng(7);
    const auto below = [&](int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); };
    const auto upTo = [&](int most) { return below(3) ? below(most + 1) : below(2) * most; };  // its ends often
    for (int i = 0; i < kStyles; ++i) {
        LayerStyles s;
        const int on = i < kChoices ? i : below(kChoices);  // every choice of the seven first
        const auto light = [&] { return S::Light{false, below(2 * S::kMostAngle + 1) - S::kMostAngle}; };
        const auto shadow = [&](bool shows) {
            return S::Shadow{shows, {}, light(), upTo(S::kMostDistance), upTo(S::kMostPercent), upTo(S::kMostSize)};
        };
        s.dropShadow = shadow((on & 1) != 0);
        s.innerShadow = shadow((on & 2) != 0);
        s.outerGlow = {(on & 4) != 0, {}, upTo(S::kMostPercent), upTo(S::kMostSize), {}};
        s.innerGlow = {(on & 8) != 0, {}, upTo(S::kMostPercent), upTo(S::kMostSize), static_cast<S::GlowSource>(below(2))};
        s.stroke = {(on & 16) != 0, {}, upTo(S::kMostStroke), static_cast<LayerStyles::StrokePosition>(below(3))};
        s.bevel.on = (on & 32) != 0;
        s.bevel.style = static_cast<LayerStyles::BevelStyle>(below(5));
        s.bevel.technique = static_cast<LayerStyles::BevelTechnique>(below(3));
        s.bevel.size = upTo(S::kMostSize);
        s.bevel.soften = upTo(S::kMostSoften);
        s.bevel.light = light();
        s.pattern.on = (on & 64) != 0;
        s.pattern.picture = everyStyle().pattern.picture;
        s = s.clamped();
        const int level = below(styles::kMostReducedLevel + 1), side = Tile::kSize >> level;
        std::vector<TileCoord> coords{{below(4) - 2, below(4) - 2}};
        if (below(2))
            coords.push_back({coords[0].x + 1, coords[0].y + below(2)});
        QRect want;
        for (const TileCoord c : coords)
            want |= QRect(c.x * side, c.y * side, side, side);
        const QMargins reads = styles::readsAt(s, level);
        if (reads.isNull())
            continue;  // none on, or the pattern alone: nothing to make
        styles::Coverage more(want.marginsAdded(reads).adjusted(-kMore, -kMore, kMore, kMore));
        for (int blob = 0; blob < kBlobs; ++blob) {
            const QRect at(more.rect.left() + below(more.rect.width()), more.rect.top() + below(more.rect.height()), 1 + below(kMostBlob),
                           1 + below(kMostBlob));
            const auto solid = static_cast<std::uint16_t>(below(2) ? kChannelOne : below(kChannelOne + 1));
            const QRect in = at & more.rect;
            for (int y = in.top(); y <= in.bottom(); ++y)
                std::fill_n(more.row(y) + (in.left() - more.rect.left()), in.width(), solid);
        }
        styles::Coverage just(want.marginsAdded(reads));
        for (int y = just.rect.top(); y <= just.rect.bottom(); ++y)
            std::copy_n(more.at(just.rect.left(), y), just.rect.width(), just.row(y));
        const bool covers = below(4) != 0;
        const auto a = styles::makeTiles(s, level, just, covers, coords), b = styles::makeTiles(s, level, more, covers, coords);
        for (std::size_t c = 0; c < coords.size(); ++c) {
            ASSERT_EQ(a[c] == nullptr, b[c] == nullptr) << "styles " << on << ", number " << i;
            if (a[c]) {
                ASSERT_TRUE(a[c]->planes == b[c]->planes) << "styles " << on << ", number " << i;
            }
        }
    }
}

TEST(StyleRender, CacheNeverGoesStale) {
    StyleCache cache;
    LayerStack stack = onePainted(everyStyle());
    EXPECT_EQ(shown(stack, &cache), shown(stack));
    cache.takeCounts();
    EXPECT_EQ(shown(stack, &cache), shown(stack));
    EXPECT_EQ(cache.takeCounts().first, 0) << "nothing changed, nothing made";
    LayerNode& n = stack.root().children.front();
    n.pixels.fill(QRect(110, 90, 3, 3), Qt::blue);
    EXPECT_EQ(shown(stack, &cache), shown(stack)) << "painted on";
    n.pixels.fill(QRect(110, 90, 40, 30), Qt::transparent);
    EXPECT_EQ(shown(stack, &cache), shown(stack)) << "a hole";
    n.mask = selection::marquee(kCanvas, QPoint(90, 70), QPoint(150, 140));
    EXPECT_EQ(shown(stack, &cache), shown(stack)) << "masked";
    n.props.maskEnabled = false;
    EXPECT_EQ(shown(stack, &cache), shown(stack)) << "the mask switched off";
    n.props.mode = BlendMode::Multiply;
    EXPECT_EQ(shown(stack, &cache), shown(stack)) << "another mode";
    LayerStyles changed = everyStyle();
    changed.bevel.style = LayerStyles::BevelStyle::Emboss;
    changed.pattern.offset = {3, 1};
    n.props.styles = changed;
    EXPECT_EQ(shown(stack, &cache), shown(stack)) << "other styles";
    n.props.opacity = 40;
    EXPECT_EQ(shown(stack, &cache), shown(stack)) << "another opacity";
}

TEST(StyleRender, CacheKeepsToItsLimit) {
    constexpr std::int64_t kSmall = 200'000;
    StyleCache cache(kSmall);
    const LayerStack stack = onePainted(everyStyle());
    EXPECT_EQ(shown(stack, &cache), shown(stack));
    EXPECT_LE(cache.bytes(), kSmall);
    EXPECT_GT(cache.bytes(), 0);
    EXPECT_EQ(shown(stack, &cache), shown(stack));
    cache.clear();
    EXPECT_EQ(cache.bytes(), 0);
}

// Off the canvas and back: a shadow of paint kept past the edge falls on the canvas.
TEST(StyleRender, PaintPastTheEdgeCasts) {
    LayerStyles s;
    s.dropShadow = {true, {BlendMode::Normal, 0xff000000, 100}, {false, 180}, 40, 0, 0};
    LayerStack stack(kCanvas);
    LayerNode n = painted(stack, QRect(), kInk, s);
    n.pixels.setTile(-1, 1, TiledImage::uniformTile(TiledImage::premultiplied(kInk)));  // x -64 to -1, y 64 to 127
    stack.insert(std::move(n), kNoLayer, -1);
    EXPECT_EQ(shown(stack).pixel(20, 80), 0xff000000);
}

TEST(StyleRender, MaskShapesTheStyles) {
    LayerStyles s;
    s.stroke.on = true;
    s.stroke.paint.colour = 0xff0000ff;
    LayerStack stack = onePainted(s), cut(kCanvas);
    cut.insert(painted(cut, QRect(100, 80, 40, 70), kInk, s), kNoLayer, -1);
    stack.root().children.front().mask = selection::marquee(kCanvas, QPoint(0, 0), QPoint(139, 255));
    EXPECT_EQ(shown(stack), shown(cut)) << "a mask is to a layer's styles as if its paint were cut";
}

TEST(StyleRender, FolderCastsAsOneShape) {
    LayerStyles s = everyStyle();
    LayerStack flat(kCanvas), folder(kCanvas);
    flat.insert(painted(flat, kPaint, kInk, s), kNoLayer, -1);
    LayerNode f = folder.makeFolder(QStringLiteral("folder"));
    f.props.styles = s;
    f.props.mode = BlendMode::PassThrough;
    const LayerId id = folder.insert(std::move(f), kNoLayer, -1);
    folder.insert(painted(folder, QRect(kPaint.topLeft(), QSize(50, 70)), kInk), id, -1);
    folder.insert(painted(folder, QRect(kPaint.topLeft() + QPoint(30, 0), QSize(60, 70)), kInk), id, -1);
    EXPECT_LE(between(shown(folder), shown(flat)).most, 1) << "two layers side by side in it, one shape";
    StyleCache cache;
    EXPECT_EQ(shown(folder, &cache), shown(folder));
    folder.find(id)->children.back().pixels.fill(QRect(150, 100, 10, 10), Qt::transparent);
    EXPECT_EQ(shown(folder, &cache), shown(folder)) << "a layer in it painted on";
    folder.find(id)->children.back().props.opacity = 50;
    EXPECT_EQ(shown(folder, &cache), shown(folder)) << "a layer in it fainter";
    folder.find(id)->children.back().props.visible = false;
    EXPECT_EQ(shown(folder, &cache), shown(folder)) << "a layer in it hidden";
    folder.find(id)->children.front().props.styles = s;
    EXPECT_EQ(shown(folder, &cache), shown(folder)) << "a layer in it with styles of its own";
}

// The user's decision of 2026-12-23: a base's shading and stroke cover what is clipped to it, its pattern doesn't.
TEST(StyleRender, ClippedLayersTakeTheShading) {
    const auto over = [](const LayerStyles& s, bool clipped) {
        LayerStack stack(kCanvas);
        stack.insert(painted(stack, kPaint, kInk, s), kNoLayer, -1);
        if (clipped) {
            LayerNode c = painted(stack, QRect(0, 0, 320, 256), QColor(40, 60, 200));
            c.props.clipping = true;
            stack.insert(std::move(c), kNoLayer, -1);
        }
        return shown(stack);
    };
    const QImage plain = over({}, true);
    for (const auto& [name, styles] : eachStyle()) {
        const Difference d = between(over(styles, true).copy(kPaint), plain.copy(kPaint));
        if (std::string_view(name) == "inner glow" || std::string_view(name) == "inner shadow" || std::string_view(name) == "bevel")
            EXPECT_GT(d.most, 20) << name << " covers the clipped layer";
        else
            EXPECT_EQ(d.most, 0) << name << " lies under it, or outside";
    }
}

TEST(StyleRender, ClippedStylesStayInTheBase) {
    LayerStack stack = onePainted({});
    const QImage plain = shown(stack);
    LayerNode c = painted(stack, QRect(170, 100, 60, 20), QColor(40, 60, 200), everyStyle());
    c.props.clipping = true;
    stack.insert(std::move(c), kNoLayer, -1);
    const QImage out = shown(stack);
    for (int y = 0; y < kCanvas.height(); ++y)
        for (int x = 0; x < kCanvas.width(); ++x)
            ASSERT_TRUE(kPaint.contains(x, y) || out.pixel(x, y) == plain.pixel(x, y)) << x << ", " << y;
    EXPECT_GT(between(out.copy(150, 90, 15, 40), plain.copy(150, 90, 15, 40)).most, 5) << "its glow and shadow show on the base";
}

TEST(StyleRender, OpacityFadesTheWhole) {
    LayerStack stack = onePainted(everyStyle());
    const QImage full = shown(stack), none = shown(LayerStack(kCanvas));
    stack.find(onlyLayer(stack))->props.opacity = 50;
    const QImage half = shown(stack);
    for (int y = 60; y < 200; y += 3)
        for (int x = 80; x < 240; x += 3)
            ASSERT_NEAR(qGreen(half.pixel(x, y)), (qGreen(full.pixel(x, y)) + qGreen(none.pixel(x, y))) / 2.0, 1.01) << x << ", " << y;
}

// The quick spans for Normal, Multiply and Screen draw what the general ones do (Linear Burn's neighbours go through those).
TEST(StyleRender, QuickModesMatchTheGeneral) {
    std::vector<std::uint16_t> plane(64);
    std::vector<float> below(64 * 4);
    for (std::size_t i = 0; i < 64; ++i) {
        plane[i] = static_cast<std::uint16_t>(i * 1040);
        const float a = static_cast<float>(i % 8) / 7.0f;
        below[i * 4] = 0.9f * a, below[i * 4 + 1] = 0.4f * a, below[i * 4 + 2] = 0.1f * a, below[i * 4 + 3] = a;
    }
    for (const BlendMode mode : {BlendMode::Normal, BlendMode::Multiply, BlendMode::Screen}) {
        LayerNode n;
        LayerStyles s;
        s.dropShadow.on = s.innerShadow.on = true;
        s.dropShadow.paint = s.innerShadow.paint = {mode, 0xff4080c0, 100};
        n.props.styles = s;
        std::vector<float> flat(64 * 4);
        for (std::size_t i = 0; i < 64; ++i) {
            const float k = static_cast<float>(plane[i]) * kChannelToFloat;
            flat[i * 4] = 0x40 / 255.0f * k, flat[i * 4 + 1] = 0x80 / 255.0f * k, flat[i * 4 + 2] = 0xc0 / 255.0f * k, flat[i * 4 + 3] = k;
        }
        auto under = std::make_shared<styles::StyleTile>(), inside = std::make_shared<styles::StyleTile>();
        under->planes[styles::DropShadowPlane] = plane;
        inside->planes[styles::InnerShadowPlane] = plane;
        std::vector<float> quick = below, general = below;
        styles::lay(n, {under, nullptr}, nullptr, nullptr, quick.data(), 64);
        blend::blendSpan(mode, flat.data(), 1.0f, general.data(), 64);
        std::vector<float> clipped = below, clippedGeneral = below, laid(64 * 4), nothing(64 * 4);
        styles::lay(n, {inside, nullptr}, clipped.data(), nullptr, laid.data(), 64);
        blend::clipSpan(mode, flat.data(), 1.0f, nullptr, clippedGeneral.data(), 64);
        for (std::size_t i = 0; i < 64 * 4; ++i) {
            ASSERT_NEAR(quick[i], general[i], 1e-5f) << "mode " << int(mode) << " value " << i;
            ASSERT_NEAR(laid[i], clippedGeneral[i], 1e-5f) << "clipped, mode " << int(mode) << " value " << i;
        }
    }
}

TEST(StyleRender, FlattenKeepsTheShadow) {
    const LayerStack stack = onePainted(everyStyle());
    const TiledImage flat = Compositor::flatten({&stack.root().children.front()}, kCanvas);
    EXPECT_GT(flat.pixel(kPaint.right() + 8, kPaint.bottom() + 8)[3], 0) << "in tiles the paint doesn't touch, too";
    DocumentState s;
    s.layers = stack;
    s.current = onlyLayer(stack);
    ASSERT_TRUE(layer_ops::rasterize(s, s.current).ok());
    EXPECT_FALSE(s.layers.find(s.current)->props.styles);
    EXPECT_TRUE(s.layers.find(s.current)->pixels.pixel(kPaint.right() + 8, kPaint.bottom() + 8)[3] > 0);
}

// Black in Multiply is laid over transparency exactly as black in Normal, so the usual shadow survives being painted in.
TEST(StyleRender, RasterizeLooksTheSame) {
    LayerStyles s;
    s.dropShadow.on = s.stroke.on = true;
    LayerStack stack = onePainted(s);
    const QImage before = shown(stack);
    DocumentState state;
    state.layers = stack;
    ASSERT_TRUE(layer_ops::rasterize(state, onlyLayer(stack)).ok());
    EXPECT_LE(between(shown(state.layers), before).most, 1);
}
