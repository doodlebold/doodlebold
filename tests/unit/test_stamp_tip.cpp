#include "core/brush/BrushSettings.h"
#include "core/document/Document.h"
#include "core/io/FileLimits.h"
#include "core/paint/StrokeController.h"
#include "core/raster/Channel.h"
#include "core/raster/TiledImage.h"
#include "core/stroke/PaperGrain.h"
#include "core/stroke/RebuiltStroke.h"
#include "core/stroke/StampForm.h"
#include "core/stroke/StampTip.h"
#include "core/stroke/StrokeMerge.h"
#include "core/util/Maths.h"
#include "core/util/ParallelFor.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <numbers>
#include <random>
#include <string>
#include <vector>

using namespace doodlebold;

namespace {

InputSample pen(double x, double y, double pressure) {
    InputSample sample;
    sample.pos = QPointF(x, y);
    sample.pressure = pressure;
    sample.kind = PointerKind::Pen;
    return sample;
}

// The neutral starting values on a tool that lays colour, with the plain form: the round tip with no tool's shaping or mixing.
BrushSettings plainTip() {
    BrushSettings settings = defaultSettings(ToolType::PixelArtPen);
    settings.tool = ToolType::Smudge;
    settings.form = RebuiltStroke::kPlainForm;
    return settings;
}

// Plain stamps without mixing: the round tip with no tool's shaping, since every tool now shapes or mixes its own.
BrushSettings stamped(int size, int density = 100) {
    BrushSettings settings = plainTip();
    settings.size = size;
    settings.density = density;
    settings.pressureSize = false;
    settings.pressureDensity = false;
    return settings;
}

double alphaAt(const TiledImage& image, int x, int y) {
    return image.pixel(x, y)[3] / static_cast<double>(kChannelOne);
}

TiledImage straightLine(const BrushSettings& settings, double step = 7.0) {
    TiledImage image(QSize(600, 200));
    RebuiltStroke stroke;
    stroke.begin(&image, Qt::black, settings, pen(20.0, 100.5, 1.0));
    for (double x = 20.0 + step; x <= 580.0; x += step)
        stroke.add(pen(x, 100.5, 1.0));
    stroke.end();
    return image;
}

// A circle of radius 100 drawn through twelve samples, a 2 px line at full pressure.
TiledImage ring(ToolType tool, bool plain = false, int stabilizer = -1) {
    BrushSettings settings = plain ? plainTip() : defaultSettings(tool);
    if (stabilizer >= 0)
        settings.stabilizer = StabilizerLevel{stabilizer};
    settings.size = 20;
    settings.pressureSize = false;
    TiledImage image(QSize(300, 300));
    RebuiltStroke stroke;
    const auto onRing = [](int step) {
        const double angle = step * std::numbers::pi / 6.0;
        return pen(150.0 + 100.0 * std::cos(angle), 150.0 + 100.0 * std::sin(angle), 1.0);
    };
    stroke.begin(&image, Qt::black, settings, onRing(0));
    for (int step = 1; step <= 12; ++step)
        stroke.add(onRing(step));
    stroke.end();
    return image;
}

TiledImage click(const BrushSettings& settings) {
    TiledImage image(QSize(200, 200));
    RebuiltStroke stroke;
    stroke.begin(&image, Qt::black, settings, pen(100.5, 100.5, 1.0));
    stroke.end();
    return image;
}

}

TEST(Stamps, EveryToolButTheMixingBrushLaysThem) {
    RoundTip plain;
    EXPECT_TRUE(laysStamps(plain));
    RoundTip mixing;
    mixing.mixing.kind = TipMixing::Kind::Brush;
    EXPECT_FALSE(laysStamps(mixing));
}

// From fullCoverageFrom on, coverageOf's min(1, ...) is 1, for every density past it, so skipping expm1 there gives the same coverage:
// every float up to where expm1 is -1 is checked, for the Pencil's, the Eraser's and two soft tools' fullAt (A1, A2).
TEST(Stamps, CoverageIsFullFromWhereItSaysForEveryDensityPast) {
    const float pencil = static_cast<float>(-maths::expm1(-12.0));
    const float eraser = static_cast<float>(-maths::expm1(-1.5 * std::pow(8.0, 0.8)) * 0.99);
    for (const float fullAt : {pencil, eraser, static_cast<float>(-maths::expm1(-1.5)), 0.9f}) {
        const auto full = [fullAt](float perShape) { return -maths::expm1(-perShape) / fullAt >= 1.0f; };
        const float from = fullCoverageFrom(fullAt);
        ASSERT_TRUE(std::isfinite(from));
        EXPECT_FALSE(full(std::nextafter(from, 0.0f)));
        int notFull = 0;
        for (float x = from; maths::expm1(-x) > -1.0f; x = std::nextafter(x, 100.0f))
            notFull += full(x) ? 0 : 1;
        EXPECT_EQ(notFull, 0) << fullAt;
        const double inDoubles = fullCoverageFromInDoubles(fullAt);
        const auto fullInDoubles = [fullAt](double perShape) { return -maths::expm1(-perShape) / fullAt >= 1.0; };
        EXPECT_FALSE(fullInDoubles(std::nextafter(inDoubles, 0.0)));
        double x = inDoubles;
        for (int i = 0; i < 1 << 22; ++i, x = std::nextafter(x, 100.0))
            notFull += fullInDoubles(x) ? 0 : 1;
        EXPECT_EQ(notFull, 0) << fullAt;
    }
    EXPECT_EQ(fullCoverageFrom(1.5f), std::numeric_limits<float>::infinity());
}

// The merge's inline rounding gives std::lround's integer for every float the merge's channels can be, |x| up to 2^17: all of them
// are checked, each sign (A2).
TEST(Stamps, TheMergesRoundingIsLroundsForEveryFloatItCanMeet) {
    const std::uint32_t last = std::bit_cast<std::uint32_t>(131072.0f);
    std::int64_t differ = 0;
    for (std::uint32_t bits = 0; bits <= last; ++bits) {
        const float x = std::bit_cast<float>(bits);
        // Not std::lround itself: MinGW's gives 1 for the float just under a half. A double holds each of these floats and a half more
        // closely than they are apart, so this is exact.
        const long nearest = static_cast<long>(std::floor(static_cast<double>(x) + 0.5));
        differ += roundToNearest(x) != nearest;
        differ += roundToNearest(-x) != -nearest;
    }
    EXPECT_EQ(differ, 0);
}

// The merge lays a pixel's four channels at once where it has SSE2: the same pixels as channel by channel, over and erasing, for
// coverages all through 0 to 1 over pixels from empty to solid and paint from clear to opaque.
TEST(Stamps, TheMergesFourChannelsAtOnceGiveThePixelsOfOneAtATime) {
    constexpr std::uint32_t kCoverageStride = 251;  // float bits between the coverages tried: about 4 million of them from 0 to 1
    const std::uint32_t last = std::bit_cast<std::uint32_t>(1.0f);
    const std::array<std::array<Channel, 4>, 5> belows{
        {{0, 0, 0, 0}, {65535, 65535, 65535, 65535}, {1200, 30000, 64000, 65535}, {0, 0, 9, 40000}, {32767, 32768, 32769, 32768}}};
    const std::array<std::pair<std::array<float, 3>, float>, 3> paints{
        {{{0.2f, 0.3f, 0.6f}, 1.0f}, {{0.0f, 0.1f, 0.25f}, 0.25f}, {{1.0f, 1.0f, 1.0f}, 1.0f}}};
    std::int64_t differ = 0;
    for (std::uint32_t bits = 0; bits <= last; bits = bits + kCoverageStride > last && bits < last ? last : bits + kCoverageStride) {
        const float coverage = std::bit_cast<float>(bits);
        for (const auto& below : belows) {
            for (const auto& [premultiplied, alpha] : paints) {
                std::array<Channel, 4> atOnce = below, byChannel = below;
                overPixelForTesting(atOnce.data(), premultiplied, alpha, coverage, false);
                overPixelForTesting(byChannel.data(), premultiplied, alpha, coverage, true);
                differ += atOnce != byChannel;
            }
            std::array<Channel, 4> atOnce = below, byChannel = below;
            erasePixelForTesting(atOnce.data(), coverage, false);
            erasePixelForTesting(byChannel.data(), coverage, true);
            differ += atOnce != byChannel;
        }
    }
    EXPECT_EQ(differ, 0);
}

TEST(Stamps, SpacingIsAShareOfEachStampsOwnDiameter) {
    EXPECT_DOUBLE_EQ(stampSpacing(50.0), 5.0);
    EXPECT_DOUBLE_EQ(stampSpacing(20.0), 2.0);
    EXPECT_DOUBLE_EQ(stampSpacing(1.0), 0.25) << "never closer than a quarter of a pixel";
}

TEST(Stamps, TheRimRunsFromTheCoreToNothing) {
    for (int edge = 0; edge < kEdgePresets; ++edge) {
        const Stamp stamp{QPointF(), 40.0, 30.0, 1.0};
        EXPECT_DOUBLE_EQ(stampCoverage(stamp, edge, 0.0), 1.0) << edge;
        EXPECT_DOUBLE_EQ(stampCoverage(stamp, edge, 10.0), 1.0) << "the core is solid, edge " << edge;
        EXPECT_DOUBLE_EQ(stampCoverage(stamp, edge, 40.5), 0.0) << edge;
        double last = 1.0;
        for (double d = 10.0; d <= 40.5; d += 0.5) {
            EXPECT_LE(stampCoverage(stamp, edge, static_cast<float>(d)), last + 1e-12) << edge << " at " << d;
            last = stampCoverage(stamp, edge, static_cast<float>(d));
        }
    }
}

TEST(Stamps, AFirmerEdgeHoldsOnLonger) {
    const Stamp stamp{QPointF(), 40.0, 30.0, 1.0};
    for (int edge = 1; edge < kEdgePresets; ++edge)
        EXPECT_GT(stampCoverage(stamp, edge, 30.0), stampCoverage(stamp, edge - 1, 30.0)) << edge;
}

TEST(Stamps, AHardStampsEdgeIsOneAntialiasedPixel) {
    const Stamp stamp{QPointF(), 20.0, 1.0, 1.0};
    EXPECT_DOUBLE_EQ(stampCoverage(stamp, 0, 19.5), 1.0);
    EXPECT_DOUBLE_EQ(stampCoverage(stamp, 0, 20.0), 0.5);
    EXPECT_DOUBLE_EQ(stampCoverage(stamp, 0, 20.5), 0.0);
}

// The Pencil: Curve Interpolation is on. With the Stabilizer on, halfway between two samples the arc is 3.4 px outside their
// chord; at Stabilizer 0 the stamps go straight from sample to sample, as the reference's Pencil does there. Checked between the
// fourth and fifth samples, away from the ends, where there's no sample on one side.
TEST(Stamps, ThePencilFollowsACurveThroughItsSamples) {
    const double arc = 100.0, chord = 100.0 * std::cos(std::numbers::pi / 12.0);
    const auto at = [](const TiledImage& image, double radius) {
        const double angle = 7.0 * std::numbers::pi / 12.0;
        return alphaAt(image, static_cast<int>(150.0 + radius * std::cos(angle)), static_cast<int>(150.0 + radius * std::sin(angle)));
    };
    const TiledImage pencil = ring(ToolType::Pencil, false, 3);
    EXPECT_GT(at(pencil, arc), 0.5);
    EXPECT_LT(at(pencil, chord), 0.05);
    const TiledImage straight = ring(ToolType::Pencil, false, 0);
    EXPECT_LT(at(straight, arc), 0.05) << "at Stabilizer 0 straight from sample to sample";
    EXPECT_GT(at(straight, chord), 0.5);
    const TiledImage plain = ring(ToolType::Smudge, true);
    EXPECT_LT(at(plain, arc), 0.05) << "other tools still go straight from sample to sample";
    EXPECT_GT(at(plain, chord), 0.5);
}

namespace {

// How many pixels across the top edge of a straight Pencil line fade from 10 % to 90 %: the whole side, which lies inside the image at
// this Size (on the reference's lines at 200 px: 60, 32, 18, 8 and 1 px from the 1st Shape to the 5th; trial).
int pencilEdgeFade(int edge, int sharpness = 50) {
    BrushSettings settings = defaultSettings(ToolType::Pencil);
    settings.size = 1000;
    settings.pressureSize = false;
    settings.edge = edge;
    settings.sharpness = sharpness;
    const TiledImage image = straightLine(settings);
    int fade = 0;
    for (int y = 0; y <= 100; ++y) {
        const double alpha = alphaAt(image, 300, y);
        fade += alpha > 0.1 && alpha < 0.9 ? 1 : 0;
    }
    return fade;
}

}

// The Pencil's Shape and Sharpness: the five Shape buttons go from very soft to hard, and Sharpness barely
// changes a soft one.
TEST(Stamps, ThePencilsShapeButtonsGoFromSoftToHard) {
    int softer = 1000;
    for (int edge = 0; edge < kEdgePresets; ++edge) {
        const int fade = pencilEdgeFade(edge);
        EXPECT_LT(fade, softer) << "Shape " << edge + 1;
        softer = fade;
    }
    EXPECT_GE(pencilEdgeFade(0), 10) << "about 30 % of the width";
    EXPECT_LE(pencilEdgeFade(kEdgePresets - 1), 2);
    EXPECT_NEAR(pencilEdgeFade(0, 0), pencilEdgeFade(0, 100), 1);
}

TEST(Stamps, AHardLinesEdgeStaysAPixelWide) {
    BrushSettings settings = stamped(200);
    settings.sharpness = 100;
    const TiledImage image = straightLine(settings);
    EXPECT_GT(alphaAt(image, 300, 109), 0.99);
    EXPECT_NEAR(alphaAt(image, 300, 110), 0.5, 0.1) << "overlapping stamps don't build up the outline";
    EXPECT_LT(alphaAt(image, 300, 111), 0.01);
}

TEST(Stamps, AClickIsOneStamp) {
    BrushSettings settings = stamped(200, 100);
    settings.sharpness = 100;
    const TiledImage image = click(settings);
    const double centre = alphaAt(image, 100, 100);
    EXPECT_GT(centre, 0.05);
    EXPECT_NEAR(alphaAt(image, 100, 109), centre, 0.002) << "one even disc";
    EXPECT_NEAR(alphaAt(image, 100, 110), centre / 2.0, 0.02) << "20 px across";
    EXPECT_LT(alphaAt(image, 100, 111), 0.001);
}

TEST(Stamps, HowOftenThePenReportsChangesLittle) {
    BrushSettings settings = stamped(300, 60);
    settings.sharpness = 30;
    const TiledImage often = straightLine(settings, 3.0);
    const TiledImage seldom = straightLine(settings, 17.0);
    for (const int y : {100, 105, 110, 114})
        EXPECT_NEAR(alphaAt(often, 300, y), alphaAt(seldom, 300, y), 0.01) << y;
}

TEST(Stamps, ASoftStampThatSticksOutIsLimitedByItsNeighbours) {
    BrushSettings settings = stamped(300, 100);
    settings.sharpness = 0;
    settings.pressureSize = true;
    settings.minSize = 0;
    settings.sensitivitySize = 100;
    TiledImage image(QSize(400, 200));
    RebuiltStroke stroke;
    stroke.begin(&image, Qt::black, settings, pen(20.0, 100.5, 0.3));
    for (double x = 25.0; x <= 380.0; x += 5.0)
        stroke.add(pen(x, 100.5, std::abs(x - 200.0) < 1.0 ? 1.0 : 0.3));
    stroke.end();
    EXPECT_LT(alphaAt(image, 200, 100 + 12), 0.05) << "the one wide sample doesn't show past the others";
}

TEST(Stamps, AnEvenSoftLineHasNoBands) {
    BrushSettings settings = stamped(1500, 60);
    settings.sharpness = 0;
    const TiledImage image = straightLine(settings);
    double lowest = 1.0;
    double highest = 0.0;
    for (int x = 250; x <= 350; ++x) {
        lowest = std::min(lowest, alphaAt(image, x, 100));
        highest = std::max(highest, alphaAt(image, x, 100));
    }
    EXPECT_LT(highest - lowest, 0.004);
}

// Stage 4: Density is what a whole line looks like, not a stamp's opacity.
TEST(StampDensity, ALongLineReachesDensityAlongItsCentre) {
    for (const int size : {30, 200, 1200}) {
        for (const int sharpness : {0, 50, 100}) {
            for (const int density : {20, 50, 80, 100}) {
                BrushSettings settings = stamped(size, density);
                settings.sharpness = sharpness;
                EXPECT_NEAR(alphaAt(straightLine(settings), 300, 100), density / 100.0, 0.01)
                    << size / 10 << " px, Sharpness " << sharpness << ", Density " << density;
            }
        }
    }
}

TEST(StampDensity, EveryEdgeReachesItToo) {
    for (int edge = 0; edge < kEdgePresets; ++edge) {
        BrushSettings settings = stamped(400, 60);
        settings.sharpness = 0;
        settings.edge = edge;
        EXPECT_NEAR(alphaAt(straightLine(settings), 300, 100), 0.6, 0.01) << edge;
    }
}

TEST(StampDensity, ASingleClickIsMuchLighterThanALine) {
    for (const int density : {50, 100}) {
        BrushSettings settings = stamped(200, density);
        settings.sharpness = 50;
        EXPECT_LT(alphaAt(click(settings), 100, 100), alphaAt(straightLine(settings), 300, 100) * 0.7) << density;
    }
}

TEST(StampDensity, AFullLineIsFullInSixteenBits) {
    BrushSettings settings = stamped(200, 100);
    settings.sharpness = 100;
    EXPECT_EQ(straightLine(settings).pixel(300, 100)[3], kChannelOne);
}

TEST(StampDensity, StampsOverlappingInOneStrokeBuildUp) {
    BrushSettings settings = stamped(200, 40);
    settings.sharpness = 100;
    TiledImage image(QSize(400, 200));
    RebuiltStroke stroke;
    stroke.begin(&image, Qt::black, settings, pen(20.0, 100.5, 1.0));
    for (double x = 27.0; x <= 300.0; x += 7.0)
        stroke.add(pen(x, 100.5, 1.0));
    for (double x = 293.0; x >= 100.0; x -= 7.0)
        stroke.add(pen(x, 100.5, 1.0));
    stroke.end();
    EXPECT_GT(alphaAt(image, 200, 100), 0.6) << "going back over a 40 % line builds it up";
}

// As the end closes after a lift, its stamps only narrow, so its point fades instead of piling up into a bright nub.
TEST(StampEnds, TheClosingEndNeverGetsDenserTowardItsPoint) {
    BrushSettings settings = defaultSettings(ToolType::Brush);
    settings.size = 470;
    settings.minSize = 100;
    settings.pressureDensity = true;
    Document doc(QSize(700, 200), Qt::white);
    ASSERT_TRUE(doc.addLayer());
    StrokeController stroke(&doc);
    InputSample sample = pen(50.0, 100.5, 0.3);
    ASSERT_TRUE(stroke.begin(sample, Qt::black, settings, 11));
    for (int i = 1; i <= 60; ++i) {
        sample.pos = QPointF(50.0 + i * 9.0, 100.5);
        sample.pressure = i > 56 ? 0.75 * (60 - i) / 4.0 + 0.05 : 0.75;  // a quick lift
        sample.timestampMs = static_cast<std::uint64_t>(i) * 7;
        stroke.add(sample);
    }
    stroke.finish();
    const TiledImage& layer = doc.currentLayer()->pixels;
    int point = 600;
    while (point > 0 && alphaAt(layer, point, 100) < 0.01)
        --point;
    double nearest = 0.0;
    for (int x = point - 10; x <= point; ++x)
        nearest = std::max(nearest, alphaAt(layer, x, 100));
    EXPECT_LE(nearest, alphaAt(layer, point - 25, 100) + 0.005) << "the last 10 px before the point, at " << point;
}

// Erasing, Invert for Transparency turns a blot map over about its top and bottom: a map whose rows are greys 0 and 128,
// 16 px wide, turned so is the map with its rows swapped, as it stands; turned about black every part of it would be lighter than 128.
// With a blot map the Marker's four soft Shapes each take the blot through their own window, from the 1st's widest to firmer ones, so
// they no longer paint one Shape, as the reference's don't: its soft edge is 138 / 78 / 61 / 57 px wide on the 1st to 4th.
TEST(BlotMaps, TheMarkersSoftShapesEachHaveTheirOwnWindow) {
    using Window = StampForm::BlotWindow;
    constexpr int kSoftShapes = 4;
    float widest = 0.0f;
    for (int edge = 0; edge < kSoftShapes; ++edge) {
        const float span = StampForm::blotWindowTop(edge, Window::MarkerSoft) - StampForm::blotWindowFoot(edge, Window::MarkerSoft);
        EXPECT_GT(span, 0.0f) << "Shape " << edge + 1;
        for (int other = 0; other < edge; ++other)
            EXPECT_NE(span, StampForm::blotWindowTop(other, Window::MarkerSoft) - StampForm::blotWindowFoot(other, Window::MarkerSoft))
                << "Shapes " << other + 1 << " and " << edge + 1;
        widest = std::max(widest, span);
    }
    EXPECT_EQ(widest, StampForm::blotWindowTop(0, Window::MarkerSoft) - StampForm::blotWindowFoot(0, Window::MarkerSoft))
        << "the 1st Shape's soft edge is the widest";
}

TEST(BlotMaps, ErasingTurnsAMapOverAboutItsTopAndBottom) {
    QImage map(16, 2, QImage::Format_Grayscale8);
    QImage swapped(16, 2, QImage::Format_Grayscale8);
    for (int x = 0; x < 16; ++x) {
        map.setPixel(x, 0, qRgb(0, 0, 0));
        map.setPixel(x, 1, qRgb(128, 128, 128));
        swapped.setPixel(x, 0, qRgb(128, 128, 128));
        swapped.setPixel(x, 1, qRgb(0, 0, 0));
    }
    const StampForm turned(map, 1.0, 1.0, true, true, true, false, false, true);
    const StampForm plain(swapped, 1.0, 1.0, false, true, true);
    for (int y = 0; y < 2; ++y)
        for (const float distance : {0.0f, 5.0f, 10.0f})
            EXPECT_FLOAT_EQ(turned.blotShape(distance, 10.0f, 3, y, kEdgePresets - 1),
                            plain.blotShape(distance, 10.0f, 3, y, kEdgePresets - 1))
                << y << ", " << distance;
}

namespace {

// A blot map of random greys, white, black and the greys next to them among them, so the picture eats nothing, all and nearly either.
QImage randomBlotMap(int width, int height, std::mt19937& random) {
    constexpr std::array<int, 6> kEnds{0, 1, 2, 253, 254, 255};
    QImage map(width, height, QImage::Format_Grayscale8);
    std::uniform_int_distribution<int> grey(0, 255);
    std::uniform_int_distribution<std::size_t> end(0, kEnds.size() - 1);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            const int level = grey(random) < 128 ? grey(random) : kEnds[end(random)];
            map.setPixel(x, y, qRgb(level, level, level));
        }
    return map;
}

// The largest squared distance, among floats from 0 to `farthest`, at which `holds` is still true, for a `holds` true near the
// centre and false from some distance on (blotShape only falls with distance): found among the floats' bit patterns, which for
// positive floats are in the same order as their values.
float lastWhere(float farthest, const std::function<bool(float)>& holds) {
    std::uint32_t inside = 0, outside = std::bit_cast<std::uint32_t>(farthest);
    if (!holds(0.0f) || holds(farthest))
        return holds(farthest) ? farthest : -1.0f;
    while (outside - inside > 1) {
        const std::uint32_t middle = inside + (outside - inside) / 2;
        (holds(std::bit_cast<float>(middle)) ? inside : outside) = middle;
    }
    return std::bit_cast<float>(inside);
}

}

// A stamp that blotSureAt settles, as laying nothing or as whole, has exactly that mark from blotShape: for random maps, Strengths,
// radii, pixels and distances, and above all at the squared distances within a few hundred floats either side of where blotShape
// leaves 0 and reaches 1, and of where the sure test's own lines lie, every window on every Shape.
TEST(BlotMaps, AStampSettledAsSureHasExactlyTheMarkBlotShapeGives) {
    constexpr int kTrials = 400;
    constexpr int kFloatsEachSide = 300;  // squared distances tried either side of each line, a float apart
    constexpr int kRandomDistances = 64;
    constexpr float kPastTheCone = 1.2f;  // the farthest distance tried, in cone reaches
    using Window = StampForm::BlotWindow;
    std::mt19937 random(20261209);
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    std::uniform_int_distribution<int> place(-40000, 40000);
    long settledNothing = 0, settledWhole = 0, wrong = 0;
    std::string firstWrong;
    for (int trial = 0; trial < kTrials; ++trial) {
        const QImage map = randomBlotMap(3 + trial % 29, 2 + trial % 17, random);
        const double strength = trial % 5 == 0 ? 1.0 : trial % 5 == 1 ? 0.0 : unit(random);
        const bool groundEmpty = trial % 2 == 0;
        const StampForm form(map, 1.0 + 3.0 * unit(random), strength, false, true, trial % 3 == 0, false, false, false, false, groundEmpty);
        const float radius = std::exp(std::log(0.3f) + unit(random) * (std::log(2000.0f) - std::log(0.3f)));
        const int x = place(random), y = place(random);
        for (const Window window : {Window::Stamp, Window::Mixing, Window::BrushFifth, Window::MarkerSoft})
            for (int edge = 0; edge < kEdgePresets; ++edge) {
                StampForm::BlotSure sure;
                form.blotSureAt(x, y, edge, window, sure);
                const float coneReach = StampForm::blotConeReach(radius);
                const auto shapeAt = [&](float squared) { return form.blotShape(std::sqrt(squared), radius, x, y, edge, window); };
                const auto check = [&](float squared) {
                    if (!(squared >= 0.0f))
                        return;
                    const StampForm::BlotSettled settled = sure.settle(squared, coneReach);
                    const float shape = shapeAt(squared);
                    const bool ok = settled == StampForm::BlotSettled::Unsure ||
                                    (settled == StampForm::BlotSettled::Nothing ? shape == 0.0f : shape == 1.0f);
                    settledNothing += settled == StampForm::BlotSettled::Nothing;
                    settledWhole += settled == StampForm::BlotSettled::Whole;
                    if (!ok && wrong++ == 0)
                        firstWrong = "trial " + std::to_string(trial) + " edge " + std::to_string(edge) + " window " +
                                     std::to_string(int(window)) + " radius " + std::to_string(radius) + " distance² " +
                                     std::to_string(squared) + " shape " + std::to_string(shape);
                };
                const float farthest = (coneReach * kPastTheCone) * (coneReach * kPastTheCone);
                for (int k = 0; k < kRandomDistances; ++k)
                    check(unit(random) * farthest);
                const float nothingLine = coneReach * sure.nothingFrom, wholeLine = coneReach * sure.wholeTo;
                for (const float line : {lastWhere(farthest, [&](float squared) { return shapeAt(squared) > 0.0f; }),
                                         lastWhere(farthest, [&](float squared) { return shapeAt(squared) == 1.0f; }),
                                         nothingLine * nothingLine, wholeLine * wholeLine}) {
                    if (line < 0.0f)
                        continue;
                    float below = line, above = line;
                    for (int k = 0; k < kFloatsEachSide; ++k) {
                        check(below = std::nextafter(below, 0.0f));
                        check(above = std::nextafter(above, farthest));
                    }
                    check(line);
                }
            }
    }
    EXPECT_EQ(wrong, 0) << firstWrong;
    EXPECT_GT(settledNothing, 0);
    EXPECT_GT(settledWhole, 0);
}

// blotSureRow gives each pixel of a row the bits blotSureAt gives it: for random maps, as narrow as a pixel so the row wraps at every
// step, plain, inverted and turned for erasing, softened and not, with and without an empty ground; rows starting anywhere, left of 0
// too; every window on every Shape.
TEST(BlotMaps, ARowsSureNumbersAreEachPixelsOwn) {
    constexpr int kTrials = 300;
    constexpr int kLongestRow = 40;  // pixels
    using Window = StampForm::BlotWindow;
    std::mt19937 random(8);
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    std::uniform_int_distribution<int> place(-40000, 40000), length(1, kLongestRow);
    long wrong = 0, compared = 0;
    for (int trial = 0; trial < kTrials; ++trial) {
        const QImage map = randomBlotMap(1 + trial % 23, 1 + trial % 13, random);
        const bool invert = trial % 3 != 0, turned = trial % 3 == 2;
        const StampForm form(map, 0.5 + 3.0 * unit(random), trial % 4 == 0 ? 1.0 : unit(random), invert, true, trial % 5 == 0, false, false,
                             turned, false, trial % 2 == 0);
        const int x = place(random), y = place(random), count = length(random);
        std::vector<float> eaten(count), nothingFrom(count), wholeTo(count);
        for (const Window window : {Window::Stamp, Window::Mixing, Window::BrushFifth, Window::MarkerSoft})
            for (int edge = 0; edge < kEdgePresets; ++edge) {
                form.blotSureRow(x, y, count, edge, window, eaten.data(), nothingFrom.data(), wholeTo.data());
                for (int i = 0; i < count; ++i) {
                    StampForm::BlotSure own;
                    form.blotSureAt(x + i, y, edge, window, own);
                    wrong += std::bit_cast<std::uint32_t>(own.eaten) != std::bit_cast<std::uint32_t>(eaten[i]) ||
                             std::bit_cast<std::uint32_t>(own.nothingFrom) != std::bit_cast<std::uint32_t>(nothingFrom[i]) ||
                             std::bit_cast<std::uint32_t>(own.wholeTo) != std::bit_cast<std::uint32_t>(wholeTo[i]);
                    ++compared;
                }
            }
    }
    EXPECT_EQ(wrong, 0) << "of " << compared;
}

// formedMark reads a blot map at floor(the stamp's centre + PixelFrame::dx(x)), which the Marker takes to be pixel x itself, so it can
// read the map once a pixel for all its stamps: so it is for centres all over the largest canvas and past it, its far corner too, and
// every pixel the largest stamp's cone reaches.
TEST(BlotMaps, AFormedMarksPixelIsThePixelAskedAbout) {
    constexpr int kCentres = 2000;
    constexpr double kLargestCanvas = kMaxCanvasSide;
    constexpr int kFarthestReach = 3100;  // px: the largest tip's cone, 4000 px across at 1.5 radii, and some
    constexpr int kEveryPixelWithin = 64;  // px from the centre: every pixel; past it every kPixelStep-th
    constexpr int kPixelStep = 7;
    std::mt19937 random(9);
    std::uniform_real_distribution<double> where(-kFarthestReach, kLargestCanvas + kFarthestReach);
    long wrong = 0;
    for (int n = 0; n < kCentres; ++n) {
        const double far = std::nextafter(kLargestCanvas, 0.0);
        const QPointF centre = n == 0   ? QPointF(far, far)
                               : n == 1 ? QPointF(kLargestCanvas - 0.5, 0.25)
                                        : QPointF(where(random), where(random));
        const PixelFrame frame(centre);
        const int middleX = static_cast<int>(std::floor(centre.x())), middleY = static_cast<int>(std::floor(centre.y()));
        for (int k = -kFarthestReach; k <= kFarthestReach; k += (std::abs(k) < kEveryPixelWithin ? 1 : kPixelStep)) {
            wrong += static_cast<int>(std::floor(centre.x() + frame.dx(middleX + k))) != middleX + k;
            wrong += static_cast<int>(std::floor(centre.y() + frame.dy(middleY + k))) != middleY + k;
        }
    }
    EXPECT_EQ(wrong, 0);
}

// A paper turned for erasing: its top is the lowest of the lightest greys of its columns taken 8 apart, so one such set held at
// 160 tops the paper at 160 (rows held low don't); its bottom is its darkest grey when its width is a whole number of 8, else black.
TEST(PaperGrain, ErasingTurnsAPaperAboutItsTopAndBottom) {
    QImage capped(16, 16, QImage::Format_Grayscale8);
    for (int y = 0; y < 16; ++y)
        for (int x = 0; x < 16; ++x) {
            const int grey = x % 8 == 3 ? 160 : 60 + 12 * y;  // a floor of 60, light rows, every 8th column from 3 held at 160
            capped.setPixel(x, y, qRgb(grey, grey, grey));
        }
    const TurnedRange range = turnedRangeOf(capped);
    EXPECT_FLOAT_EQ(range.top, 160.0f / 255.0f);
    EXPECT_FLOAT_EQ(range.bottom, 60.0f / 255.0f);
    EXPECT_FLOAT_EQ(turnedRangeOf(capped.copy(0, 0, 15, 16)).bottom, 0.0f) << "15 px wide: the bottom is black";
    EXPECT_FLOAT_EQ(range.turned(100.0f / 255.0f), 180.0f / 255.0f) << "160 - 100 + 2 x 60";
    EXPECT_FLOAT_EQ(turnedRangeOf(capped.copy(0, 0, 15, 16)).turned(200.0f / 255.0f), 0.0f) << "above its top with no bottom, nothing";
}

namespace {

// Hairs as runs from a last place to a place, scattered over a square `spread` px from a stamp's centre, each run up to `run` px
// long; half of them still (a hair landing), so there are dots and runs.
std::vector<Stamp::HairDot> randomHairs(std::size_t count, float spread, float run, std::uint32_t seed) {
    std::mt19937 random(seed);
    std::uniform_real_distribution<float> place(-spread, spread), step(-run, run);
    std::vector<Stamp::HairDot> hairs(count);
    for (std::size_t i = 0; i < count; ++i) {
        Stamp::HairDot& hair = hairs[i];
        hair.dx = place(random);
        hair.dy = place(random);
        hair.fromX = i % 2 ? hair.dx : hair.dx + step(random);
        hair.fromY = i % 2 ? hair.dy : hair.dy + step(random);
    }
    return hairs;
}

Stamp bristleStamp(std::vector<Stamp::HairDot> hairs, float hairRadius) {
    Stamp stamp;
    stamp.hairs = std::make_shared<const std::vector<Stamp::HairDot>>(std::move(hairs));
    stamp.hairRadius = hairRadius;
    return stamp;
}

// The places worth testing a hair at: on each side of its box, just inside and just outside it, and at its middle.
std::vector<QPointF> placesAround(const Stamp::HairDot& hair, float hairRadius) {
    const float edge = hairRadius + 0.5f;  // as hairCoverage's
    const std::array<float, 2> xs = {std::min(hair.dx, hair.fromX) - edge, std::max(hair.dx, hair.fromX) + edge};
    const std::array<float, 2> ys = {std::min(hair.dy, hair.fromY) - edge, std::max(hair.dy, hair.fromY) + edge};
    std::vector<QPointF> places = {{(hair.dx + hair.fromX) / 2.0f, (hair.dy + hair.fromY) / 2.0f}, {hair.dx, hair.dy}};
    for (const float x : xs)
        for (const float y : ys)
            for (const float towards : {-1e9f, 1e9f})
                places.emplace_back(std::nextafter(x, towards), std::nextafter(y, towards));
    for (const float x : xs)
        places.emplace_back(x, hair.dy);
    for (const float y : ys)
        places.emplace_back(hair.dx, y);
    return places;
}

std::uint32_t bitsOf(float value) {
    return std::bit_cast<std::uint32_t>(value);
}

// hairCoverage as it was before the hair cells, every hair tested: what both of its ways must give.
float everyHairsCoverage(const Stamp& stamp, float dx, float dy) {
    const float edge = stamp.hairRadius + 0.5f;
    float most = 0.0f;
    for (const Stamp::HairDot& dot : *stamp.hairs) {
        if (most >= 1.0f || dx < std::min(dot.dx, dot.fromX) - edge || dx > std::max(dot.dx, dot.fromX) + edge ||
            dy < std::min(dot.dy, dot.fromY) - edge || dy > std::max(dot.dy, dot.fromY) + edge)
            continue;
        const float runX = dot.dx - dot.fromX, runY = dot.dy - dot.fromY, runSquared = runX * runX + runY * runY;
        const float t = runSquared > 0.0f ? std::clamp(((dx - dot.fromX) * runX + (dy - dot.fromY) * runY) / runSquared, 0.0f, 1.0f) : 0.0f;
        const float x = dx - (dot.fromX + runX * t), y = dy - (dot.fromY + runY * t);
        const float squared = x * x + y * y;
        if (squared < edge * edge)
            most = std::max(most, std::clamp(edge - std::sqrt(squared), 0.0f, 1.0f));
    }
    return most;
}

// Both ways of hairCoverage, with and without the stamp's cells, give the same float as every hair tested, at each place.
void expectTheSameCoverage(const Stamp& plain, const Stamp& indexed, const std::vector<QPointF>& places, int& covered) {
    for (const QPointF& place : places) {
        const auto x = static_cast<float>(place.x()), y = static_cast<float>(place.y());
        const float expected = everyHairsCoverage(plain, x, y);
        ASSERT_EQ(bitsOf(hairCoverage(indexed, x, y)), bitsOf(expected)) << "with cells, at " << x << ", " << y;
        ASSERT_EQ(bitsOf(hairCoverage(plain, x, y)), bitsOf(expected)) << "without, at " << x << ", " << y;
        covered += expected > 0.0f ? 1 : 0;
    }
}

}

// The hair cells only leave out hairs whose box test would fail: every place gives the same float as testing every hair.
TEST(HairCells, CoverTheSameAsTestingEveryHairToTheBit) {
    std::mt19937 random(7);
    for (const float hairRadius : {0.02f, 0.3f, 1.0f, 3.5f, 12.0f, 40.0f}) {
        for (const std::size_t count : {std::size_t(1), std::size_t(5), std::size_t(70), std::size_t(600)}) {
            for (const float run : {0.0f, 2.0f, 30.0f}) {
                const Stamp plain = bristleStamp(randomHairs(count, 90.0f, run, static_cast<std::uint32_t>(random())), hairRadius);
                Stamp indexed = plain;
                indexed.hairCells = hairCellsOf(*plain.hairs, hairRadius);
                ASSERT_TRUE(indexed.hairCells);
                std::vector<QPointF> places;
                for (const Stamp::HairDot& hair : *plain.hairs)
                    for (const QPointF& place : placesAround(hair, hairRadius))
                        places.push_back(place);
                // The cells' own edges and either side of them, across the grid's middle; then anywhere, and past the grid.
                const Stamp::HairCells& cells = *indexed.hairCells;
                const float middleX = (cells.fromX + cells.toX) / 2.0f, middleY = (cells.fromY + cells.toY) / 2.0f;
                for (const float towards : {-1e9f, 0.0f, 1e9f}) {
                    for (int column = 0; column <= cells.columns; ++column) {
                        const float x = cells.fromX + static_cast<float>(column) / cells.cellsPerPx;
                        places.emplace_back(towards == 0.0f ? x : std::nextafter(x, towards), middleY);
                    }
                    for (int row = 0; row <= cells.rows; ++row) {
                        const float y = cells.fromY + static_cast<float>(row) / cells.cellsPerPx;
                        places.emplace_back(middleX, towards == 0.0f ? y : std::nextafter(y, towards));
                    }
                }
                std::uniform_real_distribution<float> anywhere(-200.0f, 200.0f);
                for (int i = 0; i < 2000; ++i)
                    places.emplace_back(anywhere(random), anywhere(random));
                SCOPED_TRACE(testing::Message() << "radius " << hairRadius << ", " << count << " hairs, runs up to " << run);
                int covered = 0;
                expectTheSameCoverage(plain, indexed, places, covered);
                EXPECT_GT(covered, 0);
            }
        }
    }
}

// A bristle map makes a hair of every dark pixel, with no cap: an imported map past 16 bits of hairs is filed whole.
TEST(HairCells, FileMoreHairsThanSixteenBitsHold) {
    constexpr std::size_t kHairs = 70000;  // past 65,535
    const Stamp plain = bristleStamp(randomHairs(kHairs, 300.0f, 1.5f, 11), 0.4f);
    Stamp indexed = plain;
    indexed.hairCells = hairCellsOf(*plain.hairs, plain.hairRadius);
    ASSERT_TRUE(indexed.hairCells);
    std::vector<QPointF> places;  // where the last hairs, numbered past 16 bits, lie
    for (std::size_t i = kHairs - 500; i < kHairs; ++i)
        places.emplace_back((*plain.hairs)[i].dx, (*plain.hairs)[i].dy);
    int covered = 0;
    expectTheSameCoverage(plain, indexed, places, covered);
    EXPECT_EQ(covered, static_cast<int>(places.size()));
}

// The cells keep each hair once as hairCoverage tests it, the box and run worked out from the hair by today's very expressions, so the
// same bits; and each cell holds its hairs' places in the hairs' own order.
TEST(HairCells, KeepEachHairsOwnNumbersInTheHairsOrder) {
    for (const float hairRadius : {0.02f, 1.0f, 12.0f}) {
        const Stamp stamp = bristleStamp(randomHairs(600, 90.0f, 30.0f, 5), hairRadius);
        const std::shared_ptr<const Stamp::HairCells> cells = hairCellsOf(*stamp.hairs, hairRadius);
        ASSERT_TRUE(cells);
        ASSERT_EQ(cells->hairs.size(), stamp.hairs->size());
        const float edge = hairRadius + 0.5f;  // as hairCoverage's
        for (std::size_t i = 0; i < stamp.hairs->size(); ++i) {
            const Stamp::HairDot& dot = (*stamp.hairs)[i];
            const Stamp::HairCells::Hair& kept = cells->hairs[i];
            const float runX = dot.dx - dot.fromX, runY = dot.dy - dot.fromY;
            const std::array<float, 9> expected = {std::min(dot.dx, dot.fromX) - edge,
                                                   std::max(dot.dx, dot.fromX) + edge,
                                                   std::min(dot.dy, dot.fromY) - edge,
                                                   std::max(dot.dy, dot.fromY) + edge,
                                                   dot.fromX,
                                                   dot.fromY,
                                                   runX,
                                                   runY,
                                                   runX * runX + runY * runY};
            const std::array<float, 9> got = {kept.left,  kept.right, kept.top,  kept.bottom,    kept.fromX,
                                              kept.fromY, kept.runX,  kept.runY, kept.runSquared};
            ASSERT_TRUE(std::ranges::equal(expected, got, [](float a, float b) { return bitsOf(a) == bitsOf(b); })) << "hair " << i;
        }
        ASSERT_EQ(cells->starts.back(), cells->filed.size());
        for (std::size_t cell = 0; cell + 1 < cells->starts.size(); ++cell)
            for (std::uint32_t n = cells->starts[cell]; n < cells->starts[cell + 1]; ++n) {
                ASSERT_LT(cells->filed[n], cells->hairs.size());
                if (n > cells->starts[cell])
                    ASSERT_LT(cells->filed[n - 1], cells->filed[n]) << "cell " << cell;
            }
    }
}

TEST(HairCells, NoHairsNoCells) {
    EXPECT_FALSE(hairCellsOf({}, 1.0f));
}

// A row's coverage worked out a hair at a time gives hairCoverage's bits at every pixel, wherever on a large canvas the stamp's centre
// falls (its place from a pixel rounded to a float there), for thin and thick hairs, few and many, still and running, over the whole
// reach and over a part that starts and ends inside it; rows past every hair are 0 throughout.
TEST(HairCells, ARowsCoverageIsHairCoveragesToTheBit) {
    constexpr int kSpare = 3;  // px: rows and pixels looked at past the hairs' reach, where nothing may be covered
    std::mt19937 random(13);
    std::uniform_real_distribution<double> onCanvas(0.0, 15000.0);
    for (const float hairRadius : {0.02f, 0.3f, 3.5f, 40.0f})
        for (const std::size_t count : {std::size_t(1), std::size_t(70), std::size_t(600)})
            for (const float run : {0.0f, 30.0f}) {
                Stamp stamp = bristleStamp(randomHairs(count, 90.0f, run, static_cast<std::uint32_t>(random())), hairRadius);
                stamp.hairCells = hairCellsOf(*stamp.hairs, hairRadius);
                const QPointF centre(onCanvas(random), onCanvas(random));
                const PixelFrame frame(centre);
                const Stamp::HairCells& cells = *stamp.hairCells;
                const int top = static_cast<int>(std::floor(centre.y() + cells.fromY)) - kSpare,
                          bottom = static_cast<int>(std::ceil(centre.y() + cells.toY)) + kSpare;
                const int left = static_cast<int>(std::floor(centre.x() + cells.fromX)) - kSpare,
                          right = static_cast<int>(std::ceil(centre.x() + cells.toX)) + kSpare;
                const int middle = (left + right) / 2;
                SCOPED_TRACE(testing::Message() << "radius " << hairRadius << ", " << count << " hairs, runs up to " << run << ", at "
                                                << centre.x() << ", " << centre.y());
                int covered = 0, emptyRows = 0;
                std::vector<float> row;
                for (int y = top; y <= bottom; ++y) {
                    // The whole reach, then a part from a third of the way in to past the middle.
                    for (const auto& [from, to] : {std::pair{left, right}, std::pair{left + (right - left) / 3, middle + 1}}) {
                        row.assign(static_cast<std::size_t>(to - from + 1), -1.0f);
                        hairCoverageOnRow(stamp, frame, y, from, to, row.data());
                        for (int x = from; x <= to; ++x)
                            ASSERT_EQ(bitsOf(row[static_cast<std::size_t>(x - from)]),
                                      bitsOf(hairCoverage(stamp, frame.dx(x), frame.dy(y))))
                                << "pixel " << x << ", " << y << " of " << from << " to " << to;
                    }
                    covered += static_cast<int>(std::ranges::count_if(row, [](float v) { return v > 0.0f; }));
                    row.assign(static_cast<std::size_t>(right - left + 1), -1.0f);
                    hairCoverageOnRow(stamp, frame, y, left, right, row.data());
                    emptyRows += std::ranges::all_of(row, [](float v) { return v == 0.0f; }) ? 1 : 0;
                }
                EXPECT_GT(covered, 0);
                EXPECT_GE(emptyRows, 2 * kSpare) << "the rows past the hairs";
            }
}

// A stamp with no hairs covers nothing on any row.
TEST(HairCells, NoHairsNoRowCoverage) {
    Stamp stamp = bristleStamp({}, 1.0f);
    std::array<float, 5> row;
    row.fill(-1.0f);
    hairCoverageOnRow(stamp, PixelFrame(QPointF(10.0, 10.0)), 10, 8, 12, row.data());
    EXPECT_TRUE(std::ranges::all_of(row, [](float v) { return v == 0.0f; }));
}

namespace {

// Outlines as the formed tools' stamps have them (the Brush, Water Color and Marker with a bristle map: no blur, no profile, a ramp
// 1 to 1.6 px wide, a paint ramp of up to a twentieth of the size) and ones they don't, so every test stampMarkWhole makes is crossed.
std::vector<Stamp> outlinesToTest() {
    std::vector<Stamp> stamps;
    // A float under half a pixel: its outer end can round to a whole pixel from its centre, where rampAt still caps it below 1.
    for (const float radius : {0.3f, std::nextafter(0.5f, 0.0f), 0.5f, 0.66f, 3.0f, 75.0f})
        for (const float rampWidth : {0.5f, 1.0f, 1.6f, 4.0f})
            for (const float band : {1.0f, 6.0f})
                for (const float paintRamp : {0.0f, 2.3f, 7.5f})
                    for (const bool eased : {false, true}) {
                        Stamp stamp;
                        stamp.radius = radius;
                        stamp.rampWidth = rampWidth;
                        stamp.band = band;
                        stamp.paintRamp = paintRamp;
                        stamp.easedRamp = eased;
                        stamp.headingX = 0.6f;
                        stamp.headingY = -0.8f;
                        stamps.push_back(stamp);
                    }
    Stamp blurred = stamps.back();
    blurred.edgeBlur = 0.45f;  // the Pencil's
    stamps.push_back(blurred);
    Stamp profiled = stamps.back();
    profiled.edgeBlur = 0.0f;
    profiled.profile = 2;
    stamps.push_back(profiled);
    return stamps;
}

// Where stampMarkWhole says a stamp's mark is whole, stampMark gives exactly paint 1, shape 1 and no passes, and the density of paint
// 1 that dabMark keeps for it is what densityOf gives that paint.
void expectWholeWhereItSays(const Stamp& stamp, int edge, float distance, float cosine, int& whole) {
    const float outer = outerOf(stamp);
    if (!(distance < outer) || !stampMarkWhole(stamp, outer - distance, cosine))
        return;
    ++whole;
    const StampMark mark = stampMark(stamp, edge, distance, cosine);
    ASSERT_EQ(bitsOf(mark.paint), bitsOf(1.0f)) << "radius " << stamp.radius << " at " << distance << ", cosine " << cosine;
    ASSERT_EQ(bitsOf(mark.shape), bitsOf(1.0f)) << "radius " << stamp.radius << " at " << distance << ", cosine " << cosine;
    ASSERT_EQ(bitsOf(mark.passed), bitsOf(0.0f));
    ASSERT_EQ(bitsOf(densityOf(stamp.opacity, mark.paint) * mark.shape), bitsOf(densityOf(stamp.opacity, 1.0f) * 1.0f));
}

}

// At every pixel of each stamp, as formedMark asks: the distance and heading's cosine worked out from the pixel's place.
TEST(StampMarkWhole, IsWholeOnlyWhereStampMarkIsAtEveryPixel) {
    int whole = 0;
    for (const Stamp& stamp : outlinesToTest()) {
        const int reach = static_cast<int>(std::ceil(outerOf(stamp))) + 1;
        for (const float offset : {0.5f, 0.17f}) {  // pixel centres from a centre on a pixel's corner, and off it
            for (int y = -reach; y <= reach; ++y)
                for (int x = -reach; x <= reach; ++x) {
                    const float dx = static_cast<float>(x) + offset, dy = static_cast<float>(y) + offset;
                    const float distance = std::sqrt(dx * dx + dy * dy);
                    for (int edge = 0; edge <= 4; ++edge)
                        expectWholeWhereItSays(stamp, edge, distance, headingCosine(stamp, dx, dy, distance), whole);
                }
        }
    }
    EXPECT_GT(whole, 0);
}

// A float either side of each place stampMark's own tests turn: the ramp's width, the band and the paint ramp in from the outer end,
// at cosines from 0 to a float past 1, which headingCosine's rounding can give.
TEST(StampMarkWhole, IsWholeOnlyWhereStampMarkIsAtItsTurningPlaces) {
    int whole = 0;
    for (const Stamp& stamp : outlinesToTest()) {
        const float outer = outerOf(stamp);
        for (const float cosine : {0.0f, 1e-6f, 0.3f, 0.999f, 1.0f, std::nextafter(1.0f, 2.0f), 1.0f + 4e-7f}) {
            std::vector<float> ins = {std::max(stamp.rampWidth, 1.0f), stamp.band, stamp.paintRamp * cosine, stamp.paintRamp};
            std::vector<float> distances = {0.0f, outer / 2.0f};
            for (const float in : ins) {
                float distance = outer - in;
                for (int step = 0; step < 4; ++step)
                    distance = std::nextafter(distance, -1.0f);
                for (int step = 0; step < 9; ++step, distance = std::nextafter(distance, outer))
                    distances.push_back(distance);
            }
            for (const float distance : distances)
                for (int edge = 0; edge <= 4; ++edge)
                    if (distance >= 0.0f)
                        expectWholeWhereItSays(stamp, edge, distance, cosine, whole);
        }
    }
    EXPECT_GT(whole, 0);
}

// The formed tools' stamps keep most of their pixels whole: what the shortcut is for.
TEST(StampMarkWhole, FindsTheWholePartOfABrushStamp) {
    Stamp stamp;
    stamp.radius = 75.0f;
    stamp.rampWidth = 1.6f;
    stamp.paintRamp = 7.5f;
    stamp.headingX = 1.0f;
    EXPECT_TRUE(stampMarkWhole(stamp, outerOf(stamp), 1.0f));  // its centre
    EXPECT_TRUE(stampMarkWhole(stamp, 7.5f, 1.0f));  // the paint ramp's inner end, along the heading
    EXPECT_FALSE(stampMarkWhole(stamp, 7.4f, 1.0f));
    EXPECT_TRUE(stampMarkWhole(stamp, 1.6f, 0.0f));  // the ramp's inner end, across the heading
    EXPECT_FALSE(stampMarkWhole(stamp, 1.5f, 0.0f));
}

// Every float log1pEight takes, -0 and +0 among them: each must come out as maths::log1p's own float, bit for bit. About 1.07 billion,
// on every core.
TEST(Log1pEight, GivesMathsLog1psFloatForEveryFloatFromMinusOneToZero) {
    // -0 up to the largest negative float above -1, by their bits; +0 asked with them
    constexpr std::uint32_t first = 0x80000000u, end = 0xbf800000u;
    constexpr int kJobs = 1024;  // pieces handed to the cores, small enough to balance
    constexpr std::uint32_t perJob = (end - first) / kJobs;  // the span divides by kJobs
    static_assert(perJob * kJobs == end - first && perJob % 8 == 0);
    std::atomic<std::uint64_t> wrong{0};
    std::atomic<std::uint32_t> firstWrong{0};
    parallelFor(kJobs, [&](int job) {
        alignas(32) float x[8], out[8];
        std::uint64_t mine = 0;
        for (std::uint32_t bits = first + perJob * static_cast<std::uint32_t>(job), stop = bits + perJob; bits != stop; bits += 8) {
            for (std::uint32_t k = 0; k < 8; ++k)
                x[k] = std::bit_cast<float>(bits + k);
            log1pEight(x, out);
            for (int k = 0; k < 8; ++k)
                if (bitsOf(out[k]) != bitsOf(maths::log1p(x[k]))) {
                    ++mine;
                    firstWrong = bitsOf(x[k]);
                }
        }
        wrong += mine;
    });
    alignas(32) float x[8] = {0.0f, -0.0f, -0.5f, -0.25f, -1e-30f, -1.0f + 6e-8f, -0.75f, std::numeric_limits<float>::denorm_min()};
    alignas(32) float out[8];
    x[7] = -x[7];
    log1pEight(x, out);
    for (int k = 0; k < 8; ++k)
        EXPECT_EQ(bitsOf(out[k]), bitsOf(maths::log1p(x[k]))) << x[k];
    EXPECT_EQ(wrong.load(), 0u) << "one is at the float of bits 0x" << std::hex << firstWrong.load();
}

// densityOf at opacity 1, as the Marker asks it, for every cover from 0 to 1 in steps of 2^-24 and past 1.
TEST(Log1pEight, DensityOfEightGivesDensityOfsFloats) {
    constexpr int kSteps = 1 << 24;  // a float's mantissa: every float from 0.5 to 1, and a sample below
    std::vector<float> laid;
    for (int i = 0; i <= kSteps; ++i)
        laid.push_back(static_cast<float>(i) / static_cast<float>(kSteps));
    for (const float past : {1.5f, 12.0f, std::numeric_limits<float>::infinity()})
        laid.push_back(past);
    laid.push_back(std::numeric_limits<float>::denorm_min());
    while (laid.size() % 8 != 0)
        laid.push_back(1.0f);
    std::vector<float> density(laid.size());
    for (std::size_t i = 0; i < laid.size(); i += 8)
        densityOfEight(laid.data() + i, density.data() + i);
    for (std::size_t i = 0; i < laid.size(); ++i)
        ASSERT_EQ(bitsOf(density[i]), bitsOf(densityOf(1.0f, laid[i]))) << "laid " << laid[i];
}
