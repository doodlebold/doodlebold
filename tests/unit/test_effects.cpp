#include "core/document/Document.h"
#include "core/document/LayerOps.h"
#include "core/effects/ColorEffect.h"
#include "core/effects/EffectRender.h"
#include "core/effects/EffectSession.h"
#include "core/selection/SelectionOps.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cmath>
#include <numbers>
#include <optional>
#include <set>
#include <string>
#include <thread>

#include <gtest/gtest.h>

using namespace doodlebold;
using namespace std::chrono_literals;

namespace {

EffectSettings settings(EffectKind kind, std::initializer_list<double> values = {}, bool option = false) {
    EffectSettings s = EffectSettings::start(kind);
    std::size_t i = 0;
    for (const double v : values)
        s.values[i++] = v;
    s.option = option;
    return s;
}

Rgb apply(const EffectSettings& s, Rgb c) {
    return ColorEffect(s)(c, 0, 0);
}

void expectRgb(Rgb got, Rgb want, float tolerance = 0.002f) {
    EXPECT_NEAR(got.r, want.r, tolerance);
    EXPECT_NEAR(got.g, want.g, tolerance);
    EXPECT_NEAR(got.b, want.b, tolerance);
}

// A straight colour and alpha, 0 … 1, as the layer stores them.
std::array<float, 4> px(const TiledImage& image, int x, int y) {
    const auto p = image.pixel(x, y);
    const float a = p[3] / 65535.0f;
    if (a <= 0)
        return {0, 0, 0, 0};
    return {p[0] / 65535.0f / a, p[1] / 65535.0f / a, p[2] / 65535.0f / a, a};
}

float alpha(const TiledImage& image, int x, int y) {
    return image.pixel(x, y)[3] / 65535.0f;
}

EffectSource source(const QSize& size) {
    EffectSource s;
    s.pixels = TiledImage(size);
    s.canvas = size;
    return s;
}

void dot(TiledImage& image, int x, int y, const QColor& c = Qt::black) {
    image.fill(QRect(x, y, 1, 1), c);
}

void must(const EditResult<>& r) {
    ASSERT_TRUE(r.ok()) << qPrintable(describe(r.error()));
}

}

TEST(Effects, EntriesInMenuOrder) {
    const auto all = allEffects();
    ASSERT_EQ(all.size(), 13u);
    for (std::size_t i = 0; i < all.size(); ++i) {
        EXPECT_EQ(static_cast<std::size_t>(all[i].kind), i) << all[i].title;
        EXPECT_LE(all[i].sliders.size(), static_cast<std::size_t>(EffectSettings::kMostBuiltInSliders));
        for (const EffectSlider& s : all[i].sliders)
            EXPECT_TRUE(s.minimum <= s.start && s.start <= s.maximum) << all[i].title << " " << s.label;
    }
    EXPECT_TRUE(effectSpec(EffectKind::Invert).sliders.empty()) << "Invert has no dialog";
    EXPECT_TRUE(effectSpec(EffectKind::Desaturate).sliders.empty());
    EXPECT_STREQ(effectSpec(EffectKind::HueSaturation).option, "Colorize");
    EXPECT_EQ(effectSpec(EffectKind::Levels).sliders.size(), 5u);
}

TEST(Effects, StartValuesChangeNothing) {
    for (const EffectKind k : {EffectKind::BrightnessContrast, EffectKind::HueSaturation, EffectKind::Levels, EffectKind::ColorBalance})
        EXPECT_TRUE(isIdentity(EffectSettings::start(k))) << effectSpec(k).title;
    EXPECT_FALSE(isIdentity(EffectSettings::start(EffectKind::GaussianBlur)));
    EXPECT_FALSE(isIdentity(settings(EffectKind::HueSaturation, {0, 0, 0}, true))) << "Colorize alone tints";
}

TEST(ColorEffects, InvertTurnsEachChannelOver) {
    expectRgb(apply(settings(EffectKind::Invert), {1, 0, 0.25f}), {0, 1, 0.75f});
}

TEST(ColorEffects, DesaturateKeepsTheLuma) {
    expectRgb(apply(settings(EffectKind::Desaturate), {1, 0, 0}), {0.299f, 0.299f, 0.299f});
    expectRgb(apply(settings(EffectKind::Desaturate), {0, 0, 1}), {0.114f, 0.114f, 0.114f});
}

TEST(ColorEffects, BrightnessReachesEnds) {
    expectRgb(apply(settings(EffectKind::BrightnessContrast, {100, 0}), {0.2f, 0.5f, 0.9f}), {1, 1, 1});
    expectRgb(apply(settings(EffectKind::BrightnessContrast, {-100, 0}), {0.2f, 0.5f, 0.9f}), {0, 0, 0});
    const Rgb lighter = apply(settings(EffectKind::BrightnessContrast, {50, 0}), {0.2f, 0.5f, 0.9f});
    EXPECT_NEAR(lighter.r, 0.6f, 0.002f);
    EXPECT_GT(lighter.b, 0.9f);
}

TEST(ColorEffects, ContrastTurnsAboutMiddleGrey) {
    const Rgb more = apply(settings(EffectKind::BrightnessContrast, {0, 50}), {0.4f, 0.5f, 0.6f});
    EXPECT_LT(more.r, 0.4f);
    EXPECT_NEAR(more.g, 0.5f, 0.001f) << "middle grey stays";
    EXPECT_GT(more.b, 0.6f);
    expectRgb(apply(settings(EffectKind::BrightnessContrast, {0, -100}), {0.1f, 0.5f, 0.9f}), {0.5f, 0.5f, 0.5f});
    expectRgb(apply(settings(EffectKind::BrightnessContrast, {0, 100}), {0.45f, 0.5f, 0.55f}), {0, 0.5f, 1});
}

TEST(ColorEffects, HueTurnsTheColourWheel) {
    expectRgb(apply(settings(EffectKind::HueSaturation, {120, 0, 0}), {1, 0, 0}), {0, 1, 0});
    expectRgb(apply(settings(EffectKind::HueSaturation, {-120, 0, 0}), {1, 0, 0}), {0, 0, 1});
    expectRgb(apply(settings(EffectKind::HueSaturation, {180, 0, 0}), {1, 0.5f, 0}), {0, 0.5f, 1});
}

TEST(ColorEffects, SaturationReachesGrey) {
    expectRgb(apply(settings(EffectKind::HueSaturation, {0, -100, 0}), {1, 0, 0}), {0.5f, 0.5f, 0.5f});
    expectRgb(apply(settings(EffectKind::HueSaturation, {0, 100, 0}), {0.6f, 0.4f, 0.4f}), {1, 0, 0});
    expectRgb(apply(settings(EffectKind::HueSaturation, {0, 0, 100}), {0.3f, 0.6f, 0.2f}), {1, 1, 1});
    expectRgb(apply(settings(EffectKind::HueSaturation, {0, 0, -100}), {0.3f, 0.6f, 0.2f}), {0, 0, 0});
}

TEST(ColorEffects, ColorizeKeepsLuma) {
    const EffectSettings blue = settings(EffectKind::HueSaturation, {-120, 0, 0}, true);  // 240°
    const Rgb a = apply(blue, {1, 0, 0}), b = apply(blue, {0.2f, 0.8f, 0.2f});
    EXPECT_NEAR(toHsl(a).h, 240, 0.5f);
    EXPECT_NEAR(toHsl(b).h, 240, 0.5f);
    EXPECT_NEAR(toHsl(a).s, 0.25f, 0.01f);
    EXPECT_NEAR(toHsl(a).l, luma({1, 0, 0}), 0.01f);
    expectRgb(apply(blue, {0.5f, 0.5f, 0.5f}), fromHsl({240, 0.25f, 0.5f}));
}

TEST(ColorEffects, HslRoundTrips) {
    for (const Rgb c : {Rgb{0.1f, 0.7f, 0.3f}, Rgb{0.9f, 0.9f, 0.1f}, Rgb{0.5f, 0.5f, 0.5f}, Rgb{0.0f, 0.2f, 0.9f}})
        expectRgb(fromHsl(toHsl(c)), c, 0.0005f);
}

TEST(ColorEffects, LevelsMapsInputToOutput) {
    expectRgb(apply(settings(EffectKind::Levels, {64, 191, 1, 0, 255}), {0.2f, 0.5f, 0.8f}), {0, 0.5f, 1}, 0.01f);
    const Rgb gamma = apply(settings(EffectKind::Levels, {0, 255, 2, 0, 255}), {0.25f, 0, 1});
    expectRgb(gamma, {0.5f, 0, 1});
    expectRgb(apply(settings(EffectKind::Levels, {0, 255, 1, 51, 204}), {0, 0.5f, 1}), {0.2f, 0.5f, 0.8f});
}

TEST(ColorEffects, BalanceKeepsEnds) {
    const EffectSettings red = settings(EffectKind::ColorBalance, {100, 0, 0}, false);
    expectRgb(apply(red, {0.5f, 0.5f, 0.5f}), {std::sqrt(0.5f), 0.5f, 0.5f});
    expectRgb(apply(red, {0, 0, 0}), {0, 0, 0});
    expectRgb(apply(red, {1, 1, 1}), {1, 1, 1});
    const Rgb kept = apply(settings(EffectKind::ColorBalance, {100, -50, 30}, true), {0.4f, 0.5f, 0.6f});
    EXPECT_NEAR(luma(kept), luma({0.4f, 0.5f, 0.6f}), 0.002f) << "Preserve Luminosity";
    EXPECT_GT(kept.r - kept.g, 0.4f - 0.5f) << "and still redder";
}

TEST(ColorEffects, PosterizeLeavesThatManyLevels) {
    expectRgb(apply(settings(EffectKind::Posterize, {2}), {0.4f, 0.6f, 1}), {0, 1, 1});
    expectRgb(apply(settings(EffectKind::Posterize, {3}), {0.2f, 0.4f, 0.8f}), {0, 0.5f, 1});
}

TEST(ColorEffects, NoiseIsGrainOfTheAmountsStrength) {
    const EffectSettings s = settings(EffectKind::AddNoise, {40});
    const ColorEffect noise(s);
    double sum = 0, squares = 0;
    constexpr int kN = 20000;
    for (int i = 0; i < kN; ++i) {
        const float d = noise({0.5f, 0.5f, 0.5f}, i % 200, i / 200).r - 0.5f;
        sum += d;
        squares += d * d;
    }
    EXPECT_NEAR(sum / kN, 0, 0.01);
    EXPECT_NEAR(std::sqrt(squares / kN), 0.2, 0.02) << "40 % is a standard deviation of 0.2";
    const Rgb a = noise({0.5f, 0.5f, 0.5f}, 3, 4), b = noise({0.5f, 0.5f, 0.5f}, 3, 4);
    expectRgb(a, b, 0);
    EXPECT_NE(a.r, a.g) << "each channel its own grain";
    const Rgb mono = ColorEffect(settings(EffectKind::AddNoise, {40}, true))({0.5f, 0.5f, 0.5f}, 3, 4);
    EXPECT_EQ(mono.r, mono.g);
    EXPECT_EQ(mono.g, mono.b);
}

TEST(EffectRender, ColourEffectsKeepAlpha) {
    EffectSource s = source(QSize(200, 100));
    s.pixels.fill(QRect(10, 10, 50, 50), QColor(255, 0, 0, 128));
    const TiledImage out = renderEffect(s, settings(EffectKind::Invert));
    const auto p = px(out, 20, 20);
    EXPECT_NEAR(p[3], 128 / 255.0f, 0.001f);
    EXPECT_NEAR(p[0], 0, 0.01f);
    EXPECT_NEAR(p[1], 1, 0.01f);
    EXPECT_EQ(out.pixel(100, 50)[3], 0);
    EXPECT_EQ(out.tileCount(), s.pixels.tileCount()) << "no tile added where nothing was";
}

TEST(EffectRender, SelectionChangesByCoverage) {
    EffectSource s = source(QSize(200, 200));
    s.pixels.fill(QColor(200, 40, 40));
    s.selection = selection::rectangle(s.canvas, QRectF(50, 50, 100.5, 100), true);
    const TiledImage out = renderEffect(s, settings(EffectKind::Invert));
    EXPECT_EQ(out.pixel(10, 10), s.pixels.pixel(10, 10)) << "outside: exactly as before";
    EXPECT_EQ(out.pixel(160, 100), s.pixels.pixel(160, 100));
    EXPECT_NEAR(px(out, 100, 100)[0], 55 / 255.0f, 0.01f) << "inside: inverted";
    EXPECT_NEAR(px(out, 150, 100)[0], (200 + 55) / 2 / 255.0f, 0.02f) << "half-covered edge pixel: half way";
    // A blur inside the selection reads what is outside it.
    EffectSource edge = source(QSize(200, 200));
    edge.pixels.fill(QRect(0, 0, 100, 200), Qt::black);
    edge.selection = selection::rectangle(edge.canvas, QRectF(100, 0, 100, 200), false);
    const TiledImage blurred = renderEffect(edge, settings(EffectKind::GaussianBlur, {4}));
    EXPECT_GT(alpha(blurred, 101, 100), 0.2f);
    EXPECT_EQ(blurred.pixel(98, 100), edge.pixels.pixel(98, 100));
}

TEST(EffectRender, PreserveOpacityKeepsEveryAlpha) {
    EffectSource s = source(QSize(128, 128));
    s.pixels.fill(QRect(0, 0, 64, 128), Qt::black);
    s.pixels.fill(QRect(64, 0, 64, 128), Qt::white);
    s.pixels.fill(QRect(0, 100, 128, 28), Qt::transparent);
    s.keepAlpha = true;
    const TiledImage out = renderEffect(s, settings(EffectKind::GaussianBlur, {5}));
    EXPECT_EQ(out.pixel(64, 110)[3], 0) << "the empty part stays empty";
    EXPECT_EQ(out.pixel(64, 50)[3], 65535);
    EXPECT_NEAR(px(out, 64, 50)[0], 0.5f, 0.1f) << "the colours mix";
}

TEST(EffectRender, GaussianKeepsItsInk) {
    for (const double radius : {1.5, 6.0}) {
        EffectSource s = source(QSize(256, 256));
        dot(s.pixels, 128, 128);
        const TiledImage out = renderEffect(s, settings(EffectKind::GaussianBlur, {radius}));
        double ink = 0;
        for (int y = 64; y < 192; ++y)
            for (int x = 64; x < 192; ++x)
                ink += alpha(out, x, y);
        EXPECT_NEAR(ink, 1.0, 0.01) << radius;
        EXPECT_NEAR(alpha(out, 128 + 3, 128), alpha(out, 128, 128 - 3), 1e-4) << "round";
        EXPECT_NEAR(alpha(out, 128 - 3, 128), alpha(out, 128 + 3, 128), 1e-4);
        const double peak = 1 / (2 * std::numbers::pi * radius * radius);
        EXPECT_NEAR(alpha(out, 128, 128), peak, peak * 0.1) << "a Gaussian with the radius as its deviation";
    }
}

// A wide blur works on a reduced picture; across an edge it should still follow the Gaussian's curve.
TEST(EffectRender, AWideBlurFollowsTheGaussiansEdge) {
    for (const double radius : {8.0, 40.0}) {
        EffectSource s = source(QSize(1024, 256));
        s.pixels.fill(QRect(0, 0, 512, 256), Qt::black);
        s.selection = std::nullopt;
        const TiledImage out = renderEffect(s, settings(EffectKind::GaussianBlur, {radius}));
        for (const double d : {-2.0, -1.0, 0.0, 0.5, 1.0, 2.0}) {
            const int x = 512 + static_cast<int>(std::lround(d * radius));
            const double expected = 0.5 * std::erfc((x + 0.5 - 512) / (radius * std::numbers::sqrt2));
            EXPECT_NEAR(alpha(out, x, 128), expected, 0.02) << "radius " << radius << " at " << d << " deviations";
        }
    }
}

// The canvas's border carries on outwards for the effects that read their neighbours, so a painted edge doesn't fade; what the
// layer holds off the canvas stays as it is.
TEST(EffectRender, BlurKeepsPaintedEdge) {
    EffectSource s = source(QSize(200, 100));
    s.pixels.fill(QRect(0, 0, 200, 100), QColor(20, 120, 220));
    s.pixels.fill(QRect(-40, 0, 40, 100), Qt::red);  // off the canvas, to the left
    for (const EffectSettings& e : {settings(EffectKind::GaussianBlur, {8}), settings(EffectKind::GaussianBlur, {40}),
                                    settings(EffectKind::MotionBlur, {0, 30}), settings(EffectKind::RadialBlur, {30, 50, 50})}) {
        const TiledImage out = renderEffect(s, e);
        for (const QPoint p : {QPoint(0, 0), QPoint(199, 99), QPoint(100, 0), QPoint(0, 50)}) {
            const auto got = out.pixel(p.x(), p.y()), was = s.pixels.pixel(p.x(), p.y());
            for (int ch = 0; ch < 4; ++ch)
                EXPECT_NEAR(got[ch], was[ch], 300) << effectSpec(e.kind).title << " at " << p.x() << ", " << p.y();
        }
        EXPECT_EQ(out.pixel(-1, 50), s.pixels.pixel(-1, 50)) << effectSpec(e.kind).title << ": off the canvas stays";
    }
}

TEST(EffectRender, MotionBlurStreaksAlongItsAngleOnly) {
    EffectSource s = source(QSize(128, 128));
    dot(s.pixels, 64, 64);
    const TiledImage across = renderEffect(s, settings(EffectKind::MotionBlur, {0, 20}));
    EXPECT_GT(alpha(across, 72, 64), 0.03f);
    EXPECT_GT(alpha(across, 56, 64), 0.03f) << "centred on the pixel";
    EXPECT_EQ(across.pixel(64, 66)[3], 0) << "nothing above or below";
    EXPECT_EQ(across.pixel(80, 64)[3], 0) << "no further than half the distance";
    const TiledImage up = renderEffect(s, settings(EffectKind::MotionBlur, {90, 20}));
    EXPECT_GT(alpha(up, 64, 72), 0.03f);
    EXPECT_EQ(up.pixel(72, 64)[3], 0);
}

namespace {

// Several tiles each way and not a whole number of them, so that Motion Blur reads across tiles and past the canvas's edge.
const QSize kStreakCanvas(203, 141);
constexpr std::uint64_t kFnvStart = 0xcbf29ce484222325;
constexpr std::uint64_t kFnvPrime = 0x100000001b3;

// Made from integers only: half transparent red over the top left corner, an opaque ring, an alpha ramp to the right edge, and
// dots of varying colour and alpha along the bottom edge, on transparency.
TiledImage streakGround() {
    QImage pic(kStreakCanvas, QImage::Format_ARGB32);
    pic.fill(Qt::transparent);
    for (int y = 0; y < pic.height(); ++y)
        for (int x = 0; x < pic.width(); ++x) {
            const int dx = x - 90, dy = y - 70;
            const int d2 = dx * dx + dy * dy;
            if (x < 50 && y < 40)
                pic.setPixel(x, y, qRgba(200, 40, 40, 128));
            else if (d2 > 25 * 25 && d2 <= 40 * 40)
                pic.setPixel(x, y, qRgba(20, 30, 160, 255));
            else if (x >= 150 && y >= 20 && y < 110)
                pic.setPixel(x, y, qRgba(40, 170, 60, (x - 150) * 255 / 52));
            else if (y >= 130 && (x * 7 + y * 13) % 11 == 0)
                pic.setPixel(x, y, qRgba(x % 256, (y * 5) % 256, 90, 60 + x % 190));
        }
    TiledImage image(kStreakCanvas);
    image.writeImage(pic, {0, 0});
    return image;
}

// A soft ramp over the left half, and all of a block on the right reaching the bottom edge.
SelectionMask streakSelection() {
    SelectionMask m(kStreakCanvas);
    std::vector<std::uint16_t> row(static_cast<std::size_t>(kStreakCanvas.width()));
    for (int y = 0; y < kStreakCanvas.height(); ++y) {
        for (int x = 0; x < kStreakCanvas.width(); ++x) {
            const int ramp = x < 100 && y > 10 ? x * SelectionMask::kOne / 100 : 0;
            row[static_cast<std::size_t>(x)] = static_cast<std::uint16_t>(x >= 140 && y >= 60 ? SelectionMask::kOne : ramp);
        }
        m.writeRow(y, 0, kStreakCanvas.width(), row.data());
    }
    m.squeeze();
    return m;
}

// FNV-1a over the stored tiles, in order of their place, and every channel of each pixel on the canvas. What lies off the canvas
// isn't the effect's: OffCanvasPaintStays checks it.
std::uint64_t checksum(const TiledImage& image) {
    std::vector<std::pair<TileCoord, const Tile*>> tiles;
    for (const auto& [c, t] : image.tiles())
        tiles.emplace_back(c, t.get());
    std::ranges::sort(tiles,
                      [](const auto& a, const auto& b) { return std::pair(a.first.y, a.first.x) < std::pair(b.first.y, b.first.x); });
    std::uint64_t h = kFnvStart;
    const auto add = [&h](std::uint64_t v) { h = (h ^ v) * kFnvPrime; };
    for (const auto& [c, t] : tiles) {
        add(std::uint64_t(std::uint32_t(c.x)));
        add(std::uint64_t(std::uint32_t(c.y)));
        const QRect on = c.pixelRect() & image.rect();
        for (int y = on.top(); y <= on.bottom(); ++y)
            for (int x = on.left(); x <= on.right(); ++x)
                for (const Channel v : image.pixel(x, y))
                    add(v);
    }
    return h;
}

std::uint64_t motionChecksum(const EffectSource& s, std::initializer_list<int> angles, std::initializer_list<int> distances) {
    std::uint64_t h = kFnvStart;
    for (const int angle : angles)
        for (const int distance : distances)
            h = (h ^ checksum(renderEffect(s, settings(EffectKind::MotionBlur, {double(angle), double(distance)})))) * kFnvPrime;
    return h;
}

}

// Recorded with the code that looked up each sample's tile in the layer: reading each tile's neighbourhood once must give the
// same pixels, tile for tile.
TEST(EffectRender, MotionBlurMatchesChecksums) {
    EffectSource s;
    s.pixels = streakGround();
    s.canvas = kStreakCanvas;
    EXPECT_EQ(motionChecksum(s, {0, 33, -90, 135, 180}, {1, 7, 50, 200}), 0xd289206265cef91bull);
    s.selection = streakSelection();
    EXPECT_EQ(motionChecksum(s, {33, -90}, {7, 200}), 0x43416a204ed2ca21ull) << "with a selection";
    s.selection.reset();
    s.keepAlpha = true;
    EXPECT_EQ(motionChecksum(s, {135}, {50, 200}), 0x90df12eb3531fb4bull) << "with Preserve Opacity";
}

TEST(EffectRender, RadialBlurStreaksTowardsTheCentre) {
    EffectSource s = source(QSize(256, 256));
    dot(s.pixels, 228, 128);  // 100 px right of the centre
    const TiledImage out = renderEffect(s, settings(EffectKind::RadialBlur, {20, 50, 50}));
    EXPECT_GT(alpha(out, 220, 128), 0.02f) << "along the line to the centre";
    EXPECT_GT(alpha(out, 236, 128), 0.02f);
    EXPECT_EQ(out.pixel(228, 132)[3], 0) << "not across it";
    EffectSource middle = source(QSize(256, 256));
    dot(middle.pixels, 128, 128);
    EXPECT_NEAR(alpha(renderEffect(middle, settings(EffectKind::RadialBlur, {50, 50, 50})), 128, 128), 1.0f, 0.3f)
        << "the centre barely moves";
}

TEST(EffectRender, UnsharpLeavesFlatAreas) {
    EffectSource s = source(QSize(128, 64));
    s.pixels.fill(QRect(0, 0, 64, 64), QColor(100, 100, 100));
    s.pixels.fill(QRect(64, 0, 64, 64), QColor(150, 150, 150));
    const TiledImage out = renderEffect(s, settings(EffectKind::UnsharpMask, {100, 2, 0}));
    EXPECT_LT(px(out, 63, 32)[0], 100 / 255.0f - 0.02f) << "darker by the edge";
    EXPECT_GT(px(out, 64, 32)[0], 150 / 255.0f + 0.02f) << "lighter by the edge";
    EXPECT_NEAR(px(out, 20, 32)[0], 100 / 255.0f, 0.002f) << "flat stays";
    EXPECT_EQ(out.pixel(63, 32)[3], 65535) << "alpha stays";
    const TiledImage held = renderEffect(s, settings(EffectKind::UnsharpMask, {100, 2, 60}));
    EXPECT_EQ(held.pixel(63, 32), s.pixels.pixel(63, 32)) << "differences under the threshold are left";
}

TEST(EffectRender, NoiseRepeatsWithSeed) {
    EffectSource s = source(QSize(128, 128));
    s.pixels.fill(QRect(0, 0, 64, 128), QColor(128, 128, 128));
    EffectSettings noise = settings(EffectKind::AddNoise, {30});
    const TiledImage a = renderEffect(s, noise), b = renderEffect(s, noise);
    EXPECT_EQ(a.toImage(), b.toImage());
    EXPECT_EQ(a.pixel(100, 10)[3], 0);
    EXPECT_NE(a.pixel(10, 10), s.pixels.pixel(10, 10));
    noise.seed = 2;
    EXPECT_NE(renderEffect(s, noise).toImage(), a.toImage());
}

// Chromatic Aberration, against the reference's readings.

namespace {

constexpr QSize kChart(1200, 900);

// The reference's light chart without its discs: 2 px black lines every 100 px (at x 99–100, 199–200 …) on opaque white.
EffectSource lightChart() {
    EffectSource s = source(kChart);
    s.pixels.fill(Qt::white);
    for (int at = 99; at < kChart.width(); at += 100)
        s.pixels.fill(QRect(at, 0, 2, kChart.height()), Qt::black);
    for (int at = 99; at < kChart.height(); at += 100)
        s.pixels.fill(QRect(0, at, kChart.width(), 2), Qt::black);
    return s;
}

EffectSettings aberration(int mode, double amount, double angle = 0, QPointF centre = QPointF(600, 450)) {
    EffectSettings s = EffectSettings::start(EffectKind::ChromaticAberration, kChart);
    s.mode = mode;
    s.values[chromatic::kAmount] = amount;
    s.values[chromatic::kAngle] = angle;
    s.values[chromatic::kCenterX] = centre.x();
    s.values[chromatic::kCenterY] = centre.y();
    return s;
}

// Where channel ch's line near `line` sits, as the reading does it: the centre of its ink (1 − the channel) across the
// line, in pixel indices (a line at 599–600 reads 599.5). Along row `fixed` for a vertical line, column `fixed` otherwise.
double inkCentre(const TiledImage& out, int ch, int line, int fixed, bool vertical) {
    double sum = 0, weight = 0;
    for (int i = line - 30; i <= line + 30; ++i) {
        const auto p = vertical ? px(out, i, fixed) : px(out, fixed, i);
        const double ink = 1 - p[static_cast<std::size_t>(ch)];
        sum += ink * i;
        weight += ink;
    }
    return weight > 0 ? sum / weight : -1;
}

struct Reading {
    int line;        // the line, 100, 600 …
    bool vertical;   // read along row 250; a horizontal line along column 650
    double r, g, b;  // the reference's readings
};

void expectReadings(const EffectSettings& e, std::initializer_list<Reading> readings) {
    const TiledImage out = renderEffect(lightChart(), e);
    for (const Reading& want : readings) {
        const int fixed = want.vertical ? 250 : 650;
        const double tolerance = 0.15;  // the readings carry one decimal
        const auto where = [&](int ch) { return inkCentre(out, ch, want.line, fixed, want.vertical); };
        EXPECT_NEAR(where(0), want.r, tolerance) << "red, line " << want.line << (want.vertical ? " |" : " -");
        EXPECT_NEAR(where(1), want.g, tolerance) << "green, line " << want.line;
        EXPECT_NEAR(where(2), want.b, tolerance) << "blue, line " << want.line;
    }
}

}

TEST(ChromaticAberration, StartsLinearCentred) {
    const EffectSettings s = EffectSettings::start(EffectKind::ChromaticAberration, kChart);
    EXPECT_EQ(s.mode, chromatic::kLinear);
    EXPECT_EQ(s.value(chromatic::kAmount), 4);
    EXPECT_EQ(s.value(chromatic::kAngle), 0);
    EXPECT_EQ(s.value(chromatic::kCenterX), 600);
    EXPECT_EQ(s.value(chromatic::kCenterY), 450);
    const EffectSpec& spec = effectSpec(EffectKind::ChromaticAberration);
    ASSERT_EQ(spec.modes.size(), 2u);
    EXPECT_STREQ(spec.modes[0], "Linear");
    EXPECT_STREQ(spec.modes[1], "Radial");
    EXPECT_EQ(spec.sliders[chromatic::kAmount].maximum, 100);
    EXPECT_EQ(spec.sliders[chromatic::kAngle].onlyInMode, chromatic::kLinear);
    EXPECT_EQ(spec.sliders[chromatic::kCenterX].onlyInMode, chromatic::kRadial);
    EXPECT_EQ(spec.sliders[chromatic::kCenterY].span, SliderSpan::CanvasHeight);
    EXPECT_TRUE(isIdentity(aberration(chromatic::kLinear, 0)));
    EXPECT_TRUE(EffectRenderer(lightChart(), aberration(chromatic::kRadial, 0)).tiles().empty()) << "Amount 0 changes nothing";
}

TEST(ChromaticAberration, LinearSplitsAlongAngle) {
    expectReadings(aberration(chromatic::kLinear, 20, 0),
                   {{600, true, 619.5, 599.5, 579.5}, {100, true, 119.5, 99.5, 79.5}, {300, false, 299.5, 299.5, 299.5}});
    expectReadings(aberration(chromatic::kLinear, 4, 90), {{300, false, 295.5, 299.5, 303.5},  // red moves up the screen
                                                           {600, true, 599.5, 599.5, 599.5}});
    expectReadings(aberration(chromatic::kLinear, 20, 30), {{600, true, 616.8, 599.5, 582.2}, {300, false, 289.5, 299.5, 309.5}});
    expectReadings(aberration(chromatic::kLinear, 20, -135), {{1100, true, 1085.4, 1099.5, 1113.6}, {100, false, 113.6, 99.5, 85.4}});
    expectReadings(aberration(chromatic::kLinear, 4, 45), {{600, true, 602.3, 599.5, 596.7}, {300, false, 296.7, 299.5, 302.3}});
}

TEST(ChromaticAberration, RadialSplitsByDistance) {
    expectReadings(aberration(chromatic::kRadial, 20), {{600, true, 599.5, 599.5, 599.5},
                                                        {100, true, 85.8, 99.5, 112.5},
                                                        {1100, true, 1113.2, 1099.5, 1086.5},
                                                        {300, false, 295.4, 299.5, 303.4},
                                                        {100, false, 89.9, 99.5, 108.6}});
    expectReadings(aberration(chromatic::kRadial, 4), {{100, true, 96.8, 99.5, 102.2}, {1100, true, 1102.2, 1099.5, 1096.8}});
    // Away from the middle the shift is Amount at the corner farthest from the Centre: smaller near it, larger beyond.
    expectReadings(aberration(chromatic::kRadial, 20, 0, QPointF(250, 250)), {{600, true, 605.7, 599.5, 593.5},
                                                                              {100, true, 96.8, 99.5, 102.1},
                                                                              {1100, true, 1114.5, 1099.5, 1085.0},
                                                                              {300, false, 300.4, 299.5, 298.6}});
}

// A channel read from off the canvas is missing: over white, a cyan band where red would come from beyond the left border and
// a yellow one where blue would come from beyond the right, each Amount wide; the layer stays opaque. (Against the reference's
// 16 layers, pixel by pixel, the largest difference is half a step of 8 bits.)
TEST(ChromaticAberration, OffCanvasChannelMissing) {
    EffectSource s = source(QSize(200, 100));
    s.pixels.fill(Qt::white);
    s.pixels.fill(QRect(-40, 0, 40, 100), Qt::red);  // off the canvas: neither read nor changed
    const TiledImage out = renderEffect(s, aberration(chromatic::kLinear, 20));
    for (const int x : {0, 19}) {
        const auto p = px(out, x, 50);
        EXPECT_NEAR(p[0], 0, 0.002) << "no red at " << x;
        EXPECT_NEAR(p[1], 1, 0.002);
        EXPECT_NEAR(p[2], 1, 0.002);
        EXPECT_EQ(p[3], 1);
    }
    for (const int x : {180, 199}) {
        const auto p = px(out, x, 50);
        EXPECT_NEAR(p[0], 1, 0.002) << "no blue at " << x;
        EXPECT_NEAR(p[2], 0, 0.002);
    }
    EXPECT_EQ(out.pixel(20, 50), s.pixels.pixel(20, 50)) << "white within";
    EXPECT_EQ(out.pixel(-1, 50), s.pixels.pixel(-1, 50)) << "off the canvas stays";
    // Off the canvas counts as nothing in the mix round a point, so a shift of part of a pixel fades the band's last pixel:
    // at 45°, 4 px, red at x 2 comes from x −0.33, 0.17 of it from inside (the reference: 44 of 255).
    EXPECT_NEAR(px(renderEffect(s, aberration(chromatic::kLinear, 4, 45)), 2, 50)[0], 44 / 255.0, 0.004);
}

// On a transparent layer each channel's copy carries its own coverage: a shape shows three times, and its painted area grows.
TEST(ChromaticAberration, ChannelsKeepCoverage) {
    EffectSource s = source(QSize(400, 300));
    s.pixels.fill(QRect(190, 140, 20, 20), QColor(20, 20, 20));
    const TiledImage out = renderEffect(s, aberration(chromatic::kLinear, 30));
    const auto red = px(out, 225, 150), green = px(out, 200, 150), blue = px(out, 165, 150);
    EXPECT_EQ(red[3], 1) << "red's copy, 30 px right";
    EXPECT_NEAR(red[0] * 255, 20, 0.5);
    EXPECT_NEAR(red[1], 0, 0.002);
    EXPECT_EQ(green[3], 1);
    EXPECT_NEAR(green[1] * 255, 20, 0.5);
    EXPECT_EQ(blue[3], 1) << "blue's copy, 30 px left";
    EXPECT_NEAR(blue[2] * 255, 20, 0.5);
    EXPECT_NEAR(blue[0], 0, 0.002);
    EXPECT_EQ(alpha(out, 250, 150), 0) << "nothing beyond the copies";
    EXPECT_EQ(alpha(out, 200, 130), 0) << "nothing above: the shift is sideways";
}

namespace {

// 44 px past its last whole tile across and 8 px past it down, so its edge tiles reach 20 px and 56 px off the canvas.
constexpr QSize kUnevenCanvas(300, 200);
const QRect kUnevenTiles(0, 0, 320, 256);  // every pixel of the tiles that canvas takes

// Every built-in effect that reads its neighbours, in each of the ways it works.
std::vector<EffectSettings> reachingEffects() {
    const QPointF middle(150, 100);
    return {settings(EffectKind::GaussianBlur, {4}),        // direct
            settings(EffectKind::GaussianBlur, {40}),       // on a reduced picture
            settings(EffectKind::MotionBlur, {30, 25}),
            settings(EffectKind::RadialBlur, {30, 50, 50}),
            settings(EffectKind::UnsharpMask, {100, 3, 0}),
            aberration(chromatic::kLinear, 12, 30),
            aberration(chromatic::kRadial, 12, 0, middle)};
}

// The ways an effect may be held back: not at all, by a selection that reaches the canvas's right and bottom edges, and by
// Preserve Opacity.
std::vector<EffectSource> heldBackWays(const EffectSource& s) {
    EffectSource selected = s, opacity = s;
    selected.selection = selection::rectangle(s.canvas, QRectF(100, 50, 200, 150), false);
    opacity.keepAlpha = true;
    return {s, selected, opacity};
}

std::string caseName(const EffectSettings& e, const EffectSource& s) {
    return std::string(effectSpec(e.kind).title) + " " + std::to_string(e.values[0]) + " mode " + std::to_string(e.mode) +
           (s.selection ? ", a selection" : "") + (s.keepAlpha ? ", Preserve Opacity" : "");
}

// Faint and full colours, none of them the border's, in the off-canvas part of the edge tiles.
void paintOffCanvas(TiledImage& image) {
    image.fill(QRect(300, 0, 10, 200), QColor(10, 200, 30, 3));
    image.fill(QRect(310, 0, 5, 200), QColor(250, 40, 180));  // and nothing in the last 5 columns
    image.fill(QRect(0, 200, 320, 30), QColor(20, 60, 240, 117));
}

int offCanvasChanges(const TiledImage& got, const TiledImage& was) {
    int changed = 0;
    for (int y = kUnevenTiles.top(); y <= kUnevenTiles.bottom(); ++y)
        for (int x = kUnevenTiles.left(); x <= kUnevenTiles.right(); ++x)
            changed += !was.rect().contains(x, y) && got.pixel(x, y) != was.pixel(x, y);
    return changed;
}

}

// The border these effects carry on outwards is only read: a layer filled to the canvas's edges ends there afterwards too.
TEST(EffectRender, FilledLayerEndsAtCanvas) {
    EffectSource filled = source(kUnevenCanvas);
    filled.pixels.fill(QColor(20, 120, 220));
    for (const EffectSource& s : heldBackWays(filled))
        for (const EffectSettings& e : reachingEffects())
            EXPECT_EQ(renderEffect(s, e).contentBounds(true), s.pixels.rect()) << caseName(e, s);
}

TEST(EffectRender, OffCanvasPaintStays) {
    EffectSource painted = source(kUnevenCanvas);
    painted.pixels.fill(QColor(20, 120, 220));
    paintOffCanvas(painted.pixels);
    for (const EffectSource& s : heldBackWays(painted))
        for (const EffectSettings& e : reachingEffects())
            EXPECT_EQ(offCanvasChanges(renderEffect(s, e), s.pixels), 0) << caseName(e, s);
}

TEST(EffectRender, NoOpTouchesNoTile) {
    EffectSource s = source(QSize(128, 128));
    s.pixels.fill(Qt::red);
    EXPECT_TRUE(EffectRenderer(s, EffectSettings::start(EffectKind::Levels)).tiles().empty());
    EffectSource empty = source(QSize(128, 128));
    EXPECT_TRUE(EffectRenderer(empty, settings(EffectKind::GaussianBlur, {10})).tiles().empty());
}

TEST(EffectRender, APreviewFillsTheTilesOnScreenFirst) {
    std::vector<TileCoord> tiles = {{0, 0}, {6, 6}, {3, 3}, {9, 0}, {4, 4}};
    orderTiles(tiles, QRect(256, 256, 64, 64));  // tile (4, 4)
    EXPECT_EQ(tiles.front(), (TileCoord{4, 4}));
    EXPECT_EQ(tiles[1], (TileCoord{3, 3}));
}

// The session on a document.

TEST(EffectSession, PreviewCancelReverts) {
    Document doc(QSize(300, 200), Qt::white);
    const LayerId id = doc.currentLayerId();
    must(doc.fillLayer(id, QColor(200, 50, 50)));
    const QImage before = doc.layer(id)->pixels.toImage();
    const int steps = doc.undoStack()->count();
    {
        auto session = EffectSession::begin(doc, settings(EffectKind::Invert)).value();
        session->compute();
        ASSERT_TRUE(session->waitForResult(10s));
        EXPECT_NEAR(px(doc.layer(id)->pixels, 10, 10)[0], 55 / 255.0f, 0.01f) << "the layer shows the preview";
        session->setPreview(false);
        EXPECT_EQ(doc.layer(id)->pixels.toImage(), before) << "Preview off: the old pixels";
        session->setPreview(true);
        EXPECT_NE(doc.layer(id)->pixels.toImage(), before);
        session->cancel();
    }
    EXPECT_EQ(doc.layer(id)->pixels.toImage(), before);
    EXPECT_EQ(doc.undoStack()->count(), steps) << "Cancel records nothing";
}

TEST(EffectSession, OkKeepsOffCanvasPaint) {
    Document doc(kUnevenCanvas, Qt::white);
    const LayerId id = doc.currentLayerId();
    must(doc.fillLayer(id, QColor(200, 50, 50)));
    TiledImage* pixels = doc.paintTarget(id).value();
    pixels->fill(QRect(290, 0, 5, 200), Qt::black);  // for the blur to spread
    paintOffCanvas(*pixels);
    const TiledImage before = doc.layer(id)->pixels;
    auto session = EffectSession::begin(doc, settings(EffectKind::MotionBlur, {0, 30})).value();
    ASSERT_TRUE(session->waitForResult(10s));
    must(session->commit());
    EXPECT_NE(doc.layer(id)->pixels.pixel(285, 100), before.pixel(285, 100)) << "blurred";
    EXPECT_EQ(offCanvasChanges(doc.layer(id)->pixels, before), 0);
}

TEST(EffectSession, OkIsOneUndoStepOfTheLastSettings) {
    Document doc(QSize(300, 200), Qt::white);
    const LayerId id = doc.currentLayerId();
    must(doc.fillLayer(id, QColor(200, 50, 50)));
    const QImage before = doc.layer(id)->pixels.toImage();
    const int steps = doc.undoStack()->count();
    auto session = EffectSession::begin(doc, settings(EffectKind::GaussianBlur, {30})).value();
    session->compute();
    for (const double v : {10.0, 40.0, 0.0, 30.0})
        session->setSettings(settings(EffectKind::HueSaturation, {v, 0, 0}));
    ASSERT_TRUE(session->waitForResult(10s));
    must(session->commit());
    EffectSource expected = source(doc.size());
    expected.pixels = TiledImage(doc.size());
    expected.pixels.fill(QColor(200, 50, 50));
    EXPECT_EQ(doc.layer(id)->pixels.toImage(), renderEffect(expected, settings(EffectKind::HueSaturation, {30, 0, 0})).toImage());
    EXPECT_EQ(doc.undoStack()->count(), steps + 1);
    EXPECT_EQ(doc.undoStack()->undoText(), QStringLiteral("Hue/Saturation/Lightness"));
    must(doc.undo());
    EXPECT_EQ(doc.layer(id)->pixels.toImage(), before);
    must(doc.redo());
    EXPECT_NE(doc.layer(id)->pixels.toImage(), before);
}

TEST(EffectSession, OkWorksWithPreviewOff) {
    Document doc(QSize(100, 100), Qt::white);
    const LayerId id = doc.currentLayerId();
    must(doc.fillLayer(id, Qt::red));
    auto session = EffectSession::begin(doc, settings(EffectKind::Invert)).value();
    session->setPreview(false);
    ASSERT_TRUE(session->waitForResult(10s));
    EXPECT_EQ(px(doc.layer(id)->pixels, 5, 5)[0], 1.0f) << "nothing shown while Preview is off";
    must(session->commit());
    EXPECT_NEAR(px(doc.layer(id)->pixels, 5, 5)[0], 0.0f, 0.001f);
    const int steps = doc.undoStack()->count();
    auto nothing = EffectSession::begin(doc, EffectSettings::start(EffectKind::BrightnessContrast)).value();
    ASSERT_TRUE(nothing->waitForResult(10s));
    EXPECT_EQ(nothing->commit().error(), EditError::NoChange);
    EXPECT_EQ(doc.undoStack()->count(), steps);
}

TEST(EffectSession, RefusedWherePaintingIs) {
    Document doc(QSize(100, 100), Qt::white);
    const LayerId id = doc.currentLayerId();
    LayerProps p = doc.layer(id)->props;
    p.locked = true;
    must(doc.setLayerProps(id, p));
    EXPECT_EQ(EffectSession::begin(doc, settings(EffectKind::Invert)).error(), EditError::LayerLocked);
    const LayerId folder = doc.addFolder().value();
    doc.setCurrentLayer(folder);
    EXPECT_EQ(EffectSession::begin(doc, settings(EffectKind::Invert)).error(), EditError::NotARasterLayer);
}

// The job runs on threads of its own: starting it and showing what is done returns at once, even for a wide blur of a large
// layer, and the result comes in on its own.
TEST(EffectSession, ALargeLayerDoesNotHoldUpTheCaller) {
    Document doc(QSize(4000, 3000), Qt::white);
    const LayerId id = doc.currentLayerId();
    must(doc.fillLayer(id, QColor(30, 90, 200)));
    doc.paintTarget(id).value()->fill(QRect(1000, 0, 10, 3000), Qt::white);  // a blur of one flat colour changes nothing
    must(doc.setSelection(selection::rectangle(doc.size(), QRectF(0, 0, 2000, 3000), false)));
    auto session = EffectSession::begin(doc, settings(EffectKind::GaussianBlur, {60})).value();
    const auto start = std::chrono::steady_clock::now();
    session->compute();
    const bool doneAtOnce = session->update();
    const auto took = std::chrono::steady_clock::now() - start;
    EXPECT_FALSE(doneAtOnce);
    EXPECT_LT(took, 100ms);
    ASSERT_TRUE(session->waitForResult(120s));
    EXPECT_DOUBLE_EQ(session->progress(), 1.0);
    must(session->commit());
}

// While a slider is dragged: a layer of one colour, large enough that a Brightness job is still running when the next value
// comes, and the values the slider passes.
namespace {

const QSize kDragLayer(2048, 2048);
const QColor kDragColour(90, 120, 160);
constexpr double kDragValues[] = {-40, 40, -20, 20, -60, 60};

// Sets how long a job may run and still be shown whole for one test, so whether a job is young doesn't depend on the
// machine's speed.
class WholeWithin {
public:
    explicit WholeWithin(std::chrono::milliseconds limit) { EffectSession::setWholeWithinForTesting(limit); }
    ~WholeWithin() { EffectSession::setWholeWithinForTesting(EffectSession::kWholeWithin); }
    WholeWithin(const WholeWithin&) = delete;
    WholeWithin& operator=(const WholeWithin&) = delete;
};

EffectSettings brightness(double value) {
    return settings(EffectKind::BrightnessContrast, {value, 0});
}

// What each tile of the layer shows, one pixel of it: a whole result is one colour, a mix of two values is two.
std::set<std::array<Channel, 4>> tileColours(const TiledImage& image) {
    std::set<std::array<Channel, 4>> out;
    for (int y = 0; y < kDragLayer.height(); y += Tile::kSize)
        for (int x = 0; x < kDragLayer.width(); x += Tile::kSize)
            out.insert(image.pixel(x, y));
    return out;
}

// The drag layer: one colour, and a dot of its own in each tile (not where tileColours looks), so no two tiles are the same and a
// job works each out by itself.
void fillDragLayer(Document& doc) {
    const LayerId id = doc.currentLayerId();
    must(doc.fillLayer(id, kDragColour));
    TiledImage* pixels = doc.paintTarget(id).value();
    int k = 0;
    for (int y = 0; y < kDragLayer.height(); y += Tile::kSize)
        for (int x = 0; x < kDragLayer.width(); x += Tile::kSize, ++k)
            pixels->fill(QRect(x + 1, y + 1, 1, 1), QColor::fromRgb(QRgb(0xff000000u | unsigned(k))));
}

// The colour the drag layer shows at `value`.
std::array<Channel, 4> draggedColour(double value) {
    EffectSource one = source(QSize(Tile::kSize, Tile::kSize));
    one.pixels.fill(kDragColour);
    return renderEffect(one, brightness(value)).pixel(0, 0);
}

constexpr int kChanges = 40;  // values the slider passes
const double kNewest = kDragValues[(kChanges - 1) % std::size(kDragValues)];

struct Dragged {
    int looks = 0;
    int mixed = 0;    // looks that found tiles of two values
    int unknown = 0;  // looks that found a colour no value gives
    int waited = 0;   // values that waited for a running job
    int stillWaiting = 0;  // values still waiting after the updates before the next
};

// Until a job has planned its tiles it may be large, and a new value stops it: tests that want a value to meet a running job
// wait for this, so how fast the machine plans doesn't decide what they test.
void waitUntilPlanned(const EffectSession& session) {
    const auto until = std::chrono::steady_clock::now() + 30s;
    while (session.tileCount() < 0 && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(100us);
}

// The slider passes kChanges values, each once the job it meets has planned its tiles; between two, the layer is updated and
// looked at over and over, so a job's tiles shown before it finished are seen. A job on the drag layer takes longer than this,
// so the next value comes while it runs.
Dragged drag(EffectSession& session, const Document& doc) {
    constexpr auto kBetweenValues = 3ms;
    const TiledImage& pixels = doc.layer(doc.currentLayerId())->pixels;
    std::set<std::array<Channel, 4>> known = tileColours(pixels);
    for (const double v : kDragValues)
        known.insert(draggedColour(v));
    Dragged d;
    for (int i = 0; i < kChanges; ++i) {
        waitUntilPlanned(session);
        session.setSettings(brightness(kDragValues[i % std::size(kDragValues)]));
        d.waited += session.isWaiting() ? 1 : 0;
        for (const auto until = std::chrono::steady_clock::now() + kBetweenValues; std::chrono::steady_clock::now() < until; ++d.looks) {
            session.update();
            const auto shown = tileColours(pixels);
            d.mixed += shown.size() > 1 ? 1 : 0;
            d.unknown += shown.size() == 1 && !known.contains(*shown.begin()) ? 1 : 0;
        }
        d.stillWaiting += session.isWaiting() ? 1 : 0;
    }
    return d;
}

// One value's job, with nothing coming after it, looked at over and over until it is complete: whether its tiles went up as
// they finished, some look finding them over another value's.
bool tilesGoUpAsTheyFinish(EffectSession& session, const Document& doc, double value) {
    const TiledImage& pixels = doc.layer(doc.currentLayerId())->pixels;
    session.setSettings(brightness(value));
    bool mixed = false;
    for (const auto until = std::chrono::steady_clock::now() + 30s; !session.update() && std::chrono::steady_clock::now() < until;)
        mixed = mixed || tileColours(pixels).size() > 1;
    return mixed;
}

}

// A young job runs on while the slider moves, and the newest value waits for it: the layer only ever shows one value's whole
// result, never one value's tiles over another's, and ends on the newest value.
TEST(EffectSession, NewestValueWins) {
    const WholeWithin young(std::chrono::hours(1));
    Document doc(kDragLayer, Qt::white);
    fillDragLayer(doc);
    auto session = EffectSession::begin(doc, brightness(0)).value();
    session->compute();
    const Dragged d = drag(*session, doc);
    EXPECT_EQ(d.mixed, 0) << "of " << d.looks << " looks at the layer, these found tiles of two values";
    EXPECT_EQ(d.unknown, 0);
    EXPECT_GT(d.waited, 0) << "no value came while a job ran, so this tested nothing";
    ASSERT_TRUE(session->waitForResult(30s));
    EXPECT_EQ(session->settings(), brightness(kNewest));
    EXPECT_EQ(tileColours(doc.layer(doc.currentLayerId())->pixels), (std::set{draggedColour(kNewest)}));
}

// Past the limit a job is as before: a new value stops it, and its tiles go up as they finish. (A value meeting a job that has
// finished but isn't shown yet waits for the next update, which shows it and starts the value's job.)
TEST(EffectSession, NewValueStopsLongJob) {
    const WholeWithin none(0ms);
    Document doc(kDragLayer, Qt::white);
    fillDragLayer(doc);
    auto session = EffectSession::begin(doc, brightness(kDragValues[1])).value();
    session->compute();
    const Dragged d = drag(*session, doc);
    EXPECT_EQ(d.stillWaiting, 0) << "a value waited past the updates after it";
    EXPECT_EQ(d.unknown, 0);
    ASSERT_TRUE(session->waitForResult(30s));
    EXPECT_EQ(session->settings(), brightness(kNewest));
    EXPECT_EQ(tileColours(doc.layer(doc.currentLayerId())->pixels), (std::set{draggedColour(kNewest)}));
    EXPECT_TRUE(tilesGoUpAsTheyFinish(*session, doc, kDragValues[0]));
}

// A job over more tiles than the limit is as before, however young: a new value stops it and nothing waits, and its tiles go up
// as they finish.
TEST(EffectSession, BigJobRunsAsBefore) {
    const WholeWithin young(std::chrono::hours(1));
    constexpr int kFewTiles = 16;  // the drag layer has 1,024
    EffectSession::setWholeMostTilesForTesting(kFewTiles);
    struct Reset {
        ~Reset() { EffectSession::setWholeMostTilesForTesting(EffectSession::kWholeMostTiles); }
    } reset;
    Document doc(kDragLayer, Qt::white);
    fillDragLayer(doc);
    auto session = EffectSession::begin(doc, brightness(kDragValues[1])).value();  // a value that changes the layer: tiles to plan
    session->compute();
    const Dragged d = drag(*session, doc);
    EXPECT_EQ(d.waited, 0) << "a value waited for a job over more tiles than the limit";
    EXPECT_EQ(session->settings(), brightness(kNewest)) << "the newest value's job runs, the drag just over";
    EXPECT_EQ(d.unknown, 0);
    ASSERT_TRUE(session->waitForResult(30s));
    EXPECT_EQ(tileColours(doc.layer(doc.currentLayerId())->pixels), (std::set{draggedColour(kNewest)}));
    EXPECT_TRUE(tilesGoUpAsTheyFinish(*session, doc, kDragValues[0]));
}

// A value waiting for a job that runs on past the limit doesn't wait for it to finish: the job stops, as a new value stops a job
// past the limit, and the value's own starts.
TEST(EffectSession, WaitingValueStopsJob) {
    std::optional<WholeWithin> limit(std::in_place, std::chrono::hours(1));
    Document doc(kDragLayer, Qt::white);
    fillDragLayer(doc);
    auto session = EffectSession::begin(doc, brightness(-40)).value();
    session->compute();
    waitUntilPlanned(*session);
    session->setSettings(brightness(40));
    ASSERT_TRUE(session->isWaiting());
    limit.emplace(0ms);  // the running job is now past the limit
    session->update();
    EXPECT_FALSE(session->isWaiting());
    EXPECT_EQ(session->settings(), brightness(40));
    ASSERT_TRUE(session->waitForResult(30s));
    EXPECT_EQ(tileColours(doc.layer(doc.currentLayerId())->pixels), (std::set{draggedColour(40)}));
}

// OK keeps the newest value though it was still waiting; Cancel puts the layer back though a value was.
TEST(EffectSession, OkAppliesWaitingValue) {
    const WholeWithin young(std::chrono::hours(1));
    Document doc(kDragLayer, Qt::white);
    const LayerId id = doc.currentLayerId();
    fillDragLayer(doc);
    const auto before = tileColours(doc.layer(id)->pixels);
    const int steps = doc.undoStack()->count();
    {
        auto session = EffectSession::begin(doc, brightness(-40)).value();
        session->compute();
        waitUntilPlanned(*session);
        session->setSettings(brightness(40));
        session->setSettings(brightness(20));
        EXPECT_TRUE(session->isWaiting());
        ASSERT_TRUE(session->waitForResult(30s));
        must(session->commit());
    }
    EXPECT_EQ(tileColours(doc.layer(id)->pixels), (std::set{draggedColour(20)}));
    EXPECT_EQ(doc.undoStack()->count(), steps + 1);
    must(doc.undo());
    {
        auto session = EffectSession::begin(doc, brightness(-40)).value();
        session->compute();
        waitUntilPlanned(*session);
        session->setSettings(brightness(60));
        EXPECT_TRUE(session->isWaiting());
        session->cancel();
    }
    EXPECT_EQ(tileColours(doc.layer(id)->pixels), before);
    EXPECT_EQ(doc.undoStack()->count(), steps + 1) << "Cancel records nothing; OK's step is still there to redo";
}

// Effects with a layer's mask as the target: they change the mask, its values taken as an opaque grey picture.

namespace {

constexpr int kShown = SelectionMask::kOne;

// Shown on `area`, hidden elsewhere, where the mask has no tiles at all.
SelectionMask maskShowing(const QSize& canvas, const QRect& area) {
    SelectionMask mask(canvas);
    mask.keepOffCanvas();
    mask.fillRect(area, kShown);
    mask.squeeze();
    return mask;
}

// The current layer given `mask`, which becomes the target, over a layer filled red.
void giveMask(Document& doc, const SelectionMask& mask) {
    must(doc.fillLayer(doc.currentLayerId(), Qt::red));
    must(doc.pasteLayerMask(doc.currentLayerId(), mask));
    ASSERT_TRUE(doc.maskTarget());
}

const SelectionMask& maskOf(const Document& doc) {
    return *doc.currentLayer()->mask;
}

EditResult<> runToEnd(Document& doc, const EffectSettings& s) {
    auto session = EffectSession::begin(doc, s);
    if (!session)
        return EditResult<>::failure(session.error());
    EXPECT_TRUE(session.value()->waitForResult(30s));
    return session.value()->commit();
}

// The mask as the opaque grey layer it stands for.
TiledImage greyLayerOf(const SelectionMask& mask) {
    TiledImage grey(mask.size());
    for (int y = 0; y < mask.size().height(); ++y)
        for (int x = 0; x < mask.size().width(); ++x) {
            Channel* p = grey.writableTile(x / Tile::kSize, y / Tile::kSize)->at(x % Tile::kSize, y % Tile::kSize);
            std::fill_n(p, 3, static_cast<Channel>(mask.at(x, y)));
            p[3] = kChannelOne;
        }
    return grey;
}

}

// The hidden half has no tiles: the blur reads it as hidden, and shows part of it, as a Gaussian's edge.
TEST(EffectOnMask, BlurSoftensItsEdge) {
    const QSize canvas(256, 192);
    Document doc(canvas, Qt::white);
    giveMask(doc, maskShowing(canvas, QRect(0, 0, 128, 192)));
    const QImage pixels = doc.currentLayer()->pixels.toImage();
    constexpr double kSigma = 8;
    must(runToEnd(doc, settings(EffectKind::GaussianBlur, {kSigma})));
    for (const int x : {100, 120, 127, 128, 136, 150}) {
        const double want = 0.5 * std::erfc((x + 0.5 - 128) / (kSigma * std::numbers::sqrt2));
        EXPECT_NEAR(maskOf(doc).at(x, 90) / double(kShown), want, 0.005) << "x " << x;
    }
    EXPECT_EQ(maskOf(doc).at(10, 90), kShown);
    EXPECT_EQ(maskOf(doc).at(250, 90), 0);
    EXPECT_EQ(doc.currentLayer()->pixels.toImage(), pixels) << "the layer's own pixels stay";
}

// The canvas's border carries on outwards, as on a layer: a mask shown up to it, or all over, doesn't fade there. The canvas isn't
// a whole number of tiles, and each blur has its own way of working (direct, reduced, along a line).
TEST(EffectOnMask, BlurKeepsTheCanvasBorder) {
    const QSize canvas(300, 200);
    const EffectSettings blurs[] = {settings(EffectKind::GaussianBlur, {5}), settings(EffectKind::GaussianBlur, {40}),
                                    settings(EffectKind::MotionBlur, {30, 50}), settings(EffectKind::RadialBlur, {40, 50, 50})};
    for (const EffectSettings& blur : blurs) {
        Document doc(canvas, Qt::white);
        giveMask(doc, maskShowing(canvas, QRect(QPoint(0, 0), canvas)));
        const int steps = doc.undoStack()->count();
        EXPECT_EQ(runToEnd(doc, blur).error(), EditError::NoChange) << qPrintable(effectTitle(blur));
        EXPECT_EQ(doc.undoStack()->count(), steps);
        EXPECT_EQ(maskOf(doc).at(0, 0), kShown);
        EXPECT_EQ(maskOf(doc).at(299, 199), kShown);
    }
    Document doc(canvas, Qt::white);
    giveMask(doc, maskShowing(canvas, QRect(0, 0, 150, 200)));
    must(runToEnd(doc, blurs[0]));
    EXPECT_EQ(maskOf(doc).at(0, 0), kShown);
    EXPECT_EQ(maskOf(doc).at(0, 199), kShown);
}

TEST(EffectOnMask, InvertSwapsShownAndHidden) {
    const QSize canvas(300, 200);
    Document doc(canvas, Qt::white);
    giveMask(doc, maskShowing(canvas, QRect(0, 0, 100, 200)));
    must(runToEnd(doc, settings(EffectKind::Invert)));
    EXPECT_EQ(maskOf(doc).at(99, 50), 0);
    EXPECT_EQ(maskOf(doc).at(100, 50), kShown);
    EXPECT_EQ(maskOf(doc).at(299, 199), kShown) << "where the mask had no tile";
    EXPECT_TRUE(SelectionMask::isFull(maskOf(doc).tile(2, 1))) << "a wholly shown tile is the shared one";
    EXPECT_EQ(maskOf(doc).tile(0, 1), nullptr) << "a wholly hidden one isn't kept";
}

TEST(EffectOnMask, BrightnessMovesItsValues) {
    const QSize canvas(128, 128);
    Document doc(canvas, Qt::white);
    SelectionMask mask(canvas);
    mask.fillRect(QRect(0, 0, 64, 128), kShown / 4);
    giveMask(doc, mask);
    must(runToEnd(doc, settings(EffectKind::BrightnessContrast, {50, 0})));
    EXPECT_NEAR(maskOf(doc).at(10, 10), kShown * 0.625, 1) << "half the way from a quarter to all shown";
    EXPECT_NEAR(maskOf(doc).at(100, 10), kShown * 0.5, 1) << "half the way from hidden";
}

// Each effect offered on a mask gives what it gives an opaque layer of the same grey, to the last bit.
TEST(EffectOnMask, MatchesAGreyLayer) {
    const QSize canvas(200, 150);
    SelectionMask mask = maskShowing(canvas, QRect(30, 20, 90, 70));
    mask.fillRect(QRect(100, 60, 60, 60), kShown / 5 * 2);
    const EffectSettings cases[] = {
        settings(EffectKind::BrightnessContrast, {20, 40}),
        settings(EffectKind::Levels, {30, 220, 1.6, 10, 240}),
        settings(EffectKind::Invert),
        settings(EffectKind::Posterize, {4}),
        settings(EffectKind::GaussianBlur, {6}),
        settings(EffectKind::GaussianBlur, {30}),
        settings(EffectKind::MotionBlur, {30, 40}),
        settings(EffectKind::RadialBlur, {20, 50, 50}),
        settings(EffectKind::UnsharpMask, {250, 3, 0}),
        settings(EffectKind::AddNoise, {20}),
    };
    for (const EffectSettings& s : cases) {
        Document doc(canvas, Qt::white);
        giveMask(doc, mask);
        must(runToEnd(doc, s));
        EffectSource grey = source(canvas);
        grey.pixels = greyLayerOf(mask);
        grey.keepAlpha = true;
        const TiledImage want = renderEffect(grey, s);
        int wrong = 0;
        for (int y = 0; y < canvas.height(); ++y)
            for (int x = 0; x < canvas.width(); ++x)
                wrong += maskOf(doc).at(x, y) != want.pixel(x, y)[0];
        EXPECT_EQ(wrong, 0) << qPrintable(effectTitle(s));
    }
}

TEST(EffectOnMask, OnlyTheSelectionChanges) {
    const QSize canvas(200, 200);
    Document doc(canvas, Qt::white);
    giveMask(doc, maskShowing(canvas, QRect(0, 0, 100, 200)));
    must(doc.setSelection(selection::marquee(canvas, QPoint(50, 50), QPoint(149, 149))));
    ASSERT_TRUE(doc.maskTarget());
    must(runToEnd(doc, settings(EffectKind::Invert)));
    EXPECT_EQ(maskOf(doc).at(75, 75), 0);
    EXPECT_EQ(maskOf(doc).at(125, 75), kShown);
    EXPECT_EQ(maskOf(doc).at(49, 75), kShown);
    EXPECT_EQ(maskOf(doc).at(150, 75), 0);
    EXPECT_EQ(maskOf(doc).at(75, 150), kShown);
}

TEST(EffectOnMask, OkIsOneUndoStep) {
    const QSize canvas(300, 200);
    Document doc(canvas, Qt::white);
    giveMask(doc, maskShowing(canvas, QRect(0, 0, 150, 200)));
    const SelectionMask before = maskOf(doc);
    const int steps = doc.undoStack()->count();
    must(runToEnd(doc, settings(EffectKind::GaussianBlur, {10})));
    const SelectionMask after = maskOf(doc);
    EXPECT_FALSE(after == before);
    EXPECT_EQ(doc.undoStack()->count(), steps + 1);
    EXPECT_EQ(doc.undoStack()->undoText(), QStringLiteral("Gaussian Blur"));
    must(doc.undo());
    EXPECT_TRUE(maskOf(doc) == before);
    EXPECT_TRUE(doc.maskTarget());
    must(doc.redo());
    EXPECT_TRUE(maskOf(doc) == after);
}

// The canvas shows each preview, the last settings win, and Cancel leaves the mask and the undo list as they were.
TEST(EffectOnMask, PreviewCancelReverts) {
    const QSize canvas(300, 200);
    Document doc(canvas, Qt::white);
    giveMask(doc, maskShowing(canvas, QRect(0, 0, 150, 200)));
    const SelectionMask before = maskOf(doc);
    const int steps = doc.undoStack()->count();
    const QRgb red = doc.projection().pixel(20, 20), white = doc.projection().pixel(250, 20);
    auto session = EffectSession::begin(doc, settings(EffectKind::BrightnessContrast, {-100, 0})).value();
    ASSERT_TRUE(session->waitForResult(10s));
    EXPECT_EQ(doc.projection().pixel(20, 20), white) << "all hidden";
    session->setSettings(settings(EffectKind::Invert));
    ASSERT_TRUE(session->waitForResult(10s));
    EXPECT_EQ(doc.projection().pixel(20, 20), white);
    EXPECT_EQ(doc.projection().pixel(250, 20), red);
    session->setPreview(false);
    EXPECT_TRUE(maskOf(doc).at(20, 20) == kShown && maskOf(doc).at(250, 20) == 0) << "Preview off: the old mask";
    EXPECT_EQ(doc.projection().pixel(250, 20), white);
    session->setPreview(true);
    EXPECT_EQ(doc.projection().pixel(250, 20), red);
    session->cancel();
    EXPECT_TRUE(maskOf(doc) == before);
    EXPECT_EQ(doc.projection().pixel(20, 20), red);
    EXPECT_EQ(doc.undoStack()->count(), steps);
}

// A large job's tiles go up as they finish, a few here and there: together they are the whole result, and Cancel in the middle
// leaves the mask as it was.
TEST(EffectOnMask, BigJobShowsTilesAsTheyCome) {
    EffectSession::setWholeMostTilesForTesting(0);
    const QSize canvas(1000, 700);
    const SelectionMask mask = maskShowing(canvas, QRect(300, 200, 400, 300));
    const EffectSettings blur = settings(EffectKind::GaussianBlur, {12});
    Document doc(canvas, Qt::white);
    giveMask(doc, mask);
    {
        auto session = EffectSession::begin(doc, blur).value();
        session->compute();
        while (maskOf(doc) == mask && !session->update())
            std::this_thread::sleep_for(1ms);
        EXPECT_FALSE(maskOf(doc) == mask);
        session->cancel();
    }
    EXPECT_TRUE(maskOf(doc) == mask);
    {
        auto session = EffectSession::begin(doc, blur).value();
        session->compute();
        while (!session->update())
            std::this_thread::sleep_for(1ms);
        must(session->commit());
    }
    EffectSession::setWholeMostTilesForTesting(EffectSession::kWholeMostTiles);
    const SelectionMask inPieces = maskOf(doc);
    must(doc.undo());
    must(runToEnd(doc, blur));
    EXPECT_TRUE(inPieces == maskOf(doc));
}

TEST(EffectOnMask, FoldersAndTextTakeThem) {
    const QSize canvas(128, 128);
    Document doc(canvas, Qt::white);
    for (const LayerId id : {doc.addFolder().value(), doc.addTextLayer(TextContent{}).value()}) {
        must(doc.pasteLayerMask(id, maskShowing(canvas, QRect(0, 0, 64, 128))));
        ASSERT_TRUE(doc.maskTarget());
        must(runToEnd(doc, settings(EffectKind::Invert)));
        EXPECT_EQ(maskOf(doc).at(10, 10), 0);
        EXPECT_EQ(maskOf(doc).at(100, 10), kShown);
        doc.setMaskTarget(false);
        EXPECT_FALSE(EffectSession::begin(doc, settings(EffectKind::Invert))) << "their own pixels stay refused";
    }
}

TEST(EffectOnMask, RefusedWherePaintingIs) {
    const QSize canvas(100, 100);
    Document doc(canvas, Qt::white);
    giveMask(doc, maskShowing(canvas, QRect(0, 0, 50, 100)));
    const auto refusal = [&](auto&& change) {
        LayerProps p = doc.currentLayer()->props;
        change(p);
        must(doc.setLayerProps(doc.currentLayerId(), p));
        const EditError why = EffectSession::begin(doc, settings(EffectKind::Invert)).error();
        must(doc.undo());
        return why;
    };
    EXPECT_EQ(refusal([](LayerProps& p) { p.locked = true; }), EditError::LayerLocked);
    EXPECT_EQ(refusal([](LayerProps& p) { p.visible = false; }), EditError::LayerHidden);
    EXPECT_EQ(refusal([](LayerProps& p) { p.maskEnabled = false; }), EditError::MaskDisabled);
    ASSERT_TRUE(doc.newFrame());
    giveMask(doc, maskShowing(canvas, QRect(0, 0, 50, 100)));
    must(doc.setTrackLocked(doc.currentTrack(), true));
    ASSERT_TRUE(doc.maskTarget());
    EXPECT_EQ(EffectSession::begin(doc, settings(EffectKind::Invert)).error(), EditError::TrackLocked);
}

// As Fill leaves it: past the canvas a mask can't tell hidden from never drawn on.
TEST(EffectOnMask, KeepsWhatLiesPastTheCanvas) {
    const QSize canvas(100, 100);
    Document doc(canvas, Qt::white);
    giveMask(doc, maskShowing(canvas, QRect(50, 0, 200, 100)));
    must(runToEnd(doc, settings(EffectKind::Invert)));
    EXPECT_EQ(maskOf(doc).at(80, 50), 0);
    EXPECT_EQ(maskOf(doc).at(20, 50), kShown);
    std::array<std::uint16_t, 150> past{};
    maskOf(doc).storedRow(50, 100, static_cast<int>(past.size()), past.data());
    EXPECT_TRUE(std::ranges::all_of(past, [](std::uint16_t v) { return v == kShown; }));
}

// With the layer as the target its mask changes nothing: the pixels every effect gives are the renderer's own, and the mask stays.
TEST(EffectSession, MaskedLayerAsBefore) {
    const QSize canvas(200, 150);
    for (const EffectSpec& spec : allEffects()) {
        Document doc(canvas, Qt::white);
        giveMask(doc, maskShowing(canvas, QRect(0, 0, 90, 150)));
        must(doc.fillLayer(doc.currentLayerId(), Qt::white));
        doc.setMaskTarget(false);
        must(doc.setSelection(selection::marquee(canvas, QPoint(20, 20), QPoint(120, 90))));
        must(doc.fillLayer(doc.currentLayerId(), QColor(190, 70, 40)));
        must(doc.deselect());
        EffectSettings s = EffectSettings::start(spec.kind, canvas);
        if (isIdentity(s))
            s.values[0] = 30;
        EffectSource layer = source(canvas);
        layer.pixels = doc.currentLayer()->pixels;
        const SelectionMask mask = maskOf(doc);
        must(runToEnd(doc, s));
        const TiledImage want = renderEffect(layer, s);
        for (const auto& [c, tile] : want.tiles()) {
            const Tile* got = doc.currentLayer()->pixels.tile(c.x, c.y);
            EXPECT_TRUE(got && got->px == tile->px) << spec.title << " tile " << c.x << ", " << c.y;
        }
        EXPECT_TRUE(maskOf(doc) == mask) << spec.title;
    }
}
