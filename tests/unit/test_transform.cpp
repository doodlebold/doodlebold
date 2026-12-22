#include "core/document/Document.h"
#include "core/document/TransformSession.h"
#include "core/transform/Lift.h"
#include "core/util/CpuCores.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <numbers>
#include <optional>
#include <type_traits>
#include <vector>

using namespace doodlebold;
using namespace doodlebold::transform;

namespace {

constexpr int kOne = kChannelOne;
const QSize kCanvas(200, 150);

const Interpolation kAllModes[] = {Interpolation::Nearest, Interpolation::Bilinear, Interpolation::Bicubic, Interpolation::Lanczos2,
                                   Interpolation::Lanczos3};

TiledImage pattern() {
    TiledImage img(kCanvas);
    for (int y = 20; y < 70; ++y)
        for (int x = 30; x < 110; ++x) {
            Tile* t = img.writableTile(x / Tile::kSize, y / Tile::kSize);
            Channel* p = t->at(x % Tile::kSize, y % Tile::kSize);
            const int a = 6000 + ((x * 37 + y * 91) % 10000);
            p[3] = static_cast<Channel>(a);
            p[0] = static_cast<Channel>(a * ((x * 5) % 100) / 100);
            p[1] = static_cast<Channel>(a * ((y * 7) % 100) / 100);
            p[2] = static_cast<Channel>(a * ((x + y) % 100) / 100);
        }
    return img;
}

const QRect kPatternBox(30, 20, 80, 50);

long long alphaSum(const TiledImage& img) {
    long long s = 0;
    for (int y = 0; y < img.size().height(); ++y)
        for (int x = 0; x < img.size().width(); ++x)
            s += img.pixel(x, y)[3];
    return s;
}

bool same(const TiledImage& a, const TiledImage& b) {
    for (int y = 0; y < a.size().height(); ++y)
        for (int x = 0; x < a.size().width(); ++x)
            if (a.pixel(x, y) != b.pixel(x, y))
                return false;
    return true;
}

TiledImage solid(const QRect& r, const QColor& c) {
    TiledImage img(kCanvas);
    img.fill(r, c);
    return img;
}

}

TEST(Transform, InteractiveQualityNeverExceedsFinal) {
    using I = Interpolation;
    EXPECT_EQ(interactiveQuality(I::Bicubic, I::Bilinear, I::Nearest, false), I::Bilinear);
    EXPECT_EQ(interactiveQuality(I::Bicubic, I::Bilinear, I::Nearest, true), I::Nearest);
    EXPECT_EQ(interactiveQuality(I::Nearest, I::Lanczos3, I::Lanczos3, true), I::Nearest);
    EXPECT_EQ(interactiveQuality(I::Lanczos3, I::Lanczos3, I::Bicubic, false), I::Lanczos3);
}

TEST(Transform, IdentityIsExact) {
    const TiledImage src = pattern();
    for (const Interpolation m : kAllModes)
        EXPECT_TRUE(same(resample(src, kPatternBox, Quad::of(kPatternBox), m), src)) << int(m);
}

TEST(Transform, WholePixelMoveIsExact) {
    const TiledImage src = pattern();
    const QPoint by(37, 41);
    for (const Interpolation m : kAllModes) {
        const TiledImage got = resample(src, kPatternBox, Quad::of(QRectF(kPatternBox.translated(by))), m);
        for (int y = 0; y < kCanvas.height(); ++y)
            for (int x = 0; x < kCanvas.width(); ++x)
                ASSERT_EQ(got.pixel(x, y), src.pixel(x - by.x(), y - by.y())) << int(m) << " at " << x << "," << y;
    }
}

TEST(Transform, NearestEnlargementRepeatsEachPixel) {
    const TiledImage src = pattern();
    const TiledImage big = resample(src, kPatternBox, Quad::of(QRectF(30, 20, 160, 100)), Interpolation::Nearest);
    for (int y = 0; y < 100; ++y)
        for (int x = 0; x < 160; ++x)
            ASSERT_EQ(big.pixel(30 + x, 20 + y), src.pixel(30 + x / 2, 20 + y / 2)) << x << "," << y;
    EXPECT_EQ(big.pixel(190, 50)[3], 0);
}

TEST(Transform, FlatColourStaysFlat) {
    const TiledImage src = solid(QRect(20, 20, 60, 40), QColor(200, 100, 50));
    const auto want = src.pixel(30, 30);
    const QRectF targets[] = {QRectF(20, 20, 107, 71), QRectF(30, 30, 20, 13), QRectF(20, 20, 60, 41)};
    for (const Interpolation m : kAllModes)
        for (const QRectF& t : targets) {
            const TiledImage out = resample(src, QRect(20, 20, 60, 40), Quad::of(t), m);
            const int cx = int(t.center().x()), cy = int(t.center().y());
            for (int dy = -3; dy <= 3; ++dy)
                for (int dx = -3; dx <= 3; ++dx) {
                    const auto p = out.pixel(cx + dx, cy + dy);
                    for (int c = 0; c < 4; ++c)
                        ASSERT_NEAR(p[std::size_t(c)], want[std::size_t(c)], 2) << int(m);
                }
        }
}

TEST(Transform, ADeformedQuadFollowsTheBilinearMap) {
    const TiledImage src = solid(QRect(20, 20, 40, 40), Qt::white);
    Quad q;
    q.corner = {QPointF(20, 20), QPointF(100, 20), QPointF(100, 100), QPointF(20, 60)};
    const TiledImage out = resample(src, QRect(20, 20, 40, 40), q, Interpolation::Bilinear);
    EXPECT_EQ(out.pixel(60, 40)[3], kOne);
    EXPECT_EQ(out.pixel(90, 90)[3], kOne);
    EXPECT_EQ(out.pixel(30, 90)[3], 0);
    EXPECT_EQ(out.pixel(105, 50)[3], 0);
    EXPECT_NEAR(double(alphaSum(out)) / kOne, 4800.0, 40.0);
}

TEST(Transform, ZeroPerspectiveIsBilinear) {
    TiledImage src(kCanvas);
    for (int y = 20; y < 60; ++y)
        src.fill(QRect(20, y, 40, 1), QColor(y * 4 % 256, 80, 200));
    Quad q;
    q.corner = {QPointF(30, 20), QPointF(110, 30), QPointF(90, 100), QPointF(20, 90)};
    const TiledImage flat = resample(src, QRect(20, 20, 40, 40), q, Interpolation::Bilinear, 0.0);
    const TiledImage same0 = resample(src, QRect(20, 20, 40, 40), q, Interpolation::Bilinear, 0.0);
    const TiledImage deep = resample(src, QRect(20, 20, 40, 40), q, Interpolation::Bilinear, 1.0);
    EXPECT_TRUE(same(flat, same0));
    EXPECT_FALSE(same(flat, deep));
    EXPECT_NEAR(double(alphaSum(flat)), double(alphaSum(deep)), double(alphaSum(flat)) * 0.01);
}

TEST(Transform, DegenerateQuadGivesAnEmptyResult) {
    const TiledImage src = pattern();
    Quad q;
    q.corner = {QPointF(50, 50), QPointF(90, 50), QPointF(130, 50), QPointF(10, 50)};
    EXPECT_TRUE(resample(src, kPatternBox, q, Interpolation::Bilinear).isEmpty());
}

// A selection goes through the same resampler as the layer's pixels, in the same quality, so its edge lands where the pixels'
// does, as soft as theirs.
TEST(Transform, MasksShareTheResampler) {
    SelectionMask m = selection::marquee(kCanvas, QPoint(30, 20), QPoint(69, 59));
    const TiledImage layer = solid(QRect(30, 20, 40, 40), Qt::black);
    const QPointF centre(50, 50);
    const Quad turned = Quad::of(QRectF(10, 10, 80, 80))
                            .transformed(QTransform().translate(centre.x(), centre.y()).rotate(30).translate(-centre.x(), -centre.y()));
    for (const Interpolation q : kAllModes) {
        const SelectionMask big = resample(m, QRect(30, 20, 40, 40), Quad::of(QRectF(10, 10, 80, 80)), q);
        if (q == Interpolation::Nearest)
            EXPECT_EQ(big.bounds(true), QRect(10, 10, 80, 80));
        EXPECT_EQ(big.at(50, 50), SelectionMask::kOne) << int(q);
        const TiledImage bigLayer = resample(layer, QRect(30, 20, 40, 40), Quad::of(QRectF(10, 10, 80, 80)), q);
        EXPECT_TRUE(selection::fromLayerAlpha(bigLayer) == big) << int(q);
        EXPECT_TRUE(selection::fromLayerAlpha(resample(layer, QRect(30, 20, 40, 40), turned, q)) ==
                    resample(m, QRect(30, 20, 40, 40), turned, q))
            << int(q);
    }
}

// Under a smooth quality a turned selection's edge holds part coverage, as the pixels' does; Nearest's is all or nothing.
TEST(Transform, SelectionEdgeFollowsQuality) {
    const SelectionMask m = selection::marquee(kCanvas, QPoint(30, 20), QPoint(109, 69));
    const QPointF centre = QRectF(kPatternBox).center();
    const Quad turned = Quad::of(QRectF(kPatternBox))
                            .transformed(QTransform().translate(centre.x(), centre.y()).rotate(30).translate(-centre.x(), -centre.y()));
    for (const Interpolation q : kAllModes) {
        const SelectionMask out = resample(m, kPatternBox, turned, q);
        int part = 0;
        for (int y = 0; y < kCanvas.height(); ++y)
            for (int x = 0; x < kCanvas.width(); ++x)
                part += out.at(x, y) > 0 && out.at(x, y) < SelectionMask::kOne ? 1 : 0;
        if (q == Interpolation::Nearest)
            EXPECT_EQ(part, 0);
        else
            EXPECT_GE(part, 2 * (kPatternBox.width() + kPatternBox.height())) << int(q) << ": the whole outline is soft";
    }
}

TEST(Transform, MovedAreaTurnsAboutTheCentre) {
    const QRect a(10, 20, 50, 30);
    EXPECT_EQ(movedArea(a, Turn::FlipHorizontal), a);
    EXPECT_EQ(movedArea(a, Turn::Rotate180), a);
    EXPECT_EQ(movedArea(a, Turn::Clockwise), QRect(20, 10, 30, 50));
    EXPECT_EQ(movedArea(a, Turn::CounterClockwise), QRect(20, 10, 30, 50));
    EXPECT_EQ(movedArea(a, Turn::None, QPoint(5, -3)), QRect(15, 17, 50, 30));
    EXPECT_EQ(movedArea(QRect(0, 0, 5, 2), Turn::Clockwise), QRect(1, -2, 2, 5));
}

TEST(Transform, FlipsAndTurnsAreExact) {
    const TiledImage src = pattern();
    const QRect a = kPatternBox;
    const TiledImage h = moveExactly(src, a, Turn::FlipHorizontal);
    const TiledImage v = moveExactly(src, a, Turn::FlipVertical);
    const TiledImage cw = moveExactly(src, a, Turn::Clockwise);
    const TiledImage ccw = moveExactly(src, a, Turn::CounterClockwise);
    const QRect t = movedArea(a, Turn::Clockwise);
    for (int j = 0; j < a.height(); ++j)
        for (int i = 0; i < a.width(); ++i) {
            const auto p = src.pixel(a.left() + i, a.top() + j);
            ASSERT_EQ(h.pixel(a.left() + a.width() - 1 - i, a.top() + j), p);
            ASSERT_EQ(v.pixel(a.left() + i, a.top() + a.height() - 1 - j), p);
            ASSERT_EQ(cw.pixel(t.left() + a.height() - 1 - j, t.top() + i), p);
            ASSERT_EQ(ccw.pixel(t.left() + j, t.top() + a.width() - 1 - i), p);
        }
    EXPECT_EQ(alphaSum(cw), alphaSum(src));
    EXPECT_EQ(cw.contentBounds(true), t);
}

TEST(Transform, FlipsAndTurnsUndoEachOtherExactly) {
    const TiledImage src = pattern();
    const QRect a = kPatternBox;
    EXPECT_TRUE(same(moveExactly(moveExactly(src, a, Turn::FlipHorizontal), a, Turn::FlipHorizontal), src));
    EXPECT_TRUE(same(moveExactly(moveExactly(src, a, Turn::FlipVertical), a, Turn::FlipVertical), src));
    EXPECT_TRUE(same(moveExactly(moveExactly(src, a, Turn::Rotate180), a, Turn::Rotate180), src));
    TiledImage r = src;
    QRect area = a;
    for (int i = 0; i < 4; ++i) {
        r = moveExactly(r, area, Turn::Clockwise);
        area = movedArea(area, Turn::Clockwise);
    }
    EXPECT_TRUE(same(r, src));
    const TiledImage there = moveExactly(src, a, Turn::Clockwise);
    EXPECT_TRUE(same(moveExactly(there, movedArea(a, Turn::Clockwise), Turn::CounterClockwise), src));
    EXPECT_TRUE(same(moveExactly(src, a, Turn::Rotate180), moveExactly(moveExactly(src, a, Turn::FlipHorizontal), a, Turn::FlipVertical)));
}

TEST(Transform, OffsetMovesAreExact) {
    const TiledImage src = pattern();
    const TiledImage moved = moveExactly(src, kPatternBox, Turn::None, QPoint(100, 60));
    EXPECT_EQ(moved.pixel(130, 80), src.pixel(30, 20));
    EXPECT_EQ(moved.contentBounds(true), kPatternBox.translated(100, 60));

    const TiledImage away = moveExactly(src, kPatternBox, Turn::None, QPoint(-500, -300));
    EXPECT_EQ(away.contentBounds(true), kPatternBox.translated(-500, -300));
    EXPECT_EQ(away.pixel(30 - 500, 20 - 300), src.pixel(30, 20));
    const TiledImage back = moveExactly(away, away.contentBounds(true), Turn::None, QPoint(500, 300));
    EXPECT_EQ(back.pixel(30, 20), src.pixel(30, 20));
    EXPECT_EQ(back.contentBounds(true), kPatternBox) << "and it comes back whole";

    EXPECT_TRUE(moveExactly(src, kPatternBox, Turn::None, QPoint(TiledImage::kOffCanvas * 3, 0)).isEmpty());
}

TEST(Transform, SelectionsStillEndAtTheCanvas) {
    const SelectionMask m = selection::marquee(kCanvas, QPoint(30, 20), QPoint(79, 49));
    EXPECT_TRUE(moveExactly(m, QRect(30, 20, 50, 30), Turn::None, QPoint(-500, 0)).isEmpty());
}

TEST(Transform, ResampleKeepsOverhang) {
    const TiledImage src = pattern();
    const QRect box = kPatternBox;
    const TiledImage out = resample(src, box, Quad::of(QRectF(box).translated(-200, -100)), Interpolation::Nearest, 0);
    EXPECT_FALSE(out.isEmpty());
    EXPECT_EQ(out.contentBounds(true).size(), box.size());
    EXPECT_EQ(out.contentBounds(true).topLeft(), box.topLeft() + QPoint(-200, -100));
}

TEST(Transform, ExactMovesIgnoreOutside) {
    TiledImage src = pattern();
    src.fill(QRect(150, 100, 10, 10), Qt::red);
    const TiledImage out = moveExactly(src, kPatternBox, Turn::FlipHorizontal);
    EXPECT_EQ(out.pixel(155, 105)[3], 0);
}

TEST(Transform, SelectionMasksMoveExactlyToo) {
    const SelectionMask m = selection::marquee(kCanvas, QPoint(30, 20), QPoint(79, 49));
    const SelectionMask turned = moveExactly(m, QRect(30, 20, 50, 30), Turn::Clockwise);
    EXPECT_EQ(turned.bounds(true), QRect(40, 10, 30, 50));
    EXPECT_EQ(turned.at(45, 12), SelectionMask::kOne);
}

TEST(Lift, SplitsAndRecombines) {
    const TiledImage layer = pattern();
    SelectionMask sel(kCanvas);
    std::vector<std::uint16_t> row(50);
    for (int i = 0; i < 50; ++i)
        row[std::size_t(i)] = static_cast<std::uint16_t>(i * SelectionMask::kOne / 49);
    for (int y = 25; y < 45; ++y)
        sel.writeRow(y, 40, 50, row.data());
    sel.squeeze();
    const Lifted l = liftSelection(layer, sel);
    for (int y = 0; y < 150; ++y)
        for (int x = 0; x < 200; ++x) {
            const auto p = layer.pixel(x, y), a = l.part.pixel(x, y), b = l.rest.pixel(x, y);
            for (std::size_t c = 0; c < 4; ++c)
                ASSERT_EQ(a[c] + b[c], p[c]);
        }
    EXPECT_EQ(l.rest.tileShared(1, 1), layer.tileShared(1, 1));
    SelectionMask all = selection::all(kCanvas);
    const Lifted whole = liftSelection(layer, all);
    EXPECT_TRUE(same(whole.part, layer));
    EXPECT_TRUE(whole.rest.isEmpty());
    EXPECT_EQ(whole.part.tileShared(1, 0), layer.tileShared(1, 0));
}

TEST(Lift, ComposeOverIsSourceOver) {
    TiledImage base = solid(QRect(0, 0, 64, 64), Qt::blue);
    TiledImage top = solid(QRect(10, 10, 20, 20), Qt::red);
    top.fill(QRect(40, 10, 10, 10), QColor(255, 0, 0, 128));
    const TiledImage out = composeOver(base, top);
    EXPECT_EQ(out.pixel(15, 15), top.pixel(15, 15));
    EXPECT_EQ(out.pixel(5, 5), base.pixel(5, 5));
    const auto half = out.pixel(45, 15);
    EXPECT_EQ(half[3], kOne);
    const int through = kOne - top.pixel(45, 15)[3];
    EXPECT_NEAR(half[0], top.pixel(45, 15)[0] + base.pixel(0, 0)[0] * through / kOne, 1);
    EXPECT_NEAR(half[2], base.pixel(0, 0)[2] * through / kOne, 1);
    EXPECT_EQ(composeOver(base, TiledImage(kCanvas)).tileShared(0, 0), base.tileShared(0, 0));
}

namespace {

// Every tile `a` holds, and no other, holds the same pixels in `b`, on the canvas or past it.
void expectSameTiles(const TiledImage& a, const TiledImage& b) {
    std::size_t held = 0, others = 0;
    for (const auto& [c, t] : a.tiles()) {
        if (!t)
            continue;
        ++held;
        const Tile* o = b.tile(c.x, c.y);
        ASSERT_TRUE(o) << "tile " << c.x << "," << c.y;
        ASSERT_EQ(t->px, o->px) << "tile " << c.x << "," << c.y;
    }
    for (const auto& [c, t] : b.tiles())
        others += t ? 1 : 0;
    EXPECT_EQ(held, others);
}

struct OnlyLandingTiles {
    OnlyLandingTiles() { visitOnlyLandingTiles() = true; }
    ~OnlyLandingTiles() { visitOnlyLandingTiles() = false; }
    OnlyLandingTiles(const OnlyLandingTiles&) = delete;
    OnlyLandingTiles& operator=(const OnlyLandingTiles&) = delete;
};

// The pattern, and a copy of it up and to the left of the canvas, so the layer's box holds tiles with nothing in them.
TiledImage patternTwice() {
    const TiledImage src = pattern();
    return composeOver(src, moveExactly(src, kPatternBox, Turn::None, QPoint(-700, -400)));
}

constexpr Turn kAllTurns[] = {Turn::None, Turn::FlipHorizontal, Turn::FlipVertical, Turn::Rotate180, Turn::Clockwise, Turn::CounterClockwise};

// Some px past the canvas: farther than the 5120 px a layer once ended at, and far enough that the box round content there and
// on the canvas holds over two billion tiles.
constexpr int kFar = 3'000'000;

}

TEST(Transform, TargetedTilesMatch) {
    const TiledImage src = patternTwice();
    const QRect area = src.contentBounds(true);
    const QPoint offsets[] = {{0, 0}, {37, -91}, {-3000, 2500}};
    for (const Turn turn : kAllTurns)
        for (const QPoint& offset : offsets) {
            SCOPED_TRACE(::testing::Message() << "turn " << int(turn) << " offset " << offset.x() << "," << offset.y());
            const TiledImage every = moveExactly(src, area, turn, offset);
            const OnlyLandingTiles only;
            expectSameTiles(every, moveExactly(src, area, turn, offset));
        }

    const SelectionMask m = selection::marquee(kCanvas, QPoint(30, 20), QPoint(79, 49));
    const SelectionMask everyMask = moveExactly(m, QRect(30, 20, 50, 30), Turn::Clockwise, QPoint(13, 7));
    const QRectF box(area);
    const QPointF centre = box.center();
    const Quad turned = Quad::of(box).transformed(QTransform().translate(centre.x(), centre.y()).rotate(30).scale(1.7, 0.8).translate(-centre.x(), -centre.y()));
    const Quad deformed{{box.topLeft() + QPointF(-40, 10), box.topRight() + QPointF(90, -30), box.bottomRight() + QPointF(-20, 60),
                         box.bottomLeft() + QPointF(30, -15)}};
    // Narrow at the top and wide at the bottom, where the bilinear and projective mappings put a point farthest apart.
    const Quad receding{{QPointF(centre.x() - 100, box.top()), QPointF(centre.x() + 100, box.top()), box.bottomRight() + QPointF(400, 200),
                         box.bottomLeft() + QPointF(-400, 200)}};
    const double perspectives[] = {0.0, 0.5, 1.0};
    std::vector<TiledImage> everyResample;
    for (const Interpolation m : kAllModes)
        for (const Quad& q : {turned, deformed, receding})
            for (const double p : perspectives)
                everyResample.push_back(resample(src, area, q, m, p));
    const SelectionMask everyMaskResample = resample(m, QRect(30, 20, 50, 30), receding, Interpolation::Nearest, 0.5);

    const OnlyLandingTiles only;
    EXPECT_EQ(moveExactly(m, QRect(30, 20, 50, 30), Turn::Clockwise, QPoint(13, 7)), everyMask);
    std::size_t i = 0;
    for (const Interpolation m : kAllModes)
        for (const Quad& q : {turned, deformed, receding})
            for (const double p : perspectives) {
                SCOPED_TRACE(::testing::Message() << "quality " << int(m) << " quad " << i % 9 / 3 << " perspective " << p);
                expectSameTiles(everyResample[i++], resample(src, area, q, m, p));
            }
    EXPECT_EQ(resample(m, QRect(30, 20, 50, 30), receding, Interpolation::Nearest, 0.5), everyMaskResample);
}

// pointLanding puts a point where resample carries the pixel there, with the perspective off and full, on a box narrow at the top
// and wide at the bottom, where the bilinear and projective mappings put it farthest apart.
TEST(Transform, PointLandingMatchesResample) {
    const QRect box(40, 30, 60, 40);
    const QRect marker(54, 39, 3, 3);  // a quarter of the way into the box each way
    TiledImage src(kCanvas);
    src.fill(marker, Qt::red);
    const Quad receding{{QPointF(85, 10), QPointF(115, 10), QPointF(195, 145), QPointF(5, 145)}};
    // How far the marker's centre may land from where pointLanding says, in pixels: nearest neighbour moves a pixel by up to
    // half a destination pixel each way, and the marker spreads over a few.
    constexpr double kNearPx = 1.5;
    // The least distance between the two mappings' landings for this test to tell them apart, pixels.
    constexpr double kApartPx = 5.0;
    QPointF landed[2];
    for (const int i : {0, 1}) {
        const double perspective = i;
        const TiledImage out = resample(src, box, receding, Interpolation::Nearest, perspective);
        QPointF sum;
        int count = 0;
        for (int y = 0; y < kCanvas.height(); ++y)
            for (int x = 0; x < kCanvas.width(); ++x)
                if (out.pixel(x, y)[3] > 0) {
                    sum += QPointF(x + 0.5, y + 0.5);
                    ++count;
                }
        ASSERT_GT(count, 0) << perspective;
        landed[i] = pointLanding(box, receding, perspective)(QRectF(marker).center());
        const QPointF centre = sum / count;
        EXPECT_NEAR(landed[i].x(), centre.x(), kNearPx) << perspective;
        EXPECT_NEAR(landed[i].y(), centre.y(), kNearPx) << perspective;
    }
    EXPECT_GT(QLineF(landed[0], landed[1]).length(), kApartPx) << "the test tells the two mappings apart";
}

TEST(Transform, FarContentComesBack) {
    const TiledImage src = pattern();
    const TiledImage away = moveExactly(src, kPatternBox, Turn::None, QPoint(kFar, -kFar));
    EXPECT_EQ(away.contentBounds(true), kPatternBox.translated(kFar, -kFar));
    expectSameTiles(src, moveExactly(away, away.contentBounds(true), Turn::None, QPoint(-kFar, kFar)));

    // A layer whose content lies that far apart turns, flips and transforms by what it holds, not by its box.
    const TiledImage apart = composeOver(src, away);
    const QRect box = apart.contentBounds(true);
    const TiledImage turned = moveExactly(apart, box, Turn::Clockwise);
    EXPECT_EQ(turned.contentBounds(true), movedArea(box, Turn::Clockwise));
    expectSameTiles(apart, moveExactly(turned, movedArea(box, Turn::Clockwise), Turn::CounterClockwise));
    expectSameTiles(apart, moveExactly(moveExactly(apart, box, Turn::FlipHorizontal), box, Turn::FlipHorizontal));
    expectSameTiles(apart, resample(apart, box, Quad::of(QRectF(box)), Interpolation::Nearest));
}

namespace {

// FNV-1a (64-bit) over every tile a raster holds, in the order of their places, with the places: a checksum of the whole result,
// past the canvas too.
constexpr std::uint64_t kFnvOffset = 14695981039346656037ULL;
constexpr std::uint64_t kFnvPrime = 1099511628211ULL;

void hashIn(std::uint64_t& h, std::uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        h ^= (v >> (8 * i)) & 0xFF;
        h *= kFnvPrime;
    }
}

template <typename Raster> std::uint64_t checksum(const Raster& r) {
    std::vector<TileCoord> places;
    for (const auto& [c, t] : r.tiles())
        if (t)
            places.push_back(c);
    std::ranges::sort(places, [](TileCoord a, TileCoord b) { return a.y != b.y ? a.y < b.y : a.x < b.x; });
    std::uint64_t h = kFnvOffset;
    for (const TileCoord c : places) {
        hashIn(h, std::uint64_t(std::uint32_t(c.x)) << 32 | std::uint32_t(c.y));
        if constexpr (std::is_same_v<Raster, TiledImage>) {
            for (const Channel v : r.tile(c.x, c.y)->px)
                hashIn(h, v);
        } else {
            for (const std::uint16_t v : r.tile(c.x, c.y)->v)
                hashIn(h, v);
        }
    }
    return h;
}

}

// Nearest Neighbor gives exactly the pixels it gave before the other qualities were made real (the checksums were taken from that
// code, on 2026-12-18): saved settings that hold it keep their results.
TEST(Transform, NearestIsAsBefore) {
    const TiledImage src = patternTwice();
    const QRect area = src.contentBounds(true);
    const QRectF box(kPatternBox);
    const QPointF centre = box.center();
    const Quad turned = Quad::of(box).transformed(
        QTransform().translate(centre.x(), centre.y()).rotate(30).scale(1.7, 0.8).translate(-centre.x(), -centre.y()));
    const Quad shrunk = Quad::of(QRectF(41.3, 27.6, 33.9, 21.2));
    const Quad grown = Quad::of(QRectF(12.7, 8.2, 171.5, 120.4));
    const Quad receding{{QPointF(centre.x() - 30, box.top()), QPointF(centre.x() + 30, box.top()), box.bottomRight() + QPointF(60, 50),
                         box.bottomLeft() + QPointF(-60, 50)}};
    const SelectionMask m = selection::marquee(kCanvas, QPoint(30, 20), QPoint(79, 49));
    SelectionMask layerMask = m;
    layerMask.keepOffCanvas();
    // For each quad and perspective: the pattern, the pattern twice (far apart), a selection, a layer's mask moved past the canvas.
    const std::uint64_t want[] = {
        7366340865572774364ULL,  10757319667716613030ULL, 15116618865926956789ULL, 2398690595332660452ULL,  7366340865572774364ULL,
        10757319667716613030ULL, 15116618865926956789ULL, 2398690595332660452ULL,  6114231718751859253ULL,  405413633762124389ULL,
        8818882400787911312ULL,  8585838142057746873ULL,  6114231718751859253ULL,  405413633762124389ULL,   8818882400787911312ULL,
        8585838142057746873ULL,  1710080330809940569ULL,  7123699621260204904ULL,  13048324517609288203ULL, 5274877346305257071ULL,
        1710080330809940569ULL,  7123699621260204904ULL,  13048324517609288203ULL, 5274877346305257071ULL,  15873754124746149673ULL,
        2109956139753769700ULL,  6087358377316800286ULL,  1598951701208813896ULL,  15591009271834463465ULL, 3005949355476905532ULL,
        6087358377316800286ULL,  1598951701208813896ULL,
    };
    for (const bool only : {false, true}) {
        visitOnlyLandingTiles() = only;
        std::size_t i = 0;
        for (const Quad& q : {turned, shrunk, grown, receding})
            for (const double p : {0.0, 0.6}) {
                SCOPED_TRACE(::testing::Message() << "landing tiles only " << only << ", case " << i / 4);
                EXPECT_EQ(checksum(resample(pattern(), kPatternBox, q, Interpolation::Nearest, p)), want[i++]);
                EXPECT_EQ(checksum(resample(src, area, q, Interpolation::Nearest, p)), want[i++]);
                EXPECT_EQ(checksum(resample(m, QRect(30, 20, 50, 30), q, Interpolation::Nearest, p)), want[i++]);
                EXPECT_EQ(checksum(resample(layerMask, QRect(30, 20, 50, 30), q.transformed(QTransform::fromTranslate(-90, -60)),
                                            Interpolation::Nearest, p)),
                          want[i++]);
            }
    }
    visitOnlyLandingTiles() = false;
}

// A 2 × 2 picture enlarged twice with Bilinear, worked out by hand. A destination pixel's centre falls ¼ of a source pixel from
// the nearest source centre, so each axis weighs ¾ and ¼; past the picture lies nothing, so the outer half pixel of the result
// fades, and one more pixel past it holds ¼.
TEST(Transform, BilinearDoublingByHand) {
    TiledImage src(kCanvas);
    const QRect box(10, 10, 2, 2);
    const int grey[2][2] = {{0, 40000}, {20000, 60000}};  // [row][column], opaque, in the first channel
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 2; ++x) {
            Channel* p = src.writableTile(0, 0)->at(10 + x, 10 + y);
            p[0] = static_cast<Channel>(grey[y][x]);
            p[3] = static_cast<Channel>(kOne);
        }
    const TiledImage out = resample(src, box, Quad::of(QRectF(10, 10, 4, 4)), Interpolation::Bilinear);
    struct Want {
        int dx, dy;    // from the result's top-left corner, (10, 10)
        int first, a;  // its first channel and alpha
    };
    const Want wants[] = {
        {1, 1, 15000, kOne},   // ¾·¾·0 + ¾·¼·20000 + ¼·¾·40000 + ¼·¼·60000
        {2, 1, 35000, kOne},   // ¾·¼·0 + ¾·¾·40000 + ¼·¼·20000 + ¼·¾·60000
        {1, 2, 25000, kOne},   // ¼·¾·0 + ¼·¼·40000 + ¾·¾·20000 + ¾·¼·60000
        {0, 0, 0, 36863},      // ¾·¾ of pixel (0, 0), the rest past the picture: alpha 0.5625 · 65535 = 36863.4
        {3, 3, 33750, 36863},  // ¾·¾ of 60000
        {4, 1, 11250, 16384},  // ¼ of the right column, ¾·40000 + ¼·60000: 0.25 · 45000 and 0.25 · 65535 = 16383.75
        {-1, -1, 0, 4096},     // ¼·¼ of pixel (0, 0): 0.0625 · 65535 = 4095.9
        {5, 1, 0, 0},          // the kernel reaches no pixel of the picture
    };
    for (const Want& w : wants) {
        const auto p = out.pixel(10 + w.dx, 10 + w.dy);
        EXPECT_EQ(p[0], w.first) << w.dx << "," << w.dy;
        EXPECT_EQ(p[3], w.a) << w.dx << "," << w.dy;
    }
}

// The smooth qualities read nothing from outside the source box: a layer with paint just past it transforms as one without.
TEST(Transform, NothingReadFromOutside) {
    const TiledImage src = pattern();
    TiledImage beside = src;
    beside.fill(QRect(kPatternBox.right() + 1, kPatternBox.top(), 5, kPatternBox.height()), Qt::red);
    beside.fill(QRect(kPatternBox.left(), kPatternBox.top() - 3, kPatternBox.width(), 3), Qt::green);
    const QRectF box(kPatternBox);
    const QPointF centre = box.center();
    const Quad turned = Quad::of(box).transformed(
        QTransform().translate(centre.x(), centre.y()).rotate(30).scale(1.3, 0.6).translate(-centre.x(), -centre.y()));
    for (const Interpolation m : kAllModes)
        EXPECT_TRUE(same(resample(beside, kPatternBox, turned, m), resample(src, kPatternBox, turned, m))) << int(m);
}

// The result is the same on any number of threads.
TEST(Transform, SameOnAnyThreadCount) {
    const TiledImage src = patternTwice();
    const QRect area = src.contentBounds(true);
    const QRectF box(kPatternBox);
    const Quad deformed{{box.topLeft() + QPointF(-40, 10), box.topRight() + QPointF(90, -30), box.bottomRight() + QPointF(-20, 60),
                         box.bottomLeft() + QPointF(30, -15)}};
    std::vector<TiledImage> onAll;
    for (const Interpolation m : kAllModes)
        onAll.push_back(resample(src, area, deformed, m, 0.5));
    for (const int cores : {1, 3}) {
        cpu_cores::setLimit(cores);
        for (std::size_t i = 0; i < std::size(kAllModes); ++i)
            expectSameTiles(onAll[i], resample(src, area, deformed, kAllModes[i], 0.5));
    }
    cpu_cores::setLimit(0);
}

namespace {

// A checkerboard of single black and white pixels, opaque, over `r`.
TiledImage checkerboard(const QRect& r) {
    TiledImage img(kCanvas);
    img.fill(r, Qt::black);
    for (int y = r.top(); y <= r.bottom(); ++y)
        for (int x = r.left() + (y & 1); x <= r.right(); x += 2)
            img.fill(QRect(x, y, 1, 1), Qt::white);
    return img;
}

}

// Shrinking widens the kernel, so a fine checkerboard shrunk to under a third comes out an even grey rather than sparkling with
// whichever pixels the destination's centres happen to fall on.
TEST(Transform, ShrinkingAveragesFineDetail) {
    const QRect board(20, 20, 150, 120);
    const TiledImage src = checkerboard(board);
    // How far from the board's mean grey a pixel inside the shrunk board may be, as a share of white: the kernels' sums over an
    // uneven run of pixels leave a few hundredths; without the widening it was up to a half.
    constexpr double kEvenGrey = 0.06;
    const QRectF shrunk(30.3, 25.7, 150 / 3.7, 120 / 3.7);
    for (const Interpolation m : kAllModes) {
        if (m == Interpolation::Nearest)
            continue;
        const TiledImage out = resample(src, board, Quad::of(shrunk), m);
        for (int y = int(shrunk.top()) + 3; y < int(shrunk.bottom()) - 3; ++y)
            for (int x = int(shrunk.left()) + 3; x < int(shrunk.right()) - 3; ++x)
                ASSERT_NEAR(out.pixel(x, y)[0], kOne / 2.0, kEvenGrey * kOne) << int(m) << " at " << x << "," << y;
    }
}

// A rotation keeps the scale, so it doesn't widen the kernel: a hard edge turned by 30° stays as sharp as Bilinear makes it, about
// two pixels from clear to full across.
TEST(Transform, RotationDoesNotWiden) {
    const QRect box(60, 40, 80, 80);
    TiledImage src(kCanvas);
    src.fill(QRect(60, 40, 40, 80), Qt::black);
    const QPointF centre = QRectF(box).center();
    const Quad turned =
        Quad::of(QRectF(box)).transformed(QTransform().translate(centre.x(), centre.y()).rotate(30).translate(-centre.x(), -centre.y()));
    const TiledImage out = resample(src, box, turned, Interpolation::Bilinear);
    // Across the edge along the row through the centre, where it runs at 30° from upright: the pixels between nearly clear and
    // nearly full. Sharp, that is 1 / cos 30° ≈ 1.2 px of edge, and Bilinear's blend adds about one more; a kernel widened by
    // |cos| + |sin| as for a shrink would make it nearly four. The box's own edges are farther than kAcross from the centre.
    constexpr int kSoftPixels = 3;
    constexpr double kNearly = 0.05;
    constexpr int kAcross = 12;
    int soft = 0;
    for (int x = int(centre.x()) - kAcross; x <= int(centre.x()) + kAcross; ++x) {
        const double a = double(out.pixel(x, int(centre.y()))[3]) / kOne;
        soft += a > kNearly && a < 1.0 - kNearly ? 1 : 0;
    }
    EXPECT_GE(soft, 1);
    EXPECT_LE(soft, kSoftPixels);
}

namespace {

// Convex boxes, as Deform and Freeform make them: a trapezoid narrow at the top, a kite, and one corner pulled in short of the
// diagonal.
std::vector<Quad> convexBoxes() {
    const QRectF box(kPatternBox);
    const QPointF centre = box.center();
    return {Quad{{QPointF(centre.x() - 30, box.top()), QPointF(centre.x() + 30, box.top()), box.bottomRight() + QPointF(60, 50),
                  box.bottomLeft() + QPointF(-60, 50)}},
            Quad{{box.topLeft() + QPointF(-20, 15), box.topRight() + QPointF(35, -10), box.bottomRight() + QPointF(10, 40),
                  box.bottomLeft() + QPointF(-5, 5)}},
            Quad{{box.topLeft() + QPointF(30, 18), box.topRight(), box.bottomRight(), box.bottomLeft()}}};
}

}

// A convex box gives the pixels it gave before Perspective was switched off for boxes that aren't convex, at any Perspective and in
// every quality (the checksums were taken from that code, on 2026-12-18): the layer and a selection, three boxes, Perspective 30
// and 100.
TEST(Transform, ConvexBoxesAsBefore) {
    clipToTheBox() = false;  // the clip to the outline takes faint traces off these (ConvexClipTakesOnlyTraces)
    const std::uint64_t want[] = {
        11991748729693340146ULL, 6087358377316800286ULL,  9056916382836560351ULL,  3080137214729797659ULL,  8402083433129830239ULL,
        2534642753595082263ULL,  5534487967772091315ULL,  17164736464104676718ULL, 1240877507907266177ULL,  11325358600509381637ULL,
        3406700181125056695ULL,  6087358377316800286ULL,  10921984619758113052ULL, 12453618832273167809ULL, 13895396065432973233ULL,
        11321195270332721806ULL, 17923941072568386117ULL, 14265427429461395523ULL, 7555112820211164090ULL,  12955460275309638012ULL,
        7910579317990216658ULL,  604268188494128416ULL,   8048321628681216804ULL,  15640242679087096730ULL, 11094065392282107489ULL,
        1323675174353261761ULL,  13818866508771232974ULL, 13119831859917564826ULL, 15919775999586500461ULL, 8024647523216580089ULL,
        15196297968310080302ULL, 604268188494128416ULL,   11722192472837360693ULL, 7423904583824989277ULL,  1992844229931207001ULL,
        13826218956372739537ULL, 12278984072973542304ULL, 603970524912461681ULL,   1632234682679556399ULL,  4835326176247008761ULL,
        122344917714814055ULL,   5686645623271151895ULL,  3111442549583152781ULL,  1942095938653460661ULL,  11118981122588006262ULL,
        13775355304347803029ULL, 6631517584099551678ULL,  2210632278435537499ULL,  13677669588010846963ULL, 4259919400628919095ULL,
        12172694878694755136ULL, 5686645623271151895ULL,  9668056558343570937ULL,  15123892323746685271ULL, 14282871189302995855ULL,
        11200429316791453370ULL, 12887134624986555797ULL, 16009850421357674176ULL, 14197840504236771395ULL, 1647916360218862470ULL,
    };
    const TiledImage src = pattern();
    const SelectionMask m = selection::marquee(kCanvas, QPoint(30, 20), QPoint(109, 69));
    std::size_t i = 0;
    for (const Quad& q : convexBoxes())
        for (const double p : {0.3, 1.0})
            for (const Interpolation quality : kAllModes) {
                SCOPED_TRACE(::testing::Message() << "box " << i / 20 << ", Perspective " << p << ", quality " << int(quality));
                EXPECT_EQ(checksum(resample(src, kPatternBox, q, quality, p)), want[i++]);
                EXPECT_EQ(checksum(resample(m, kPatternBox, q, quality, p)), want[i++]);
            }
    clipToTheBox() = true;
}

namespace {

// The owner's case: the bottom-left corner pulled in past the diagonal from the top-left to the bottom-right, a dart.
Quad dart() {
    const QRectF box(kPatternBox);
    return Quad{{box.topLeft(), box.topRight(), box.bottomRight(), box.topLeft() + QPointF(55, 20)}};
}

// The left and right edges crossed, a bow-tie.
Quad bowTie() {
    const QRectF box(kPatternBox);
    return Quad{{box.topLeft(), box.topRight(), box.bottomLeft(), box.bottomRight()}};
}

}

TEST(Transform, OnlyConvexBoxesAreConvex) {
    for (const Quad& q : convexBoxes())
        EXPECT_TRUE(isConvex(q));
    EXPECT_TRUE(isConvex(Quad::of(QRectF(kPatternBox))));
    EXPECT_FALSE(isConvex(dart()));
    EXPECT_FALSE(isConvex(bowTie()));
    EXPECT_EQ(perspectiveFor(dart(), 1.0), 0.0);
    EXPECT_EQ(perspectiveFor(convexBoxes()[0], 0.7), 0.7);
}

// A box that isn't convex is carried by the bilinear mapping alone whatever the Perspective: its pixels, a selection, where it
// lands, and how far it reaches are those at Perspective 0. The projective mapping's horizon had crossed it, and the picture broke
// into slivers.
TEST(Transform, DartIgnoresPerspective) {
    const TiledImage src = pattern();
    const SelectionMask m = selection::marquee(kCanvas, QPoint(30, 20), QPoint(109, 69));
    std::vector<TileCoord> every;
    for (int ty = 0; ty < (kCanvas.height() + Tile::kSize - 1) / Tile::kSize; ++ty)
        for (int tx = 0; tx < (kCanvas.width() + Tile::kSize - 1) / Tile::kSize; ++tx)
            every.push_back({tx, ty});
    for (const Quad& q : {dart(), bowTie()})
        for (const Interpolation i : kAllModes) {
            SCOPED_TRACE(::testing::Message() << "quality " << int(i));
            EXPECT_TRUE(same(resample(src, kPatternBox, q, i, 1.0), resample(src, kPatternBox, q, i, 0.0)));
            EXPECT_EQ(resample(m, kPatternBox, q, i, 1.0), resample(m, kPatternBox, q, i, 0.0));
            EXPECT_EQ(landingOf(m, kPatternBox, q, i, 1.0, every), landingOf(m, kPatternBox, q, i, 0.0, every));
            EXPECT_EQ(landingBounds(kPatternBox, q, i, 1.0), landingBounds(kPatternBox, q, i, 0.0));
        }
}

// The warp lines and the carried outline (pointLanding) stay within the corners' bounds for a dart at full Perspective, where they
// had run off the canvas.
TEST(Transform, DartLinesStayInTheBox) {
    const QRectF bounds = QPolygonF({dart().corner[0], dart().corner[1], dart().corner[2], dart().corner[3]}).boundingRect();
    const auto land = pointLanding(kPatternBox, dart(), 1.0);
    constexpr int kSamples = 16;  // along each side of the box, as the warp lines sample it
    for (int j = 0; j <= kSamples; ++j)
        for (int i = 0; i <= kSamples; ++i) {
            const QPointF p = land(QPointF(kPatternBox.left() + kPatternBox.width() * double(i) / kSamples,
                                           kPatternBox.top() + kPatternBox.height() * double(j) / kSamples));
            ASSERT_TRUE(bounds.adjusted(-1e-6, -1e-6, 1e-6, 1e-6).contains(p)) << i << "," << j << ": " << p.x() << "," << p.y();
        }
}

namespace {

// How far p lies outside the quad's outline; 0 inside.
double outsideBy(const Quad& q, const QPointF& p) {
    const QPolygonF outline({q.corner[0], q.corner[1], q.corner[2], q.corner[3]});
    if (outline.containsPoint(p, Qt::OddEvenFill))
        return 0.0;
    double least = std::numeric_limits<double>::infinity();
    for (std::size_t i = 0; i < 4; ++i) {
        const QPointF a = q.corner[i], ab = q.corner[(i + 1) % 4] - a;
        const double t = std::clamp(QPointF::dotProduct(p - a, ab) / QPointF::dotProduct(ab, ab), 0.0, 1.0);
        least = std::min(least, QLineF(p, a + ab * t).length());
    }
    return least;
}

// The farthest outside the outline a raster holds more than `above`, in pixels.
template <typename Value> double reach(const Quad& q, const QSize& size, Value&& value, int above = 0) {
    double farthest = 0.0;
    for (int y = 0; y < size.height(); ++y)
        for (int x = 0; x < size.width(); ++x)
            if (value(x, y) > above)
                farthest = std::max(farthest, outsideBy(q, QPointF(x + 0.5, y + 0.5)));
    return farthest;
}

const QSize kClipCanvas(240, 240);
const QRect kClipBox(40, 40, 160, 160);

// The boxes of the recording, the top-left corner pulled towards the bottom-right: convex; a pixel short of the diagonal from the
// top-right to the bottom-left; past it (a dart); and pulled down near the bottom edge, as the recording ends.
std::vector<std::pair<const char*, Quad>> clipBoxes() {
    const auto pulled = [](QPointF to) {
        Quad q = Quad::of(QRectF(kClipBox));
        q.corner[0] = to;
        return q;
    };
    const double offDiagonal = 240.0 - std::numbers::sqrt2;  // x + y on the diagonal is 240; this lies a pixel from it
    return {{"convex", pulled({80, 70})},
            {"a pixel from the diagonal", pulled({offDiagonal / 2 - 0.5, offDiagonal / 2 + 0.5})},
            {"dart", pulled({150, 140})},
            {"pulled well in", pulled({136, 181})}};
}

struct Clipped {
    Clipped() { clipToTheBox() = false; }
    ~Clipped() { clipToTheBox() = true; }
    Clipped(const Clipped&) = delete;
    Clipped& operator=(const Clipped&) = delete;
};

}

// The three artifacts of the recording (a 3000 px canvas at Perspective 37, here at a twelfth of its size), and the clip to the
// box's outline taking each away:
// (a) a dart folds under the bilinear mapping, and the fold reaches far past its edge, opaque;
// (c) a box with a corner a pixel from the diagonal is magnified without bound near it by Perspective, and Bicubic's soft edge,
//     magnified with it, bulges far out;
// (b) the selection carried with it holds faint coverage out there too, which its ants then trace: a faint line in the white.
TEST(Transform, RecordingArtifactsAreClipped) {
    TiledImage green(kClipCanvas);
    green.fill(kClipBox, QColor(40, 150, 0));
    const SelectionMask m = selection::marquee(kClipCanvas, kClipBox.topLeft(), kClipBox.bottomRight());
    const auto boxes = clipBoxes();
    const Quad& nearly = boxes[1].second;
    const Quad& dart = boxes[2].second;
    // What the artifacts are at least, past the outline: opaque fold, pixels (a); a strong bulge (c); faint coverage (b).
    constexpr double kFoldPx = 5.0, kBulgePx = 5.0, kFaintPx = 5.0;
    constexpr int kStrong = kOne / 10, kFaint = 0;
    const auto alpha = [](const TiledImage& img) { return [&img](int x, int y) { return int(img.pixel(x, y)[3]); }; };
    const auto cover = [](const SelectionMask& sel) { return [&sel](int x, int y) { return sel.at(x, y); }; };
    for (const bool clip : {false, true}) {
        std::optional<Clipped> before;
        if (!clip)
            before.emplace();
        const TiledImage folded = resample(green, kClipBox, dart, Interpolation::Bilinear, 0.37);
        const TiledImage bulged = resample(green, kClipBox, nearly, Interpolation::Bicubic, 1.0);
        const SelectionMask traced = resample(m, kClipBox, nearly, Interpolation::Bicubic, 0.75);
        const double a = reach(dart, kClipCanvas, alpha(folded), kOne / 2);
        const double c = reach(nearly, kClipCanvas, alpha(bulged), kStrong);
        const double b = reach(nearly, kClipCanvas, cover(traced), kFaint);
        if (!clip) {
            EXPECT_GT(a, kFoldPx) << "(a) reproduced";
            EXPECT_GT(c, kBulgePx) << "(c) reproduced";
            EXPECT_GT(b, kFaintPx) << "(b) reproduced";
        } else {
            EXPECT_EQ(a, 0.0) << "(a) clipped: a dart keeps nothing outside";
            EXPECT_LE(c, outlineBand(kClipBox, nearly, Interpolation::Bicubic)) << "(c) clipped";
            EXPECT_LE(b, outlineBand(kClipBox, nearly, Interpolation::Bicubic)) << "(b) clipped";
        }
    }
}

// At Perspective 0, 25, 37, 50, 75 and 100, in every quality, for each box of the recording: nothing of the pixels, a selection
// or where a mask lands lies farther outside the box's outline than the soft edge the quality allows (outlineBand; nothing at all
// for a box that isn't convex).
TEST(Transform, NothingLandsPastTheOutline) {
    TiledImage green(kClipCanvas);
    green.fill(kClipBox, QColor(40, 150, 0));
    const SelectionMask m = selection::marquee(kClipCanvas, kClipBox.topLeft(), kClipBox.bottomRight());
    std::vector<TileCoord> every;
    for (int ty = 0; ty * Tile::kSize < kClipCanvas.height(); ++ty)
        for (int tx = 0; tx * Tile::kSize < kClipCanvas.width(); ++tx)
            every.push_back({tx, ty});
    constexpr double kOnTheLine = 1e-9;  // a centre on the outline itself, in pixels, for rounding
    for (const auto& [name, q] : clipBoxes())
        for (const int perspective : {0, 25, 37, 50, 75, 100})
            for (const Interpolation i : kAllModes) {
                SCOPED_TRACE(::testing::Message() << name << ", Perspective " << perspective << ", quality " << int(i));
                const double p = perspective / 100.0, band = outlineBand(kClipBox, q, i) + kOnTheLine;
                const TiledImage out = resample(green, kClipBox, q, i, p);
                const SelectionMask sel = resample(m, kClipBox, q, i, p);
                const SelectionMask landed = landingOf(m, kClipBox, q, i, p, every);
                EXPECT_LE(reach(q, kClipCanvas, [&](int x, int y) { return int(out.pixel(x, y)[3]); }), band);
                EXPECT_LE(reach(q, kClipCanvas, [&](int x, int y) { return sel.at(x, y); }), band);
                EXPECT_LE(reach(q, kClipCanvas, [&](int x, int y) { return landed.at(x, y); }), band);
            }
}

// The clip takes nothing from a box the transform keeps a parallelogram (Resize, Rotate, Freeform's own), nor from any convex box
// in Nearest. From a convex box Deform made, it takes only the faint traces a smooth kernel's negative lobes left past its corners,
// beyond the soft edge: under 1 % of full.
TEST(Transform, ConvexClipTakesOnlyTraces) {
    const TiledImage src = pattern();
    const QPointF centre = QRectF(kPatternBox).center();
    const std::vector<Quad> kept{
        Quad::of(QRectF(10, 10, 200, 125)), Quad::of(QRectF(40, 30, 24, 15)),
        Quad::of(QRectF(kPatternBox))
            .transformed(QTransform().translate(centre.x(), centre.y()).rotate(30).scale(1.7, 1.2).translate(-centre.x(), -centre.y()))};
    constexpr int kTrace = kOne / 100;
    const auto compare = [&](const Quad& q, double p, Interpolation i, bool same) {
        TiledImage before;
        {
            const Clipped off;
            before = resample(src, kPatternBox, q, i, p);
        }
        const TiledImage after = resample(src, kPatternBox, q, i, p);
        if (same) {
            EXPECT_TRUE(::same(before, after));
            return;
        }
        for (int y = 0; y < kCanvas.height(); ++y)
            for (int x = 0; x < kCanvas.width(); ++x)
                if (before.pixel(x, y) != after.pixel(x, y)) {
                    ASSERT_GT(outsideBy(q, QPointF(x + 0.5, y + 0.5)), outlineBand(kPatternBox, q, i)) << x << "," << y;
                    ASSERT_LE(before.pixel(x, y)[3], kTrace) << x << "," << y;
                    ASSERT_EQ(after.pixel(x, y)[3], 0);
                }
    };
    for (const double p : {0.0, 0.3, 1.0})
        for (const Interpolation i : kAllModes) {
            SCOPED_TRACE(::testing::Message() << "Perspective " << p << ", quality " << int(i));
            for (const Quad& q : kept)
                compare(q, p, i, true);
            for (const Quad& q : convexBoxes())
                compare(q, p, i, i == Interpolation::Nearest);
        }
}

namespace {
struct PixelByPixel {
    PixelByPixel() { pixelByPixel() = true; }
    ~PixelByPixel() { pixelByPixel() = false; }
};

// Every tile the two hold, past the canvas too, and none only one of them has.
template <typename Image, typename Values> bool sameTiles(const Image& a, const Image& b, Values&& values) {
    return a.tiles().size() == b.tiles().size() && std::ranges::all_of(a.tiles(), [&](const auto& entry) {
               const auto* other = b.tile(entry.first.x, entry.first.y);
               return other && values(*entry.second) == values(*other);
           });
}
bool sameTiles(const TiledImage& a, const TiledImage& b) {
    return sameTiles(a, b, [](const Tile& t) { return t.px; });
}
bool sameTiles(const SelectionMask& a, const SelectionMask& b) {
    return sameTiles(a, b, [](const SelectionTile& t) { return t.v; });
}

// How far the box's corners are from adding up, as the resampler adds them: exactly 0 for some rectangles, a rounding error for others.
QPointF bendOf(const Quad& q) {
    return q.corner[0] - q.corner[1] + q.corner[2] - q.corner[3];
}

// A layer, a selection and a layer's mask holding patches over an area reaching past the canvas.
struct Patches {
    QRect painted{-90, -70, 330, 260};
    TiledImage layer{kCanvas};
    SelectionMask selection{kCanvas}, mask{kCanvas};

    Patches() {
        mask.keepOffCanvas();
        constexpr int kPatches = 60;  // enough, of sizes that share no factor, that the tiles hold edges, gaps and full parts
        for (int i = 0; i < kPatches; ++i) {
            const QRect patch(painted.left() + (i * 53) % painted.width(), painted.top() + (i * 97) % painted.height(), 11 + i % 40,
                              7 + i % 31);
            layer.fill(patch, QColor((i * 37) % 256, (i * 91) % 256, (i * 11) % 256, 40 + (i * 29) % 216));
            selection.fillRect(patch, i % 3 == 0 ? kOne : (i * 7919) % kOne);
            mask.fillRect(patch, i % 3 == 0 ? kOne : (i * 5077) % kOne);
        }
        selection.squeeze();
        mask.squeeze();
    }

    // That the box is worked out by columns and rows, and gives what it gives a pixel at a time, in every quality.
    void expectSamePixelByPixel(const QRect& box, const Quad& quad) const {
        ASSERT_TRUE(keepsAxes(quad, 0.0));  // or both would be a pixel at a time
        for (const Interpolation q : kAllModes) {
            SCOPED_TRACE(::testing::Message() << "box " << box.x() << "," << box.y() << " " << box.width() << "x" << box.height()
                                              << ", quality " << int(q));
            TiledImage layerAlone;
            SelectionMask selectionAlone, maskAlone;
            {
                const PixelByPixel alone;
                layerAlone = resample(layer, box, quad, q);
                selectionAlone = resample(selection, box, quad, q);
                maskAlone = resampleCarried(mask, box, quad, q);
            }
            EXPECT_TRUE(sameTiles(resample(layer, box, quad, q), layerAlone));
            EXPECT_TRUE(sameTiles(resample(selection, box, quad, q), selectionAlone));
            EXPECT_TRUE(sameTiles(resampleCarried(mask, box, quad, q), maskAlone));
        }
    }
};
}

// Resize works out each source row once a tile, and each column's place once, in place of once a pixel. The layer, the selection and
// a layer's mask carried with its paint are the same to the last bit, on the canvas and past it, in every quality: enlarged, shrunk,
// shrunk past the kernels' most widening (16), moved by part of a pixel, mirrored and flipped, from a box smaller than what it holds
// and one reaching past the canvas.
TEST(Transform, ResizeMatchesPixelByPixel) {
    const Patches patches;
    for (const QRect& box : {patches.painted, QRect(QPoint(0, 0), kCanvas), QRect(17, 9, 101, 1)}) {
        const QRectF b(box);
        const double w = b.width(), h = b.height();
        // Whole numbers of 32nds of a pixel, which add up without rounding (LeftHandlesMatchPixelByPixel has those that don't).
        const std::vector<std::pair<const char*, Quad>> quads{
            {"enlarged", Quad::of(QRectF(b.x() - 31.25, b.y() + 7.625, w * 2.25, h * 1.625))},
            {"shrunk", Quad::of(QRectF(b.x() + 20.25, b.y() + 7.625, w * 0.375, h * 0.625))},
            {"shrunk past the widening", Quad::of(QRectF(51.375, 62.875, w / 32, h / 32))},
            {"moved part of a pixel", Quad::of(b.translated(0.3125, 0.78125))},
            {"mirrored", {{b.topRight(), b.topLeft(), b.bottomLeft(), b.bottomRight()}}},
            {"flipped and enlarged",
             {{b.topLeft() + QPointF(0, h * 1.375), b.topLeft() + QPointF(w * 1.25, h * 1.375), b.topLeft() + QPointF(w * 1.25, 0),
               b.topLeft()}}}};
        for (const auto& [name, quad] : quads) {
            SCOPED_TRACE(name);
            const QPointF bend = bendOf(quad);
            ASSERT_TRUE(bend.x() == 0.0 && bend.y() == 0.0);  // exactly: QPointF's own == lets a rounding error by
            patches.expectSamePixelByPixel(box, quad);
        }
    }
}

// A box dragged by a handle on its left is still an exact rectangle, though its corners often add up to a rounding error in place of
// 0, and is worked out by columns and rows all the same. The layer and the selection give the pixels they give a pixel at a time from
// that error. That holds for these drags, not for every one: a value on a rounding edge may move (QuadMap says how far). The carried
// mask is compared in Nearest; in a smooth quality it stays a pixel at a time, as the error can move it further.
TEST(Transform, LeftHandlesMatchPixelByPixel) {
    using Handle = TransformSession::Handle;
    const Patches patches;
    Document doc(kCanvas, Qt::white);
    *doc.paintTarget(doc.currentLayerId()).value() = patches.layer;
    MarqueeOptions options;
    options.dragging = options.preview = options.final = Interpolation::Nearest;  // only the box's corners are wanted of the session
    constexpr int kPlaces = 40;    // pointer places tried for each handle, about half of which leave an error
    constexpr int kWithError = 3;  // of them compared: some enlarge the box and some shrink it
    for (const Handle handle : {Handle::Corner0, Handle::Corner3, Handle::Edge3}) {
        int compared = 0;
        for (int i = 0; i < kPlaces && compared < kWithError; ++i) {
            auto session = TransformSession::beginTransform(doc, doc.currentLayerId(), TransformMode::Resize, options).value();
            const QPointF from = session->handlePosition(handle);
            session->beginDrag(handle, from);
            session->dragTo(from + QPointF((i % 2 ? 1 : -1) * (7.123 + i * 1.7031), 11.377 - i * 2.2917), {});
            const Quad quad = session->quad();
            if (const QPointF bend = bendOf(quad); bend.x() == 0.0 && bend.y() == 0.0)
                continue;
            ++compared;
            SCOPED_TRACE(::testing::Message() << "handle " << int(handle) << ", place " << i);
            patches.expectSamePixelByPixel(session->sourceBounds(), quad);
        }
        EXPECT_EQ(compared, kWithError) << "handle " << int(handle);
    }
}
