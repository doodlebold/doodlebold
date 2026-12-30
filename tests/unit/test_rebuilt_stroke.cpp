#include "ThreadCheck.h"
#include "core/brush/BrushResources.h"
#include "core/document/Document.h"
#include "core/paint/StrokeController.h"
#include "core/paint/StrokeMemory.h"
#include "core/paint/StrokeSmoother.h"
#include "core/selection/SelectionOps.h"
#include "core/stroke/DabTip.h"
#include "core/stroke/RebuiltStroke.h"
#include "core/stroke/StampTip.h"
#include "core/stroke/StrokeMerge.h"
#include "core/stroke/StrokePainter.h"
#include "core/stroke/StrokeReplay.h"
#include "core/stroke/StrokeWorker.h"

#include "core/util/CpuCores.h"
#include "core/util/ThreadPriority.h"
#include "core/util/WorkerPool.h"

#include <gtest/gtest.h>

#include <QDir>
#include <QTemporaryDir>

#include <thread>

#ifdef __linux__
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#elif defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <numbers>
#include <random>
#include <tuple>
#include <unordered_set>
#include <utility>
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

// A line's middle with the Pencil's 5th Shape, its starting Shape: as many whole stamps as the line holds there, short of full by what
// a stamp leaves uncovered, as the reference's line's middle is 65487. What's left of what was under is the rest.
constexpr int kPencilLineMiddle = 65492;
constexpr int kPencilLineLeaves = kChannelOne - kPencilLineMiddle;

BrushSettings pencil(int size = 200) {
    BrushSettings settings = defaultSettings(ToolType::Pencil);
    settings.size = size;
    settings.sensitivitySize = 100;
    return settings;
}

// The neutral starting values on a tool that lays colour, with the plain form: the round tip with no tool's shaping or mixing.
BrushSettings plainTip() {
    BrushSettings settings = defaultSettings(ToolType::PixelArtPen);
    settings.tool = ToolType::Smudge;
    settings.form = RebuiltStroke::kPlainForm;
    return settings;
}

// Plain stamps without mixing: the round tip with no tool's shaping, since every tool now shapes or mixes its own.
BrushSettings plainStamps(int size) {
    BrushSettings settings = plainTip();
    settings.size = size;
    settings.pressureSize = true;
    return settings;
}

void drawLine(StrokeController& stroke, const BrushSettings& settings, double pressure = 1.0) {
    ASSERT_TRUE(stroke.begin(pen(20, 40.5, pressure), Qt::black, settings));
    for (int x = 30; x <= 180; x += 10)
        stroke.add(pen(x, 40.5, pressure));
}

int alphaAt(const Document& doc, int x, int y) {
    return doc.currentLayer()->pixels.pixel(x, y)[3];
}

int widthAt(const Document& doc, int x) {
    int width = 0;
    for (int y = 0; y < 80; ++y)
        width += alphaAt(doc, x, y) > kChannelOne / 2 ? 1 : 0;
    return width;
}

InputSample timed(double x, double pressure, std::uint64_t timeMs) {
    InputSample sample = pen(x, 40.5, pressure);
    sample.timestampMs = timeMs;
    return sample;
}

// A wide straight stroke of even width, at the given sharpness and density.
Document* paintedBand(Document& doc, int sharpness, int density) {
    BrushSettings settings = plainStamps(800);
    settings.pressureSize = false;
    settings.sharpness = sharpness;
    settings.density = density;
    StrokeController stroke(&doc);
    drawLine(stroke, settings);
    stroke.finish();
    return &doc;
}

double centreCoverage(int sharpness, int density) {
    Document doc(QSize(200, 80), Qt::white);
    paintedBand(doc, sharpness, density);
    return alphaAt(doc, 100, 40) / static_cast<double>(kChannelOne);
}

// The coverage along a stroke's centre at an even pressure.
double pressedCoverage(double pressure, int density = 100, int sensitivity = 100, bool follows = true) {
    BrushSettings settings = pencil(800);
    settings.pressureSize = false;
    settings.pressureDensity = follows;
    settings.density = density;
    settings.sensitivityDensity = sensitivity;
    Document doc(QSize(200, 80), Qt::white);
    StrokeController stroke(&doc);
    drawLine(stroke, settings, pressure);
    stroke.finish();
    return alphaAt(doc, 100, 40) / static_cast<double>(kChannelOne);
}

// How many pixels the edge takes to fall from 90 % to 10 % of the centre.
int edgeRamp(int sharpness) {
    Document doc(QSize(200, 80), Qt::white);
    paintedBand(doc, sharpness, 100);
    int ramp = 0;
    for (int y = 40; y < 80; ++y) {
        const double coverage = alphaAt(doc, 100, y) / static_cast<double>(kChannelOne);
        ramp += coverage < 0.9 && coverage > 0.1 ? 1 : 0;
    }
    return ramp;
}

// The stroke's width at x, painted on a fresh layer and lifted.
int liftedWidth(const BrushSettings& settings, int x, double pressure = 0.8) {
    Document doc(QSize(200, 80), Qt::white);
    StrokeController stroke(&doc);
    drawLine(stroke, settings, pressure);
    stroke.finish();
    return widthAt(doc, x);
}

}

TEST(RebuiltStroke, PaintsPlainRoundTools) {
    EXPECT_TRUE(RebuiltStroke::canPaint(defaultSettings(ToolType::Pencil)));
    EXPECT_TRUE(RebuiltStroke::canPaint(defaultSettings(ToolType::Brush)));
    EXPECT_TRUE(RebuiltStroke::canPaint(defaultSettings(ToolType::Eraser)));
    EXPECT_TRUE(RebuiltStroke::canPaint(defaultSettings(ToolType::Clone))) << "with the Pencil's tip";
    EXPECT_TRUE(RebuiltStroke::canPaint(defaultSettings(ToolType::PixelArtPen))) << "a hard disc";
    EXPECT_TRUE(RebuiltStroke::canPaint(defaultSettings(ToolType::SelectionPen))) << "with the plain round tip";
    EXPECT_TRUE(RebuiltStroke::canPaint(defaultSettings(ToolType::SelectionEraser)));
    BrushSettings textured = defaultSettings(ToolType::Pencil);
    textured.texture = QStringLiteral("Paper");
    EXPECT_TRUE(RebuiltStroke::canPaint(textured)) << "the grain at the merge";
    textured.tool = ToolType::Brush;
    EXPECT_TRUE(RebuiltStroke::canPaint(textured)) << "the mixing tools' grain at the merge too";
    BrushSettings shaped = defaultSettings(ToolType::Pencil);
    shaped.form = QStringLiteral("Star");
    EXPECT_TRUE(RebuiltStroke::canPaint(shaped)) << "the stamp tools' outline";
    shaped.tool = ToolType::Brush;
    EXPECT_TRUE(RebuiltStroke::canPaint(shaped)) << "the mixing tools' dabs' outline";
}

TEST(RebuiltStroke, StaysInsideASelection) {
    Document doc(QSize(200, 80), Qt::white);
    ASSERT_TRUE(doc.setSelection(selection::rectangle(doc.size(), QRectF(50, 0, 60, 80), false)));
    StrokeController stroke(&doc);
    drawLine(stroke, pencil());
    stroke.finish();
    EXPECT_EQ(alphaAt(doc, 80, 40), kPencilLineMiddle);
    EXPECT_EQ(alphaAt(doc, 40, 40), 0);
    EXPECT_EQ(alphaAt(doc, 130, 40), 0);
}

TEST(RebuiltStroke, EraseLeavesNoEmptyTiles) {
    Document doc(QSize(200, 80), Qt::white);
    StrokeController stroke(&doc);
    drawLine(stroke, pencil(400));
    stroke.finish();
    BrushSettings eraser = defaultSettings(ToolType::Eraser);
    eraser.size = 800;
    eraser.pressureSize = false;
    // The 4th Shape, whose coverage clears to transparent; the 5th takes away the Pencil's deposits, as the reference's Eraser
    // does, and leaves a trace of a line's middle.
    constexpr int kClearingShape = kEdgePresets - 2;
    eraser.edge = kClearingShape;
    ASSERT_TRUE(stroke.begin(pen(-120, 40.5, 1.0), Qt::black, eraser));  // well past the paint: a stroke's ends are half as dense
    for (int x = -100; x <= 320; x += 20)
        stroke.add(pen(x, 40.5, 1.0));
    stroke.finish();
    EXPECT_EQ(alphaAt(doc, 100, 40), 0);
    EXPECT_EQ(doc.currentLayer()->pixels.pixel(100, 40)[0], 0);
    EXPECT_TRUE(doc.currentLayer()->pixels.contentBounds(true).isEmpty());
    Document clean(QSize(200, 80), Qt::white);
    StrokeController onEmpty(&clean);
    drawLine(onEmpty, eraser);
    onEmpty.finish();
    EXPECT_TRUE(clean.currentLayer()->pixels.isEmpty());
}

TEST(RebuiltStroke, PreserveOpacityRecolours) {
    TiledImage image(QSize(200, 80));
    image.fill(QRect(0, 0, 200, 40), QColor(255, 0, 0, 128));
    const int alphaBefore = image.pixel(100, 30)[3];
    BrushSettings settings = pencil(800);
    settings.pressureSize = false;
    RebuiltStroke stroke;
    stroke.begin(&image, Qt::blue, settings, pen(20, 40, 1.0), true);
    for (int x = 30; x <= 180; x += 10)
        stroke.add(pen(x, 40, 1.0));
    stroke.end();
    const auto pixel = image.pixel(100, 39);
    EXPECT_EQ(pixel[3], alphaBefore);
    EXPECT_LE(pixel[0], kPencilLineLeaves);
    EXPECT_NEAR(pixel[2], alphaBefore * static_cast<double>(kPencilLineMiddle) / kChannelOne, 2);  // recoloured as far as the line covers
    EXPECT_EQ(image.pixel(100, 50)[3], 0);
}

TEST(RebuiltStroke, PaintsOnALayerMask) {
    TiledImage mask(QSize(200, 80));
    mask.fill(Qt::white);
    RebuiltStroke stroke;
    stroke.begin(&mask, Qt::black, pencil(), pen(20, 40, 1.0));
    for (int x = 30; x <= 180; x += 10)
        stroke.add(pen(x, 40, 1.0));
    stroke.end();
    // Laid sample by sample in whole numbers, the mask can keep a level more of white than the line leaves.
    EXPECT_LE(mask.pixel(100, 39)[0], kPencilLineLeaves + 1);
    EXPECT_EQ(mask.pixel(100, 39)[3], kChannelOne);
}

TEST(StrokePainter, MatchesRebuiltEngine) {
    TiledImage a(QSize(200, 80));
    TiledImage b(QSize(200, 80));
    StrokePainter painter;
    RebuiltStroke rebuilt;
    painter.begin(&a, Qt::black, pencil(), pen(20, 40, 1.0));
    rebuilt.begin(&b, Qt::black, pencil(), pen(20, 40, 1.0));
    for (int x = 30; x <= 180; x += 10) {
        painter.add(pen(x, 40, 1.0));
        rebuilt.add(pen(x, 40, 1.0));
    }
    painter.end();
    rebuilt.end();
    EXPECT_EQ(pixelHash(a), pixelHash(b));
}

// Every tool that paints strokes paints through RebuiltStroke; the Bucket, which paints none, lays nothing.
TEST(StrokePainter, EveryToolUsesRebuilt) {
    for (int i = 0; i <= static_cast<int>(ToolType::Bucket); ++i) {
        const auto tool = static_cast<ToolType>(i);
        EXPECT_EQ(RebuiltStroke::canPaint(defaultSettings(tool)), tool != ToolType::Bucket) << toolTypeKey(tool).toStdString();
    }
    TiledImage a(QSize(200, 80));
    StrokePainter painter;
    painter.begin(&a, Qt::black, defaultSettings(ToolType::Bucket), pen(20, 40, 1.0));
    painter.add(pen(100, 40, 1.0));
    EXPECT_TRUE(painter.end().empty());
    EXPECT_TRUE(a.isEmpty());
}

TEST(RebuiltStroke, PaintsWhileThePenMoves) {
    Document doc(QSize(200, 80), Qt::white);
    StrokeController stroke(&doc);
    drawLine(stroke, pencil());
    // Laid sample by sample in whole numbers, a level from the finished line's.
    EXPECT_NEAR(alphaAt(doc, 100, 40), kPencilLineMiddle, 1);
    stroke.finish();
}

TEST(RebuiltStroke, LiftingOnlyAddsTheLastStretch) {
    Document doc(QSize(200, 80), Qt::white);
    StrokeController stroke(&doc);
    drawLine(stroke, pencil());
    const auto painted = doc.currentLayer()->pixels;
    stroke.finish();
    for (int x = 20; x < 150; x += 3) {
        for (int y = 25; y < 56; y += 3)
            EXPECT_EQ(doc.currentLayer()->pixels.pixel(x, y), painted.pixel(x, y)) << x << ", " << y;
    }
}

TEST(RebuiltStroke, UndoAndRedoWork) {
    Document doc(QSize(200, 80), Qt::white);
    StrokeController stroke(&doc);
    drawLine(stroke, pencil());
    stroke.finish();
    const std::uint64_t painted = pixelHash(doc.currentLayer()->pixels);
    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(pixelHash(doc.currentLayer()->pixels), pixelHash(TiledImage(QSize(200, 80))));
    ASSERT_TRUE(doc.redo());
    EXPECT_EQ(pixelHash(doc.currentLayer()->pixels), painted);
}

TEST(RebuiltStroke, CancelPutsThePixelsBack) {
    Document doc(QSize(200, 80), Qt::white);
    const int steps = doc.undoStack()->count();
    StrokeController stroke(&doc);
    drawLine(stroke, pencil());
    stroke.cancel();
    EXPECT_FALSE(doc.isPainting());
    EXPECT_TRUE(doc.currentLayer()->pixels.isEmpty());
    EXPECT_EQ(doc.undoStack()->count(), steps);
}

TEST(RebuiltStroke, NoBuildUpBetweenEvents) {
    Document doc(QSize(200, 80), Qt::white);
    BrushSettings half = pencil(400);
    half.density = 50;
    half.pressureSize = false;
    StrokeController stroke(&doc);
    drawLine(stroke, half);
    stroke.finish();
    EXPECT_NEAR(alphaAt(doc, 100, 40) / static_cast<double>(kChannelOne), 0.5, 0.02);
}

TEST(RebuiltStroke, ASecondStrokeLaysOverTheFirst) {
    Document doc(QSize(200, 80), Qt::white);
    BrushSettings half = pencil(400);
    half.density = 50;
    half.pressureSize = false;
    StrokeController stroke(&doc);
    drawLine(stroke, half);
    stroke.finish();
    drawLine(stroke, half);
    stroke.finish();
    EXPECT_NEAR(alphaAt(doc, 100, 40) / static_cast<double>(kChannelOne), 0.75, 0.02);
}

TEST(RebuiltStroke, OpacityCapsTheStroke) {
    Document doc(QSize(200, 80), Qt::white);
    BrushSettings faint = pencil(400);
    faint.opacity = 128;
    StrokeController stroke(&doc);
    drawLine(stroke, faint);
    stroke.finish();
    EXPECT_NEAR(alphaAt(doc, 100, 40) / static_cast<double>(kChannelOne), 128.0 / 255.0, 0.01);
}

TEST(RebuiltStroke, WidthFollowsPressureWhenAskedTo) {
    BrushSettings settings = pencil(400);
    settings.pressureSize = true;
    EXPECT_GT(liftedWidth(settings, 100, 1.0), liftedWidth(settings, 100, 0.5));
    settings.pressureSize = false;
    EXPECT_EQ(liftedWidth(settings, 100, 1.0), liftedWidth(settings, 100, 0.5));
}

// The Pencil: width follows pressure in a nearly straight line, and full pressure is a touch under the Size.
TEST(RebuiltStroke, PencilWidthIsLinear) {
    BrushSettings settings = defaultSettings(ToolType::Pencil);
    settings.size = 400;
    EXPECT_NEAR(liftedWidth(settings, 100, 0.25), 9, 1);
    EXPECT_NEAR(liftedWidth(settings, 100, 0.5), 19, 1);
    EXPECT_NEAR(liftedWidth(settings, 100, 1.0), 39, 1);
}

TEST(RebuiltStroke, LowSensitivityIsThinner) {
    BrushSettings settings = pencil(400);
    const int straight = liftedWidth(settings, 100, 0.5);
    settings.sensitivitySize = 50;
    const int curved = liftedWidth(settings, 100, 0.5);
    settings.sensitivitySize = 200;
    const int eager = liftedWidth(settings, 100, 0.5);
    EXPECT_LT(curved, straight);
    EXPECT_GT(eager, straight);
    settings.sensitivitySize = 0;
    EXPECT_GE(liftedWidth(settings, 100, 1.0), 38) << "full pressure still reaches full width";
}

TEST(RebuiltStroke, ZeroSharpnessIsSoftAcrossHalfTheTip) {
    EXPECT_GE(edgeRamp(0), 18);  // of a radius of 40
    EXPECT_LE(edgeRamp(100), 2);
}

TEST(RebuiltStroke, SharpnessMovesTheEdgeSteadily) {
    int previous = edgeRamp(0);
    for (const int sharpness : {25, 50, 75, 100}) {
        const int ramp = edgeRamp(sharpness);
        EXPECT_LT(ramp, previous) << "at sharpness " << sharpness;
        previous = ramp;
    }
}

TEST(RebuiltStroke, ACentreStaysSolidAtAnySharpness) {
    for (const int sharpness : {0, 25, 50, 75, 100})
        EXPECT_NEAR(centreCoverage(sharpness, 100), 1.0, 0.01) << "at sharpness " << sharpness;
}

TEST(RebuiltStroke, DensityMeansTheSameAtAnySharpness) {
    for (const int sharpness : {0, 50, 100})
        EXPECT_NEAR(centreCoverage(sharpness, 50), 0.5, 0.02) << "at sharpness " << sharpness;
}

// Both start at Sharpness 50 %.
TEST(RebuiltStroke, StartAtHalfSharpness) {
    EXPECT_EQ(defaultSettings(ToolType::Pencil).sharpness, 50);
    EXPECT_EQ(defaultSettings(ToolType::Brush).sharpness, 50);
}

TEST(RebuiltStroke, PressureSetsCentrePaint) {
    EXPECT_NEAR(pressedCoverage(1.0), 1.0, 0.01);
    EXPECT_NEAR(pressedCoverage(0.5), 0.5, 0.02);
    EXPECT_NEAR(pressedCoverage(0.25), 0.25, 0.02);
    EXPECT_NEAR(pressedCoverage(0.0), 0.0, 1e-6);
}

TEST(RebuiltStroke, DensityPressureFollows) {
    EXPECT_NEAR(pressedCoverage(1.0, 60), 0.6, 0.02);
    EXPECT_NEAR(pressedCoverage(0.5, 60), 0.3, 0.02);
}

TEST(RebuiltStroke, PressureLeavesDensity) {
    EXPECT_NEAR(pressedCoverage(0.5, 100, 100, false), 1.0, 0.01);
}

TEST(RebuiltStroke, DensitySensitivityMovesTheCurve) {
    EXPECT_LT(pressedCoverage(0.5, 100, 50), pressedCoverage(0.5, 100, 100));
    EXPECT_GT(pressedCoverage(0.5, 100, 150), pressedCoverage(0.5, 100, 100));
    EXPECT_NEAR(pressedCoverage(1.0, 100, 50), 1.0, 0.01);
}

TEST(RebuiltStroke, DensityPressureDoesNotChangeWidth) {
    BrushSettings settings = pencil(400);
    settings.pressureSize = false;
    settings.pressureDensity = true;
    const auto paintedWidth = [&](double pressure) {
        Document doc(QSize(200, 80), Qt::white);
        StrokeController stroke(&doc);
        drawLine(stroke, settings, pressure);
        stroke.finish();
        int width = 0;
        for (int y = 0; y < 80; ++y)
            width += alphaAt(doc, 100, y) > 0 ? 1 : 0;
        return width;
    };
    EXPECT_NEAR(paintedWidth(0.3), paintedWidth(1.0), 1);
}

TEST(RebuiltStroke, PaintBuildsWithPressureAlongAStroke) {
    Document doc(QSize(220, 80), Qt::white);
    BrushSettings settings = pencil(400);
    settings.pressureSize = false;
    settings.pressureDensity = true;
    StrokeController stroke(&doc);
    ASSERT_TRUE(stroke.begin(pen(10, 40.5, 0.1), Qt::black, settings));
    for (int x = 20; x <= 210; x += 10)
        stroke.add(pen(x, 40.5, 0.1 + 0.9 * (x - 10) / 200.0));
    stroke.finish();
    int previous = 0;
    for (int x = 40; x <= 180; x += 20) {
        EXPECT_GT(alphaAt(doc, x, 40), previous) << "at x " << x;
        previous = alphaAt(doc, x, 40);
    }
}

TEST(RebuiltStroke, LightPassesBuildUp) {
    Document doc(QSize(200, 80), Qt::white);
    BrushSettings settings = pencil(400);
    settings.pressureSize = false;
    settings.pressureDensity = true;
    StrokeController stroke(&doc);
    drawLine(stroke, settings, 0.3);
    stroke.finish();
    const int once = alphaAt(doc, 100, 40);
    drawLine(stroke, settings, 0.3);
    stroke.finish();
    EXPECT_GT(alphaAt(doc, 100, 40), once);
}

TEST(RebuiltStroke, EraserPressureErasesLess) {
    Document doc(QSize(200, 80), Qt::white);
    StrokeController stroke(&doc);
    drawLine(stroke, pencil(800));
    stroke.finish();
    BrushSettings eraser = defaultSettings(ToolType::Eraser);
    eraser.size = 400;
    eraser.pressureSize = false;
    eraser.pressureDensity = true;
    drawLine(stroke, eraser, 0.5);
    stroke.finish();
    EXPECT_NEAR(alphaAt(doc, 100, 40) / static_cast<double>(kChannelOne), 0.5, 0.03);
}

// Density is what a line reaches, so a click, which is one stamp, is much lighter than a line at the same pressure.
TEST(RebuiltStroke, DotUsesMostPressure) {
    const auto dotAt = [](double first, double then) {
        TiledImage image(QSize(100, 100));
        BrushSettings settings = pencil(400);
        settings.pressureSize = false;
        settings.pressureDensity = true;
        RebuiltStroke stroke;
        stroke.begin(&image, Qt::black, settings, pen(50.5, 50.5, first));
        stroke.add(pen(50.5, 50.5, then));
        stroke.end();
        return image.pixel(50, 50)[3] / static_cast<double>(kChannelOne);
    };
    EXPECT_GT(dotAt(0.2, 0.5), dotAt(0.2, 0.2) * 1.5) << "the most pressure it reached";
    EXPECT_GT(dotAt(0.5, 0.2), dotAt(0.2, 0.2) * 1.5);
    EXPECT_LT(dotAt(0.5, 0.5), 0.2) << "a line at this pressure is 0.5";
}

// The rules give the Brush density following pressure, reaching full at about 60 %.
TEST(RebuiltStroke, BrushHasDensityPressure) {
    EXPECT_TRUE(defaultSettings(ToolType::Brush).pressureDensity);
    EXPECT_FALSE(defaultSettings(ToolType::Pencil).pressureDensity);
}

TEST(RebuiltStroke, ATaperToNothingLeavesNoStrayPixels) {
    BrushSettings settings = pencil(400);
    TiledImage image(QSize(220, 80));
    image.fill(Qt::white);
    RebuiltStroke stroke;
    stroke.begin(&image, Qt::black, settings, pen(10, 40.3, 1.0));
    for (int x = 20; x <= 200; x += 10)
        stroke.add(pen(x, 40.3, (200 - x) / 190.0));
    stroke.end();
    // Black over white can only darken, and any reading past where the line ends has to stay white.
    for (int y = 30; y < 50; ++y) {
        int previous = 0;
        for (int x = 150; x < 215; ++x) {
            const int value = image.pixel(x, y)[0];
            if (x > 203) {
                EXPECT_EQ(value, kChannelOne) << x << ", " << y;
            }
            if (y == 40 && x > 150) {
                EXPECT_GE(value + 2000, previous) << "lightens towards the tip at " << x;
            }
            if (y == 40)
                previous = value;
        }
    }
}

TEST(PencilDefaults, TheyAreTheSpecsStartingValues) {
    const BrushSettings pencil = defaultSettings(ToolType::Pencil);
    EXPECT_EQ(pencil.size, 100);
    EXPECT_EQ(pencil.sharpness, 50);
    EXPECT_EQ(pencil.edge, kEdgePresets - 1);
    EXPECT_EQ(pencil.density, 100);
    EXPECT_EQ(pencil.minSize, 0);
    EXPECT_EQ(pencil.minDensity, 0);
    EXPECT_TRUE(pencil.pressureSize);
    EXPECT_FALSE(pencil.pressureDensity);
    EXPECT_EQ(pencil.sensitivitySize, 100);
    EXPECT_EQ(pencil.sensitivityDensity, 100);
    EXPECT_FALSE(pencil.stabilizer.has_value()) << "Global";
}

// A tap is one stamp, at the most pressure it reached: full size, even, and lighter than a line.
TEST(StrokeStart, AHardTapIsOneFullSizeStamp) {
    BrushSettings settings = pencil(400);
    TiledImage image(QSize(100, 100));
    RebuiltStroke stroke;
    stroke.begin(&image, Qt::black, settings, pen(50.5, 50.5, 0.0));
    stroke.add(pen(50.5, 50.5, 1.0));
    stroke.end();
    EXPECT_GT(image.pixel(50, 50)[3], kChannelOne / 5);
    EXPECT_LT(image.pixel(50, 50)[3], kChannelOne);
    EXPECT_EQ(image.pixel(50, 35)[3], image.pixel(50, 50)[3]) << "18 px from the centre of a 20 px radius";
}

TEST(StrokeStart, ATapThatWobblesCountsAsATap) {
    BrushSettings settings = pencil(400);
    TiledImage image(QSize(100, 100));
    RebuiltStroke stroke;
    stroke.begin(&image, Qt::black, settings, pen(50.5, 50.5, 0.0));
    stroke.add(pen(51.0, 50.5, 1.0));
    stroke.add(pen(51.5, 50.8, 1.0));
    stroke.end();
    EXPECT_GT(image.pixel(50, 35)[3], kChannelOne / 5);
    EXPECT_EQ(image.pixel(50, 35)[3], image.pixel(50, 50)[3]) << "one stamp, not a short line";
}

TEST(PressureRange, AFirmPressCountsAsFull) {
    BrushSettings settings = pencil(400);
    TiledImage image(QSize(200, 80));
    RebuiltStroke stroke;
    stroke.setPressureRange({0.0, 0.8});
    stroke.begin(&image, Qt::black, settings, pen(20, 40.5, 0.8));
    for (int x = 30; x <= 180; x += 10)
        stroke.add(pen(x, 40.5, 0.8));
    stroke.end();
    EXPECT_GT(image.pixel(100, 23)[3], kChannelOne / 2) << "full width at a reading of 0.8";
}

TEST(PressureRange, BelowTheLowEndCountsAsNone) {
    BrushSettings settings = pencil(400);
    TiledImage image(QSize(200, 80));
    RebuiltStroke stroke;
    stroke.setPressureRange({0.3, 0.8});
    stroke.begin(&image, Qt::black, settings, pen(20, 40.5, 0.2));
    for (int x = 30; x <= 180; x += 10)
        stroke.add(pen(x, 40.5, 0.2));
    stroke.end();
    EXPECT_TRUE(image.isEmpty());
}

TEST(PressureRange, AMouseIgnoresIt) {
    BrushSettings settings = pencil(400);
    TiledImage image(QSize(200, 80));
    RebuiltStroke stroke;
    stroke.setPressureRange({0.5, 0.8});
    InputSample mouse = pen(20, 40.5, 0.3);
    mouse.kind = PointerKind::Mouse;
    stroke.begin(&image, Qt::black, settings, mouse);
    for (int x = 30; x <= 180; x += 10) {
        mouse.pos = QPointF(x, 40.5);
        stroke.add(mouse);
    }
    stroke.end();
    EXPECT_FALSE(image.isEmpty());
}

TEST(ShapedTips, NoStabilizerNoTail) {
    StrokeSmoother plain(0);
    EXPECT_EQ(plain.feed(timed(10, 0.5, 0)).size(), 1u);
    EXPECT_EQ(plain.feed(timed(20, 0.5, 8)).size(), 1u);
    EXPECT_TRUE(plain.finish().empty());
}

TEST(ShapedTips, SuddenDropKeepsBody) {
    BrushSettings settings = pencil(400);
    Document doc(QSize(460, 80), Qt::white);
    StrokeController stroke(&doc);
    ASSERT_TRUE(stroke.begin(timed(10, 1.0, 0), Qt::black, settings, 15));
    for (int i = 1; i <= 40; ++i)
        stroke.add(timed(10 + i * 10, i < 38 ? 1.0 : 0.1, i * 8u));
    stroke.finish();
    EXPECT_GE(widthAt(doc, 330), 30) << "most of the body holds until the end starts to close";
}

TEST(ShapedTips, DipsShowInPlace) {
    BrushSettings settings = pencil(400);
    Document doc(QSize(420, 80), Qt::white);
    StrokeController stroke(&doc);
    ASSERT_TRUE(stroke.begin(timed(10, 0.2, 0), Qt::black, settings, 5));
    for (int i = 1; i <= 40; ++i)
        stroke.add(timed(10 + i * 8, i < 15 ? 0.2 : 1.0, i * 8u));
    stroke.finish();
    EXPECT_LT(widthAt(doc, 100), 14);
    EXPECT_GE(widthAt(doc, 200), 36);
}

TEST(ShapedTips, StabilizedTipStaysBehind) {
    BrushSettings settings = pencil(400);
    Document doc(QSize(320, 80), Qt::white);
    StrokeController stroke(&doc);
    ASSERT_TRUE(stroke.begin(timed(10, 1.0, 0), Qt::black, settings, 15));
    for (int i = 1; i <= 30; ++i)
        stroke.add(timed(10 + i * 8, 1.0, i * 8u));
    stroke.finish();
    EXPECT_GE(widthAt(doc, 120), 36);
    EXPECT_LT(widthAt(doc, 240), widthAt(doc, 200));
    EXPECT_LT(widthAt(doc, 240), 22);
    EXPECT_EQ(alphaAt(doc, 275, 40), 0);
}

TEST(Settings, AQuickShapeIgnoresStrokeEnds) {
    BrushSettings settings = pencil(200);
    Document doc(QSize(200, 80), Qt::white);
    StrokeController stroke(&doc);
    drawLine(stroke, settings);
    std::vector<InputSample> shape;
    for (int x = 20; x <= 180; x += 20)
        shape.push_back(pen(x, 60.5, 1.0));
    stroke.repaintAlong(shape);
    const std::uint64_t shown = pixelHash(doc.currentLayer()->pixels);
    EXPECT_GT(alphaAt(doc, 22, 60), 0) << "no fine start";
    EXPECT_GT(alphaAt(doc, 178, 60), 0) << "and no narrow end";
    stroke.finish();
    EXPECT_EQ(pixelHash(doc.currentLayer()->pixels), shown);
}

TEST(RebuiltStroke, MinimumSizeKeepsSomeWidth) {
    BrushSettings settings = pencil(400);
    settings.pressureSize = true;
    settings.minSize = 50;
    EXPECT_NEAR(liftedWidth(settings, 100, 0.0), 20, 2);
}

TEST(RebuiltStroke, ALiftNarrowsThePenToNothingAtItsEnd) {
    BrushSettings settings = pencil(400);
    settings.pressureSize = true;
    Document doc(QSize(200, 80), Qt::white);
    StrokeController stroke(&doc);
    ASSERT_TRUE(stroke.begin(pen(20, 40.5, 0.8), Qt::black, settings));
    for (int x = 30; x <= 100; x += 10)
        stroke.add(pen(x, 40.5, 0.8));
    for (int x = 110; x <= 180; x += 10)
        stroke.add(pen(x, 40.5, 0.8 * (180 - x) / 80.0 + 0.02));
    stroke.finish();
    EXPECT_GT(widthAt(doc, 90), 25);
    EXPECT_LT(widthAt(doc, 175), 6);
    EXPECT_EQ(alphaAt(doc, 183, 40), 0);
}

// A pen's lift is pressure 0 where it last was, but a place keeps the firmer of its two samples: a sudden lift reaches the last sample
// with its own width and ends round there, as the reference's does.
TEST(RebuiltStroke, SuddenLiftKeepsWidth) {
    BrushSettings settings = pencil(400);
    settings.pressureSize = true;
    Document lifted(QSize(220, 80), Qt::white);
    StrokeController stroke(&lifted);
    drawLine(stroke, settings, 0.8);
    stroke.finish();
    EXPECT_EQ(widthAt(lifted, 180), widthAt(lifted, 100));
    EXPECT_GT(alphaAt(lifted, 190, 40), 0) << "its round end, past the last sample";
}

TEST(RebuiltStroke, AMouseIsntNarrowedAtTheLift) {
    BrushSettings settings = pencil(400);
    settings.pressureSize = true;
    Document doc(QSize(200, 80), Qt::white);
    StrokeController stroke(&doc);
    InputSample mouse = pen(20, 40.5, 1.0);
    mouse.kind = PointerKind::Mouse;
    ASSERT_TRUE(stroke.begin(mouse, Qt::black, settings));
    for (int x = 30; x <= 180; x += 10) {
        mouse.pos = QPointF(x, 40.5);
        stroke.add(mouse);
    }
    stroke.finish();
    EXPECT_NEAR(widthAt(doc, 178), widthAt(doc, 100), 2);
}

TEST(RebuiltStroke, ReportsWhereItPainted) {
    TiledImage image(QSize(200, 80));
    RebuiltStroke stroke;
    QRect dirty = stroke.begin(&image, Qt::black, pencil(), pen(20, 40, 1.0));
    for (int x = 30; x <= 180; x += 10)
        dirty |= stroke.add(pen(x, 40, 1.0));
    dirty |= stroke.lift();
    const QRect painted = image.contentBounds(true);
    EXPECT_FALSE(painted.isEmpty());
    EXPECT_TRUE(dirty.contains(painted)) << "painted outside the reported area";
}

TEST(RebuiltStroke, GivesBackTheTilesAsTheyWere) {
    TiledImage image(QSize(200, 80));
    image.fill(QRect(0, 0, 64, 64), Qt::white);
    const TilePtr untouched = image.tileShared(0, 0);
    RebuiltStroke stroke;
    stroke.begin(&image, Qt::black, pencil(), pen(20, 40, 1.0));
    stroke.add(pen(30, 40, 1.0));
    stroke.add(pen(40, 40, 1.0));
    const TileMap before = stroke.end();
    ASSERT_TRUE(before.contains(TileCoord{0, 0}));
    EXPECT_EQ(before.at(TileCoord{0, 0}), untouched);
    EXPECT_NE(image.tileShared(0, 0), untouched);
}

TEST(RebuiltStroke, AQuickShapeStaysAsItsShown) {
    Document doc(QSize(200, 80), Qt::white);
    StrokeController stroke(&doc);
    drawLine(stroke, pencil());
    std::vector<InputSample> shape;
    for (int x = 20; x <= 180; x += 20)
        shape.push_back(pen(x, 60.5, 1.0));
    stroke.repaintAlong(shape);
    const std::uint64_t shown = pixelHash(doc.currentLayer()->pixels);
    EXPECT_EQ(alphaAt(doc, 100, 40), 0);
    EXPECT_GT(alphaAt(doc, 178, 60), 0);
    stroke.finish();
    EXPECT_EQ(pixelHash(doc.currentLayer()->pixels), shown);
}

TEST(RebuiltStroke, ClearingRestoresLayer) {
    Document doc(QSize(200, 80), Qt::white);
    StrokeController stroke(&doc);
    drawLine(stroke, pencil());
    stroke.clearPainted();
    EXPECT_EQ(pixelHash(doc.currentLayer()->pixels), pixelHash(TiledImage(QSize(200, 80))));
    stroke.cancel();
}

namespace {

// `showEvery` is how many events go by between showing what's been laid: 0 paints without a thread of its own. `viewLevel` is how far
// out the view the frames are for is, 2^viewLevel; at 0 they're whole tiles.
QImage strokeShownEvery(int showEvery, const BrushSettings& settings = pencil(400), const QColor& color = Qt::black,
                        const SelectionMask* selection = nullptr, int viewLevel = 0) {
    Document doc(QSize(460, 120), Qt::white);
    doc.paintTarget(doc.currentLayerId()).value()->fill(QRect(100, 0, 60, 120), QColor(200, 40, 40));
    if (selection)
        (void)doc.setSelection(*selection);
    StrokeController stroke(&doc);
    if (showEvery > 0)
        stroke.paintInBackground({}, {});
    EXPECT_TRUE(stroke.begin(timed(30, 0.4, 0), color, settings, 12));
    stroke.setViewLevel(viewLevel);
    for (int i = 1; i <= 50; ++i) {
        stroke.add(timed(30 + i * 8.0, 0.5 + 0.4 * std::sin(i * 0.2), i * 8u));
        if (showEvery > 0 && i % showEvery == 0)
            stroke.showPaint();
    }
    stroke.finish();
    return doc.projection().copy();
}

void expectTheSameInBackground(const BrushSettings& settings, const QColor& color = Qt::black, const SelectionMask* selection = nullptr) {
    const QImage alone = strokeShownEvery(0, settings, color, selection);
    EXPECT_EQ(strokeShownEvery(1, settings, color, selection), alone);
    EXPECT_EQ(strokeShownEvery(7, settings, color, selection), alone);
    EXPECT_EQ(strokeShownEvery(1000, settings, color, selection), alone) << "shown only at the lift";
}

}

TEST(Background, MatchesOneThread) {
    BrushSettings settings = pencil(400);
    settings.sharpness = 40;
    expectTheSameInBackground(settings);
    settings.sharpness = 100;
    expectTheSameInBackground(settings);
}

TEST(Background, AHugeTipGivesTheSamePixels) {
    BrushSettings settings = pencil(8000);
    settings.sharpness = 0;
    expectTheSameInBackground(settings);
}

// A mixing stroke paints dab by dab onto its own copy of the layer, on the worker's thread or the caller's.
TEST(Background, TheMixingToolsGiveTheSamePixels) {
    for (const ToolType tool : {ToolType::Brush, ToolType::WaterColor, ToolType::Marker}) {
        BrushSettings settings = defaultSettings(tool);
        settings.size = 300;
        expectTheSameInBackground(settings, QColor(30, 90, 220));
    }
}

TEST(Background, MixingInSelectionMatches) {
    const SelectionMask selection = selection::rectangle(QSize(460, 120), QRectF(60, 0, 200, 120), false);
    BrushSettings settings = defaultSettings(ToolType::Brush);
    settings.size = 300;
    expectTheSameInBackground(settings, QColor(30, 90, 220), &selection);
}

TEST(Background, AnEraserGivesTheSamePixels) {
    BrushSettings settings = pencil(300);
    settings.tool = ToolType::Eraser;
    expectTheSameInBackground(settings);
}

// The blocks a zoomed-out view shows come with the frames, and the lift's and end's frames are shown without taking them. Kept,
// they came out with the next stroke's first frame as that frame's level: a level-1 block (32² pixels) put where a level-2 view
// has room for 16², past the end of the compositor's buffer.
TEST(Background, ANewStrokeShowsNoBlocksOfTheLastOne) {
    TiledImage target(QSize(460, 120));
    RebuiltStroke stroke;
    stroke.paintInBackground({}, {});
    for (const int level : {1, 2}) {
        stroke.begin(&target, Qt::black, pencil(400), timed(30, 0.5, 0));
        stroke.setViewLevel(level);
        int shownLevel = -1;
        EXPECT_TRUE(stroke.takeShownBlocks(shownLevel).empty()) << "at level " << level;
        for (int i = 1; i <= 30; ++i) {
            stroke.add(timed(30 + i * 12.0, 0.5, i * 8u));
            if (i % 5 == 0) {  // shown as a canvas does (StrokeController::reportShown)
                stroke.waitUntilCaughtUp();
                (void)stroke.showNow();
                (void)stroke.takeShownBlocks(shownLevel);
            }
        }
        stroke.lift();
        (void)stroke.end();
    }
}

namespace {

// A stroke shown after every pen event once its thread has caught up, so each event's stamps are merged in a frame of their own.
QImage strokeShownCaughtUp(const BrushSettings& settings) {
    Document doc(QSize(460, 120), Qt::white);
    doc.paintTarget(doc.currentLayerId()).value()->fill(QRect(100, 0, 60, 120), QColor(200, 40, 40));
    StrokeController stroke(&doc);
    stroke.paintInBackground({}, {});
    EXPECT_TRUE(stroke.begin(timed(30, 0.4, 0), Qt::black, settings, 12));
    for (int i = 1; i <= 50; ++i) {
        stroke.add(timed(30 + i * 8.0, 0.5 + 0.4 * std::sin(i * 0.2), i * 8u));
        stroke.waitUntilCaughtUp();
        stroke.showPaint();
    }
    stroke.finish();
    return doc.projection().copy();
}

}

namespace {

// The tiles merged while `paint` ran, whole and by what changed alone.
template <typename Paint> MergedTiles mergedBy(const Paint& paint) {
    const MergedTiles before = mergedTilesForTesting();
    paint();
    const MergedTiles after = mergedTilesForTesting();
    return {after.whole - before.whole, after.changed - before.changed};
}

}

// From kStampGridTwoFrom the Pencil and Eraser lay their stamps on a grid. A frame merges only the cells changed since the last one,
// over the tile as last merged: the same pixels as working each tile out again whole, and as one thread. Short of full opacity, as at full
// they lay straight onto the layer and nothing is merged.
TEST(Background, ChangedCellMergeMatches) {
    constexpr int kOnGrid = 10000;  // tenths of a px: a 1000 px tip, past kStampGridTwoFrom
    constexpr int kOnGridOpacity = 200;  // of 255
    for (const ToolType tool : {ToolType::Pencil, ToolType::Eraser}) {
        BrushSettings settings = pencil(kOnGrid);
        settings.tool = tool;
        settings.opacity = kOnGridOpacity;
        QImage whole, changed;
        setMergeRebuildsWhole(true);
        const MergedTiles rebuilding = mergedBy([&] { whole = strokeShownCaughtUp(settings); });
        setMergeRebuildsWhole(false);
        const MergedTiles changing = mergedBy([&] { changed = strokeShownCaughtUp(settings); });
        EXPECT_EQ(rebuilding.changed, 0) << int(tool);
        EXPECT_GT(changing.changed, 0) << int(tool);
        EXPECT_EQ(changed, whole) << int(tool);
        EXPECT_EQ(strokeShownEvery(0, settings), whole) << int(tool);
    }
}

// Zoomed out, the frames are blocks at the view's scale and the whole tiles wait for the stroke's end: the finished pixels are the same.
// A Brush this wide that falls behind would lay what's waiting in fewer dabs, by the clock, so that's decided here: never.
TEST(Background, ZoomedOutFramesMatch) {
    constexpr int kZoomedOut = 4;  // the view is 2^this out, as the whole of a 16000 px canvas in a window
    constexpr int kOnGrid = 10000;  // tenths of a px: a 1000 px tip, past kStampGridTwoFrom
    constexpr int kFull = 255, kOnGridOpacity = 200;  // of 255: at full the Pencil lays straight onto the layer, short of it on its grid
    StrokeWorker::setBacklogForTests(StrokeWorker::Backlog::Never);
    for (const auto& [tool, opacity] : {std::pair{ToolType::Pencil, kFull}, std::pair{ToolType::Pencil, kOnGridOpacity},
                                        std::pair{ToolType::Brush, kFull}, std::pair{ToolType::Marker, kFull}}) {
        BrushSettings settings = tool == ToolType::Pencil ? pencil(kOnGrid) : defaultSettings(tool);
        settings.size = kOnGrid;
        settings.opacity = opacity;
        QImage alone;
        const MergedTiles merged = mergedBy([&] { alone = strokeShownEvery(0, settings, QColor(30, 90, 220)); });
        EXPECT_EQ(merged.whole + merged.changed > 0, opacity != kFull) << "only a grid's tiles are merged, " << int(tool);
        EXPECT_EQ(strokeShownEvery(1, settings, QColor(30, 90, 220), nullptr, kZoomedOut), alone) << int(tool);
        EXPECT_EQ(strokeShownEvery(7, settings, QColor(30, 90, 220), nullptr, kZoomedOut), alone) << int(tool);
    }
    StrokeWorker::setBacklogForTests(StrokeWorker::Backlog::ByTheClock);
}

// Zoomed out, a block along the canvas's right or bottom edge that is part off it is the average of its pixels on the canvas, as the
// compositor's blocks are once the stroke is laid: a stroke over all of the canvas shows it as covered as the whole block beside it,
// whatever the layer keeps past the edge.
// Both ways a stroke makes its blocks: a plain grid's from its points (the Pencil this wide, short of full opacity, which it would
// lay straight onto the layer), and the rest from merged tiles.
TEST(Background, EdgeBlocksFullyCovered) {
    constexpr int kZoomedOut = 4;  // blocks of 16 px: 460 x 120 leaves 12 columns and 8 rows of the last ones on the canvas
    constexpr int kOnGrid = 10000;  // tenths of a px: a 1000 px tip, past kStampGridTwoFrom, over all of the canvas
    constexpr int kOnGridOpacity = 200;  // of 255: short of full, so the Pencil lays on its grid
    // The blocks are floats from the same coverage, summed in another order: they agreed within 2e-6 here, and blocks that counted
    // what lies past the edge were 0.04 to 0.11 off.
    constexpr float kSameCoverage = 1e-3f;
    constexpr int kLastTileX = 7, kLastTileY = 1;
    constexpr int kSide = Tile::kSize >> kZoomedOut;  // blocks a side of a tile
    StrokeWorker::setBacklogForTests(StrokeWorker::Backlog::Never);
    for (const ToolType tool : {ToolType::Pencil, ToolType::Brush}) {
        BrushSettings settings = tool == ToolType::Pencil ? pencil(kOnGrid) : defaultSettings(tool);
        settings.size = kOnGrid;
        // Hard and even, so the canvas is covered all over alike.
        settings.sharpness = 100;
        settings.density = 100;
        settings.pressureSize = false;
        settings.pressureDensity = false;
        if (tool == ToolType::Pencil)
            settings.opacity = kOnGridOpacity;
        const QSize canvas(460, 120);
        TiledImage target(canvas);
        // Kept past the right and bottom edges, as after a move; the stroke covers it too, but not as it covers the empty canvas.
        QImage past(canvas + QSize(Tile::kSize, Tile::kSize), QImage::Format_ARGB32);
        past.fill(QColor(200, 40, 40));
        target.writeImage(past.copy(0, 0, Tile::kSize, past.height()), QPoint(canvas.width(), 0));
        target.writeImage(past.copy(0, 0, past.width(), Tile::kSize), QPoint(0, canvas.height()));
        RebuiltStroke stroke;
        stroke.paintInBackground({}, {});
        stroke.begin(&target, Qt::black, settings, timed(30, 0.5, 0));
        stroke.setViewLevel(kZoomedOut);
        for (int i = 1; i <= 30; ++i)
            stroke.add(timed(30 + i * 12.0, 0.5, i * 8u));
        stroke.waitUntilCaughtUp();
        (void)stroke.showNow();
        int level = -1;
        const auto blocks = stroke.takeShownBlocks(level);
        ASSERT_EQ(level, kZoomedOut) << int(tool);
        const auto alpha = [&](int tx, int ty, int x, int y) {
            const auto found = blocks.find(TileCoord{tx, ty});
            return found == blocks.end() ? -1.0f : found->second[std::size_t((y * kSide + x) * 4 + 3)];
        };
        const float whole = alpha(kLastTileX - 1, kLastTileY, kSide - 1, kSide - 1);
        EXPECT_GT(whole, 0.0f) << "the stroke covers the block, " << int(tool);
        EXPECT_NEAR(alpha(kLastTileX, kLastTileY - 1, 0, 0), whole, kSameCoverage) << "the last column, " << int(tool);
        EXPECT_NEAR(alpha(kLastTileX - 1, kLastTileY, 0, kSide - 1), whole, kSameCoverage) << "the last row, " << int(tool);
        EXPECT_NEAR(alpha(kLastTileX, kLastTileY, 0, kSide - 1), whole, kSameCoverage) << "the corner, " << int(tool);
        stroke.lift();
        (void)stroke.end();
    }
    StrokeWorker::setBacklogForTests(StrokeWorker::Backlog::ByTheClock);
}

TEST(Background, ASelectionLimitsItTheSameWay) {
    const SelectionMask selection = selection::rectangle(QSize(460, 120), QRectF(60, 0, 200, 120), false);
    expectTheSameInBackground(pencil(400), Qt::black, &selection);
}

TEST(Background, NothingLandsUntilAsked) {
    Document doc(QSize(460, 120), Qt::white);
    StrokeController stroke(&doc);
    stroke.paintInBackground({}, {});
    int reports = 0;
    QObject guard;
    QObject::connect(&doc, &Document::imageChanged, &guard, [&reports] { ++reports; });
    ASSERT_TRUE(stroke.begin(timed(30, 1.0, 0), Qt::black, pencil(200)));
    for (int i = 1; i <= 10; ++i)
        stroke.add(timed(30 + i * 8.0, 1.0, i * 8u));
    stroke.waitUntilCaughtUp();
    EXPECT_TRUE(stroke.hasUnshownPaint());
    EXPECT_EQ(reports, 0);
    EXPECT_TRUE(doc.currentLayer()->pixels.isEmpty());
    stroke.showPaint();
    EXPECT_FALSE(stroke.hasUnshownPaint());
    EXPECT_EQ(reports, 1);
    EXPECT_FALSE(doc.currentLayer()->pixels.isEmpty());
    stroke.finish();
}

TEST(Background, ItSaysWhenThereIsAFrameToShow) {
    Document doc(QSize(460, 120), Qt::white);
    StrokeController stroke(&doc);
    std::atomic<int> frames{0};
    stroke.paintInBackground([&frames] { ++frames; }, {});
    ASSERT_TRUE(stroke.begin(timed(30, 1.0, 0), Qt::black, pencil(200)));
    for (int i = 1; i <= 10; ++i)
        stroke.add(timed(30 + i * 8.0, 1.0, i * 8u));
    stroke.waitUntilCaughtUp();
    EXPECT_GT(frames.load(), 0);
    stroke.finish();
}

TEST(Background, ACancelledStrokeLeavesNothingBehind) {
    Document doc(QSize(460, 120), Qt::white);
    const QImage before = doc.projection().copy();
    StrokeController stroke(&doc);
    stroke.paintInBackground({}, {});
    ASSERT_TRUE(stroke.begin(timed(30, 1.0, 0), Qt::black, pencil(200)));
    for (int i = 1; i <= 10; ++i)
        stroke.add(timed(30 + i * 8.0, 1.0, i * 8u));
    stroke.waitUntilCaughtUp();
    stroke.showPaint();
    stroke.cancel();
    EXPECT_FALSE(stroke.hasUnshownPaint());
    EXPECT_EQ(doc.projection(), before);
}

TEST(Background, UndoPutsThePictureBack) {
    Document doc(QSize(460, 120), Qt::white);
    const QImage before = doc.projection().copy();
    StrokeController stroke(&doc);
    stroke.paintInBackground({}, {});
    ASSERT_TRUE(stroke.begin(timed(30, 1.0, 0), Qt::black, pencil(200)));
    for (int i = 1; i <= 10; ++i)
        stroke.add(timed(30 + i * 8.0, 1.0, i * 8u));
    stroke.finish();
    const QImage painted = doc.projection().copy();
    EXPECT_NE(painted, before);
    doc.undoStack()->undo();
    EXPECT_EQ(doc.projection(), before);
    doc.undoStack()->redo();
    EXPECT_EQ(doc.projection(), painted);
}

TEST(Background, StrokesChainInOrder) {
    const auto paintTwo = [](bool background) {
        Document doc(QSize(460, 120), Qt::white);
        StrokeController stroke(&doc);
        if (background)
            stroke.paintInBackground({}, {});
        for (const double y : {40.0, 60.0}) {
            InputSample first = timed(30, 1.0, 0);
            first.pos.setY(y);
            EXPECT_TRUE(stroke.begin(first, Qt::black, pencil(300)));
            for (int i = 1; i <= 20; ++i) {
                InputSample sample = timed(30 + i * 8.0, 1.0, i * 8u);
                sample.pos.setY(y);
                stroke.add(sample);
            }
            stroke.finish();
        }
        return doc.projection().copy();
    };
    EXPECT_EQ(paintTwo(true), paintTwo(false));
}

TEST(Background, QuickShapeRepaintMatches) {
    const auto repainted = [](bool background) {
        Document doc(QSize(460, 120), Qt::white);
        StrokeController stroke(&doc);
        if (background)
            stroke.paintInBackground({}, {});
        EXPECT_TRUE(stroke.begin(timed(30, 1.0, 0), Qt::black, pencil(300)));
        for (int i = 1; i <= 20; ++i)
            stroke.add(timed(30 + i * 8.0, 1.0, i * 8u));
        std::vector<InputSample> path;
        for (int i = 0; i <= 30; ++i)
            path.push_back(timed(50 + i * 10.0, 1.0, i * 8u));
        stroke.repaintAlong(path);
        stroke.finish();
        return doc.projection().copy();
    };
    EXPECT_EQ(repainted(true), repainted(false));
}

// The Pixel Art Pen paints on a thread of its own too: nothing reaches the canvas until a frame is shown,
// and the finished pixels are those of one thread.
TEST(Background, PixelPenHasItsOwnThread) {
    Document doc(QSize(460, 120), Qt::white);
    StrokeController stroke(&doc);
    stroke.paintInBackground({}, {});
    BrushSettings settings = pencil(200);
    settings.tool = ToolType::PixelArtPen;
    ASSERT_TRUE(stroke.begin(timed(30, 1.0, 0), Qt::black, settings));
    for (int i = 1; i <= 10; ++i)
        stroke.add(timed(30 + i * 8.0, 1.0, i * 8u));
    stroke.waitUntilCaughtUp();
    EXPECT_TRUE(stroke.hasUnshownPaint());
    EXPECT_TRUE(doc.currentLayer()->pixels.isEmpty());
    stroke.showPaint();
    EXPECT_FALSE(doc.currentLayer()->pixels.isEmpty());
    stroke.finish();
}

TEST(Background, FormerFirstEngineMatches) {
    constexpr int kWide = 3000;  // tenths of a px: a 300 px tip
    BrushSettings pixelArt = pencil(kWide);
    pixelArt.tool = ToolType::PixelArtPen;
    expectTheSameInBackground(pixelArt);
    BrushSettings textured = pencil(kWide);
    textured.texture = QStringLiteral("Canvas");  // without a library the tip stays round
    expectTheSameInBackground(textured);
    BrushSettings brush = defaultSettings(ToolType::Brush);
    brush.size = kWide;
    brush.texture = QStringLiteral("Canvas");
    expectTheSameInBackground(brush, QColor(30, 90, 220));
}

namespace {

void addLine(StrokeController& stroke, int events = 30) {
    for (int i = 1; i <= events; ++i)
        stroke.add(timed(30 + i * 8.0, 0.6 + 0.3 * std::sin(i * 0.3), i * 8u));
}

}

TEST(BackgroundLift, StrokeRunsToTheEnd) {
    Document doc(QSize(460, 120), Qt::white);
    StrokeController stroke(&doc);
    stroke.paintInBackground({}, {});
    const int steps = doc.undoStack()->count();
    ASSERT_TRUE(stroke.begin(timed(30, 0.5, 0), Qt::black, pencil(600)));
    addLine(stroke);
    stroke.finishInBackground();
    EXPECT_TRUE(stroke.isFinishing());
    EXPECT_TRUE(stroke.isActive());
    EXPECT_TRUE(doc.isPainting());
    EXPECT_EQ(doc.undoStack()->count(), steps);
    stroke.waitUntilCaughtUp();
    EXPECT_TRUE(stroke.isPainted());
    stroke.finish();
    EXPECT_FALSE(stroke.isFinishing());
    EXPECT_FALSE(stroke.isActive());
    EXPECT_FALSE(doc.isPainting());
    EXPECT_EQ(doc.undoStack()->count(), steps + 1);
}

TEST(BackgroundLift, TheFinalPixelsAreTheSame) {
    const auto painted = [](bool background) {
        Document doc(QSize(460, 120), Qt::white);
        StrokeController stroke(&doc);
        if (background)
            stroke.paintInBackground({}, {});
        EXPECT_TRUE(stroke.begin(timed(30, 0.5, 0), Qt::black, pencil(600), 12));
        addLine(stroke);
        if (background)
            stroke.finishInBackground();
        stroke.finish();
        return doc.projection().copy();
    };
    EXPECT_EQ(painted(true), painted(false));
}

TEST(BackgroundLift, ItSaysOnceMoreWhenPaintingIsDone) {
    Document doc(QSize(460, 120), Qt::white);
    StrokeController stroke(&doc);
    std::atomic<bool> doneWhenTold{false};
    stroke.paintInBackground([&] { doneWhenTold = doneWhenTold || stroke.isFinishing(); }, {});
    ASSERT_TRUE(stroke.begin(timed(30, 0.5, 0), Qt::black, pencil(200)));
    addLine(stroke, 3);
    stroke.finishInBackground();
    stroke.waitUntilCaughtUp();
    stroke.finish();
    EXPECT_TRUE(doneWhenTold.load());
}

TEST(BackgroundLift, CancelDoesNotWait) {
    Document doc(QSize(2000, 1500), Qt::white);
    const QImage before = doc.projection().copy();
    StrokeController stroke(&doc);
    stroke.paintInBackground({}, {});
    ASSERT_TRUE(stroke.begin(timed(30, 0.5, 0), Qt::black, pencil(20000)));
    addLine(stroke, 200);
    stroke.finishInBackground();
    stroke.cancel();
    EXPECT_FALSE(stroke.isActive());
    EXPECT_FALSE(doc.isPainting());
    EXPECT_EQ(doc.projection(), before);
}

#if defined(__linux__) || defined(_WIN32)
namespace {

// How far the calling thread gives way: more the higher it is.
int givesWayBy() {
#ifdef __linux__
    return getpriority(PRIO_PROCESS, static_cast<id_t>(syscall(SYS_gettid)));
#else
    return -GetThreadPriority(GetCurrentThread());
#endif
}

}

TEST(ThreadPriority, WorkerGivesWay) {
    int worker = 0;
    std::thread([&worker] {
        lowerThisThreadsPriority();
        worker = givesWayBy();
    }).join();
#ifdef _WIN32
    EXPECT_EQ(worker, givesWayBy());
#else
    EXPECT_GT(worker, givesWayBy()) << "and only the worker";
#endif
}

TEST(ThreadPriority, StrokeGivesWay) {
    Document doc(QSize(200, 80), Qt::white);
    StrokeController stroke(&doc);
    std::atomic<bool> told{false};
    std::atomic<int> strokes{0};
    stroke.paintInBackground(
        [&] {  // on the stroke's thread
            strokes = givesWayBy();
            told = true;
        },
        {});
    ASSERT_TRUE(stroke.begin(timed(30, 0.5, 0), Qt::black, pencil()));
    stroke.finish();
    ASSERT_TRUE(told);
    // Jobs enough, 1 ms each, for the pool's own threads to wake and take some from this one.
    std::vector<int> jobs(64);
    WorkerPool::forStrokes().run(static_cast<int>(jobs.size()), [&jobs](int i) {
        jobs[static_cast<std::size_t>(i)] = givesWayBy();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    });
    const int pools = *std::ranges::max_element(jobs);
#ifdef _WIN32
    EXPECT_EQ(strokes, givesWayBy());
    EXPECT_EQ(pools, givesWayBy());
#else
    EXPECT_GT(strokes, givesWayBy());
    if (WorkerPool::forStrokes().size() > 1) {
        EXPECT_GT(pools, givesWayBy());
    }
#endif
}
#endif

namespace {

struct UsableGuard {
    explicit UsableGuard(std::int64_t bytes) { stroke_memory::usableOverride() = bytes; }
    ~UsableGuard() {
        stroke_memory::usableOverride() = 0;
        stroke_memory::setPolicy({});
    }
};

BrushSettings marker(int size) {
    BrushSettings settings = defaultSettings(ToolType::Marker);
    settings.size = size;
    return settings;
}

QImage paintedLine(const BrushSettings& settings, QStringList* messages = nullptr) {
    Document doc(QSize(200, 80), Qt::white);
    QObject guard;
    if (messages) {
        QObject::connect(&doc, &Document::strokeLimited, &guard,
                         [messages](int chosen, int used) { messages->append(QStringLiteral("limited %1 to %2").arg(chosen).arg(used)); });
        QObject::connect(&doc, &Document::strokeStopped, &guard, [messages] { messages->append(QStringLiteral("stopped")); });
    }
    StrokeController stroke(&doc);
    drawLine(stroke, settings);
    stroke.finish();
    return doc.currentLayer()->pixels.toImage();
}

}

TEST(StrokeMemory, EstimateGrowsWithSize) {
    const std::int64_t narrow = stroke_memory::estimateBytes(marker(6000), QSize(3000, 3000));
    const std::int64_t wide = stroke_memory::estimateBytes(marker(40000), QSize(3000, 3000));
    const std::int64_t huge = stroke_memory::estimateBytes(marker(40000), QSize(16384, 16384));
    EXPECT_LT(narrow, wide);
    EXPECT_LT(wide, huge);
    // A 4000 px Marker across a 16000 px canvas held 6.2 GB more at its peak over paint: the estimate mustn't fall short.
    EXPECT_GT(huge, std::int64_t(62) * (std::int64_t(1) << 30) / 10);
    EXPECT_LT(stroke_memory::estimateBytes(pencil(40000), QSize(16384, 16384)), huge) << "stamps hold less than mixing";
}

// A stroke that counts its passes over a texture holds that too: two whole numbers a pixel, one for the Marker.
TEST(StrokeMemory, TexturedPassesAreCounted) {
    const auto passesOf = [](ToolType tool) {  // bytes: the 5th Shape's stroke counts them, the 1st's doesn't
        BrushSettings settings = defaultSettings(tool);
        settings.texture = QStringLiteral("Paper Grain");
        settings.edge = kEdgePresets - 1;
        const std::int64_t counting = stroke_memory::estimateBytes(settings, QSize(3000, 3000));
        settings.edge = 0;
        return static_cast<double>(counting - stroke_memory::estimateBytes(settings, QSize(3000, 3000)));
    };
    EXPECT_GT(passesOf(ToolType::Marker), 0.0);
    EXPECT_NEAR(passesOf(ToolType::Brush) / passesOf(ToolType::Marker), 2.0, 1e-4);
    EXPECT_NEAR(passesOf(ToolType::WaterColor) / passesOf(ToolType::Marker), 2.0, 1e-4);
    EXPECT_EQ(passesOf(ToolType::Pencil), 0.0);
}

TEST(StrokeMemory, TheLargestSizeThatFitsIsFound) {
    const QSize canvas(16384, 16384);
    const std::int64_t budget = std::int64_t(4) << 30;
    const int size = stroke_memory::largestSizeWithin(marker(40000), canvas, budget);
    EXPECT_LT(size, 40000);
    EXPECT_LE(stroke_memory::estimateBytes(marker(size), canvas), budget);
    EXPECT_GT(stroke_memory::estimateBytes(marker(size + 1), canvas), budget);
    EXPECT_EQ(stroke_memory::largestSizeWithin(marker(2000), canvas, budget), 2000) << "a stroke that fits keeps its size";
}

// Painting stops at the canvas's edge, so a brush wider than the canvas holds no more for what lies past it.
TEST(StrokeMemory, ABrushWiderThanASmallCanvasFits) {
    constexpr std::int64_t kMiB = std::int64_t(1) << 20;
    const QSize canvas(1000, 1000);
    // `held`: the most each held at its peak there at 4000 px, over paint, in MiB.
    EXPECT_EQ(stroke_memory::largestSizeWithin(marker(40000), canvas, 128 * kMiB), 40000);
    for (const auto& [tool, held] : {std::pair{ToolType::Pencil, 17}, {ToolType::Brush, 23}, {ToolType::Marker, 19}, {ToolType::Smudge, 211}}) {
        BrushSettings widest = defaultSettings(tool);
        widest.size = BrushSettings::kMaxSize;
        EXPECT_GE(stroke_memory::estimateBytes(widest, canvas), held * kMiB) << toolTypeKey(tool).toStdString();
    }
}

TEST(StrokeMemory, FittingStrokeIsUnchanged) {
    QImage unlimited;
    {
        UsableGuard none(-1);
        unlimited = paintedLine(marker(400));
    }
    QStringList messages;
    UsableGuard plenty(std::int64_t(64) << 30);
    EXPECT_EQ(paintedLine(marker(400), &messages), unlimited);
    EXPECT_TRUE(messages.isEmpty());
}

TEST(StrokeMemory, AStrokeTooLargeIsLimitedAndSaysSo) {
    // Room for what the process holds now and a little more: the 3000 px brush is cut down, and the stroke stops once the
    // process holds more than that.
    QStringList messages;
    QImage limited;
    {
        stroke_memory::giveBackFreed();  // as the stroke does before it's limited, so it finds the process holding what this did
        UsableGuard tight(stroke_memory::heldBytes() + stroke_memory::estimateBytes(marker(200), QSize(200, 80)));
        limited = paintedLine(marker(30000), &messages);
    }
    ASSERT_FALSE(messages.isEmpty());
    EXPECT_TRUE(messages.front().startsWith(QStringLiteral("limited 30000 to "))) << messages.front().toStdString();
    EXPECT_NE(limited, paintedLine(marker(30000)));
}

// Options › Performance › Memory: a custom amount is used in place of the machine's, and a lower cgroup limit still wins.
TEST(StrokeMemory, CustomAmountIsUsed) {
    UsableGuard reset(0);
    const std::int64_t automatic = stroke_memory::allowedBytes();
    constexpr std::int64_t kGiB = std::int64_t(1) << 30;
    stroke_memory::setPolicy({kGiB, true});
    EXPECT_EQ(stroke_memory::allowedBytes(), kGiB);
    EXPECT_EQ(stroke_memory::usableBytes(), kGiB - (std::int64_t(256) << 20)) << "less the reserve";
    stroke_memory::setPolicy({3 * kGiB, true});
    EXPECT_LE(stroke_memory::allowedBytes(), 3 * kGiB);
    EXPECT_GE(stroke_memory::allowedBytes(), std::min(3 * kGiB, automatic)) << "only a cgroup's limit is lower";
    stroke_memory::setPolicy({});
    EXPECT_EQ(stroke_memory::allowedBytes(), automatic);
}

// With "Keep brushes within this memory" off, a brush is never limited as it starts, but a stroke that runs out still stops.
TEST(StrokeMemory, UnkeptStrokeStillStops) {
    // Less than any process holds, so the stroke has run out from its first look. One on so small a canvas takes too little itself to
    // be sure of running out of a margin over what the process holds, however wide its brush.
    constexpr std::int64_t kLessThanHeld = 1;
    QStringList messages;
    {
        UsableGuard spent(kLessThanHeld);
        stroke_memory::setPolicy({0, false});
        EXPECT_FALSE(stroke_memory::sizeLimit(marker(30000), QSize(200, 80)));
        paintedLine(marker(30000), &messages);
    }
    EXPECT_FALSE(messages.isEmpty() || messages.front().startsWith(QStringLiteral("limited"))) << messages.join(' ').toStdString();
    EXPECT_TRUE(messages.contains(QStringLiteral("stopped")));
}

TEST(StrokeMemory, BackgroundStopsWhenFull) {
    const auto paint = [](bool fits) {
        TiledImage image(QSize(300, 80));
        RebuiltStroke stroke;
        stroke.paintInBackground({}, {});
        stroke.setMemoryGuard([fits] { return fits; });
        stroke.begin(&image, Qt::black, pencil(200), pen(20, 40.5, 1.0));
        for (int x = 30; x <= 280; x += 10)
            stroke.add(pen(x, 40.5, 1.0));
        stroke.liftInBackground();
        stroke.catchUp();
        const bool ranOut = stroke.ranOutOfMemory();
        stroke.end();
        return std::pair(image.pixel(250, 40)[3], ranOut);
    };
    EXPECT_GT(paint(true).first, 0);
    EXPECT_FALSE(paint(true).second);
    EXPECT_EQ(paint(false).first, 0) << "only the stroke's start is laid";
    EXPECT_TRUE(paint(false).second);
}

// The Brush's soft Shapes add their outline up along the path, and a tile whose shape is all 1 shares one read-only array of
// ones, which no dab may write again. A dab coming back over such a tile wrote its 1 again, and the stroke crashed where a tile
// fills inside the stroke while the grid's points are a pixel apart: a straight line on the 1st Shape from 300 px, the 2nd from 150 px
// and the 3rd from 100 px, each up to 500 px, and a loop back over itself on the 3rd from 110 px.
TEST(RebuiltStroke, SoftShapesPaintOnFull) {
    const auto alphaAfter = [](int edge, double sizePx, const std::vector<QPointF>& path, QPoint at) {
        TiledImage image(QSize(900, 500));
        BrushSettings brush = defaultSettings(ToolType::Brush);
        brush.edge = edge;
        brush.size = static_cast<int>(sizePx * 10.0);
        RebuiltStroke stroke;
        stroke.begin(&image, Qt::black, brush, pen(path.front().x(), path.front().y(), 1.0));
        for (std::size_t i = 1; i < path.size(); ++i)
            stroke.add(pen(path[i].x(), path[i].y(), 1.0));
        stroke.end();
        return image.pixel(at.x(), at.y())[3];
    };
    std::vector<QPointF> line;
    for (int x = 150; x <= 750; x += 10)
        line.emplace_back(x, 250.0);
    std::vector<QPointF> loop;  // a turn and a quarter round (450, 250), back over where it began
    const double turn = 2.0 * std::acos(-1.0);
    for (int k = 0; k <= 100; ++k)
        loop.emplace_back(450.0 + 120.0 * std::cos(1.25 * turn * k / 100.0), 250.0 + 120.0 * std::sin(1.25 * turn * k / 100.0));
    EXPECT_GT(alphaAfter(0, 400.0, line, {450, 250}), kChannelOne / 2) << "the 1st Shape, a line at 400 px";
    EXPECT_GT(alphaAfter(1, 250.0, line, {450, 250}), kChannelOne / 2) << "the 2nd Shape, a line at 250 px";
    EXPECT_GT(alphaAfter(2, 200.0, line, {450, 250}), kChannelOne / 2) << "the 3rd Shape, a line at 200 px";
    EXPECT_GT(alphaAfter(2, 120.0, loop, {570, 250}), kChannelOne / 2) << "the 3rd Shape, a loop at 120 px";
}

// The Pixel Art Pen: a hard disc.
namespace {

BrushSettings pixelArt(int size) {
    BrushSettings settings = defaultSettings(ToolType::PixelArtPen);
    settings.size = size;
    return settings;
}

// Along y = 40.5 from x = 20 to 180, with a light touch, which the pen doesn't read.
void drawPixelArt(Document& doc, const BrushSettings& settings, const QColor& colour) {
    StrokeController stroke(&doc);
    ASSERT_TRUE(stroke.begin(pen(20, 40.5, 0.3), colour, settings));
    for (int x = 30; x <= 180; x += 10)
        stroke.add(pen(x, 40.5, 0.3));
    stroke.finish();
}

}

TEST(PixelArtPen, IsAHardDiscWithNothingInBetween) {
    Document doc(QSize(200, 80), Qt::white);
    drawPixelArt(doc, pixelArt(50), Qt::black);
    for (int y = 0; y < 80; ++y)
        for (int x = 0; x < 200; ++x) {
            const int alpha = alphaAt(doc, x, y);
            ASSERT_TRUE(alpha == 0 || alpha == kChannelOne) << x << ", " << y << ": " << alpha;
        }
    EXPECT_EQ(widthAt(doc, 100), 5) << "the pixels whose centres are within 2.5 px of the line";
}

TEST(PixelArtPen, TheFinestPenMarksThePixelUnderIt) {
    Document doc(QSize(200, 80), Qt::white);
    drawPixelArt(doc, pixelArt(1), Qt::black);  // 0.1 px
    for (int x = 20; x <= 180; ++x) {
        EXPECT_EQ(alphaAt(doc, x, 40), kChannelOne) << x;
        EXPECT_EQ(alphaAt(doc, x, 39), 0) << x;
        EXPECT_EQ(alphaAt(doc, x, 41), 0) << x;
    }
}

TEST(PixelArtPen, OpacityAndTheColoursAlphaBothCount) {
    const auto alphaWith = [](int opacity, int colourAlpha) {
        Document doc(QSize(200, 80), Qt::white);
        BrushSettings settings = pixelArt(50);
        settings.opacity = opacity;
        QColor colour(Qt::black);
        colour.setAlpha(colourAlpha);
        drawPixelArt(doc, settings, colour);
        return alphaAt(doc, 100, 40);
    };
    EXPECT_EQ(alphaWith(255, 255), kChannelOne);
    EXPECT_NEAR(alphaWith(128, 255), 128 * 257, 1) << "Opacity";
    EXPECT_NEAR(alphaWith(255, 128), 128 * 257, 1) << "the colour's alpha";
    EXPECT_NEAR(alphaWith(128, 128), kChannelOne * (128.0 / 255.0) * (128.0 / 255.0), 1) << "both";
}

TEST(PixelArtPen, ATransparentColourErases) {
    Document doc(QSize(200, 80), Qt::white);
    doc.paintTarget(doc.currentLayerId()).value()->fill(Qt::black);
    drawPixelArt(doc, pixelArt(50), Qt::transparent);
    EXPECT_EQ(alphaAt(doc, 100, 40), 0);
    EXPECT_EQ(alphaAt(doc, 100, 10), kChannelOne);
}

// The Pixel Art Pen with its size pressure on: whole-pixel widths.
namespace {

BrushSettings pixelArtOnPressure(int size, int minSize = 0) {
    BrushSettings settings = pixelArt(size);
    settings.pressureSize = true;
    settings.minSize = minSize;
    return settings;
}

// Along y = 40.5 from x = 20 to 180, at one pressure, or rising from `pressure` to `to`.
void drawPixelArtAt(Document& doc, const BrushSettings& settings, double pressure, std::optional<double> to = {}, int stabilizer = 0) {
    StrokeController stroke(&doc);
    ASSERT_TRUE(stroke.begin(pen(20, 40.5, pressure), Qt::black, settings, stabilizer));
    for (int x = 30; x <= 180; x += 10)
        stroke.add(pen(x, 40.5, to ? pressure + (*to - pressure) * (x - 20) / 160.0 : pressure));
    stroke.finish();
}

int paintedPixels(const Document& doc) {
    int painted = 0;
    for (int y = 0; y < doc.size().height(); ++y)
        for (int x = 0; x < doc.size().width(); ++x)
            painted += alphaAt(doc, x, y) > 0 ? 1 : 0;
    return painted;
}

// A tap, at (100.5, 40.5) unless said: the press, and the lift where it pressed.
int tapPixels(const BrushSettings& settings, double pressure, int stabilizer = 0, QPointF at = {100.5, 40.5}) {
    Document doc(QSize(200, 80), Qt::white);
    StrokeController stroke(&doc);
    EXPECT_TRUE(stroke.begin(pen(at.x(), at.y(), pressure), Qt::black, settings, stabilizer));
    stroke.finish();
    return paintedPixels(doc);
}

}

// The size times pressure, at the pen's exact place: along pixel middles it widens on both sides at once, so it's odd until full pressure.
TEST(PixelArtPen, WidthGrowsOnBothSides) {
    const auto width = [](int size, double pressure) {
        Document doc(QSize(200, 80), Qt::white);
        drawPixelArtAt(doc, pixelArtOnPressure(size), pressure);
        const int wide = widthAt(doc, 100);
        if (pressure < 1.0) {
            for (int out = 0; out <= wide / 2; ++out) {
                EXPECT_GT(alphaAt(doc, 100, 40 - out), 0) << size << " at " << pressure << ", " << out << " above";
                EXPECT_GT(alphaAt(doc, 100, 40 + out), 0) << size << " at " << pressure << ", " << out << " below";
            }
        }
        return wide;
    };
    EXPECT_EQ(width(30, 0.2), 1) << "3 px: 0.6";
    EXPECT_EQ(width(30, 0.6), 1) << "3 px: 1.8";
    EXPECT_EQ(width(30, 0.9), 3) << "3 px: 2.7";
    EXPECT_EQ(width(80, 0.07), 1) << "8 px: 0.56";
    EXPECT_EQ(width(80, 0.3), 3) << "8 px: 2.4";
    EXPECT_EQ(width(80, 0.6), 5) << "8 px: 4.8";
    EXPECT_EQ(width(80, 0.9), 7) << "8 px: 7.2";
    EXPECT_EQ(width(80, 1.0), 8) << "8 px, full";
    EXPECT_EQ(width(200, 0.52), 11) << "20 px: 10.4";
    EXPECT_EQ(width(200, 1.0), 20) << "20 px, full";
}

TEST(PixelArtPen, LightTouchKeepsOnePixel) {
    for (const auto& [size, pressure] : {std::pair{80, 0.06}, std::pair{200, 0.01}, std::pair{10, 0.45}}) {
        Document doc(QSize(200, 80), Qt::white);
        drawPixelArtAt(doc, pixelArtOnPressure(size), pressure);
        for (int x = 20; x <= 180; ++x)
            EXPECT_EQ(widthAt(doc, x), 1) << size << " at " << pressure << ", x " << x;
    }
    Document doc(QSize(200, 80), Qt::white);
    drawPixelArtAt(doc, pixelArtOnPressure(80), 0.0);
    EXPECT_EQ(paintedPixels(doc), 0) << "a pen that doesn't press";
}

TEST(PixelArtPen, MinSizeKeepsAWidth) {
    Document doc(QSize(200, 80), Qt::white);
    drawPixelArtAt(doc, pixelArtOnPressure(200, 50), 0.04);
    EXPECT_EQ(widthAt(doc, 100), 11) << "20 px at Min Size 50: 10.4 px at the lightest touch";
}

TEST(PixelArtPen, SizeSensitivityApplies) {
    BrushSettings settings = pixelArtOnPressure(80);
    settings.sensitivitySize = 200;  // a gain of 2: full from half pressure
    Document doc(QSize(200, 80), Qt::white);
    drawPixelArtAt(doc, settings, 0.5);
    EXPECT_EQ(widthAt(doc, 100), 8);
}

// Every pixel is untouched or the Opacity, at every width along a ramp.
TEST(PixelArtPen, EdgesStayHardWithPressure) {
    BrushSettings settings = pixelArtOnPressure(200);
    settings.opacity = 128;
    Document doc(QSize(200, 80), Qt::white);
    drawPixelArtAt(doc, settings, 0.0, 1.0);
    const int opacity = alphaAt(doc, 170, 40);
    EXPECT_NEAR(opacity, 128 * 257, 1);
    for (int y = 0; y < 80; ++y)
        for (int x = 0; x < 200; ++x) {
            const int alpha = alphaAt(doc, x, y);
            ASSERT_TRUE(alpha == 0 || alpha == opacity) << x << ", " << y << ": " << alpha;
        }
    EXPECT_LT(widthAt(doc, 40), widthAt(doc, 100)) << "it widens along the ramp";
    EXPECT_LT(widthAt(doc, 100), widthAt(doc, 170));
}

// A tap is the regular tip at the width it pressed: 8 px at 0.6 is the 5 px disc, at full the 8 px one on pixel corners.
TEST(PixelArtPen, TapsAreRegularTips) {
    const BrushSettings settings = pixelArtOnPressure(80);
    EXPECT_EQ(tapPixels(settings, 0.0), 0);
    EXPECT_EQ(tapPixels(settings, 0.02), 1);
    EXPECT_EQ(tapPixels(settings, 0.1), 1);
    EXPECT_EQ(tapPixels(settings, 0.3), 4) << "2 px: 2 x 2";
    EXPECT_EQ(tapPixels(settings, 0.6), 21);
    EXPECT_EQ(tapPixels(settings, 1.0), 52) << "8 x 8 with its corners cut";
}

// The Stabilizer smooths a line's width with its place, so it widens from a fine start, but a tap keeps the width it pressed.
TEST(PixelArtPen, StabilizerSmoothsTheWidth) {
    constexpr int kStabilizer = 3;
    EXPECT_EQ(tapPixels(pixelArtOnPressure(80), 1.0, kStabilizer), 52);
    EXPECT_EQ(tapPixels(pixelArtOnPressure(80), 0.6, kStabilizer), 21);
    Document doc(QSize(200, 80), Qt::white);
    drawPixelArtAt(doc, pixelArtOnPressure(80), 0.6, {}, kStabilizer);
    EXPECT_LT(widthAt(doc, 22), 5);
    EXPECT_EQ(widthAt(doc, 100), 5);
    EXPECT_LT(widthAt(doc, 178), 5);
}

// The tip at each width is the same whole pixels wherever in a pixel the pen is: on its corner, or anywhere inside it.
TEST(PixelArtPen, TipIsTheSameOffTheGrid) {
    for (const QPointF at : {QPointF(100.0, 40.0), QPointF(100.3, 40.8), QPointF(100.99, 40.01)}) {
        EXPECT_EQ(tapPixels(pixelArtOnPressure(30), 1.0, 0, at), 9) << at.x() << ", " << at.y() << ": 3 x 3";
        EXPECT_EQ(tapPixels(pixelArtOnPressure(80), 0.6, 0, at), 21) << at.x() << ", " << at.y();
        EXPECT_EQ(tapPixels(pixelArtOnPressure(80), 1.0, 0, at), 52) << at.x() << ", " << at.y();
    }
    for (const double y : {40.0, 40.3, 40.9}) {
        Document doc(QSize(200, 80), Qt::white);
        StrokeController stroke(&doc);
        ASSERT_TRUE(stroke.begin(pen(20, y, 1.0), Qt::black, pixelArtOnPressure(80)));
        stroke.add(pen(180, y, 1.0));
        stroke.finish();
        EXPECT_EQ(widthAt(doc, 100), 8) << "along y " << y;
    }
}

// A mouse has no pressure: it draws the full size, at any Stabilizer level.
TEST(PixelArtPen, AMouseDrawsTheFullSize) {
    Document doc(QSize(200, 80), Qt::white);
    StrokeController stroke(&doc);
    const auto mouse = [](double x) {
        InputSample sample = pen(x, 40.5, 0.5);
        sample.kind = PointerKind::Mouse;
        return sample;
    };
    constexpr int kStabilizer = 3;
    ASSERT_TRUE(stroke.begin(mouse(20), Qt::black, pixelArtOnPressure(80), kStabilizer));
    for (int x = 30; x <= 180; x += 10)
        stroke.add(mouse(x));
    stroke.finish();
    EXPECT_EQ(widthAt(doc, 22), 8);
    EXPECT_EQ(widthAt(doc, 100), 8);
}

TEST(PixelArtPen, SizePressureStartsOff) {
    EXPECT_FALSE(defaultSettings(ToolType::PixelArtPen).pressureSize);
}

// With its size pressure off the pen reads no pressure: a light touch lays what a full one does, to the bit, at the size in whole
// pixels on the same tip as with it on.
TEST(PixelArtPen, PressureOffIgnoresPressure) {
    Document light(QSize(200, 80), Qt::white), full(QSize(200, 80), Qt::white);
    drawPixelArtAt(light, pixelArt(80), 0.06);
    drawPixelArtAt(full, pixelArt(80), 1.0);
    EXPECT_EQ(paintedPixels(light), paintedPixels(full));
    EXPECT_GT(paintedPixels(light), 0);
    for (int y = 0; y < 80; ++y)
        for (int x = 0; x < 200; ++x)
            ASSERT_EQ(alphaAt(light, x, y), alphaAt(full, x, y)) << x << ", " << y;
    EXPECT_EQ(tapPixels(pixelArt(80), 0.1), tapPixels(pixelArt(80), 1.0));
    EXPECT_EQ(widthAt(light, 100), 8) << "8 px is 8 pixels across, not 9";
    EXPECT_EQ(tapPixels(pixelArt(80), 0.1), 52);
    EXPECT_EQ(tapPixels(pixelArt(200), 0.1, 0, {100.0, 40.0}), 316) << "20 px, the pen on a pixel's corner";
}

// A texture's grain.
namespace {

QImage greyPicture(int width, int height, int level) {
    QImage picture(width, height, QImage::Format_Grayscale8);
    picture.fill(QColor(level, level, level));
    return picture;
}

}

// Light is where paint goes, as the reference reads a paper; inverted, dark is. The tests below build their papers inverted,
// dark where paint goes.
TEST(PaperGrain, LightTakesPaint) {
    EXPECT_FLOAT_EQ(PaperGrain(greyPicture(4, 4, 255), 1.0, 1.0, false).shareAt(10, 10), 1.0f) << "white: all of the stroke";
    EXPECT_FLOAT_EQ(PaperGrain(greyPicture(4, 4, 0), 1.0, 1.0, false).shareAt(10, 10), 0.0f) << "black: none";
    EXPECT_FLOAT_EQ(PaperGrain(greyPicture(4, 4, 0), 1.0, 0.5, false).shareAt(10, 10), std::pow(0.5f, 1.2f))
        << "half the Intensity, to the fit's power";
    EXPECT_FLOAT_EQ(PaperGrain(greyPicture(4, 4, 0), 1.0, 1.0, true).shareAt(10, 10), 1.0f) << "inverted";
}

TEST(PaperGrain, Scale100IsOneToOne) {
    QImage picture = greyPicture(8, 8, 255);
    picture.setPixel(3, 5, qRgb(0, 0, 0));
    const PaperGrain grain(picture, 1.0, 1.0, true);
    EXPECT_FLOAT_EQ(grain.shareAt(3, 5), 1.0f) << "read whole, not blended with its neighbours";
    EXPECT_FLOAT_EQ(grain.shareAt(4, 5), 0.0f);
    EXPECT_FLOAT_EQ(grain.shareAt(11, 13), 1.0f) << "the paper repeats from the canvas's top left";
}

TEST(PaperGrain, RepeatsAcrossTheCanvasAtItsScale) {
    QImage picture = greyPicture(8, 8, 255);
    picture.setPixel(3, 5, qRgb(0, 0, 0));
    const PaperGrain grain(picture, 2.0, 1.0, true);  // each picture pixel two canvas pixels across
    for (const auto& [x, y] : {std::pair{6, 10}, std::pair{20, 30}, std::pair{-9, -7}})
        EXPECT_FLOAT_EQ(grain.shareAt(x, y), grain.shareAt(x + 16, y + 32)) << x << ", " << y;
    EXPECT_GT(grain.shareAt(6, 10), 0.5f) << "the dark pixel, scaled";
    EXPECT_EQ(grain.shareAt(0, 0), 0.0f);
}

// Under Scale 100 % each canvas pixel reads the mean of the picture it covers, so no single dark pixel leaves a bare one.
TEST(PaperGrain, ShrunkPictureIsAveraged) {
    QImage picture = greyPicture(8, 8, 255);
    picture.setPixel(4, 4, qRgb(0, 0, 0));  // one black pixel of the 4 × 4 the canvas pixel 1, 1 covers
    const PaperGrain grain(picture, 0.25, 1.0, false);
    EXPECT_NEAR(grain.shareAt(1, 1), std::pow(15.0 / 16.0, 1.2), 0.002) << "15 of its 16 white, to a grey level";
    EXPECT_FLOAT_EQ(grain.shareAt(0, 0), 1.0f);
}

// It repeats every whole number of canvas pixels, its scaled side rounded down, as the reference's does.
TEST(PaperGrain, ShrunkRepeatsWholePixels) {
    for (const auto& [side, scale, repeats] : {std::tuple{10, 0.26, 2}, std::tuple{100, 0.29, 29}, std::tuple{64, 0.7, 44}}) {
        QImage picture = greyPicture(side, side, 255);
        for (int y = 0; y < side; ++y)
            for (int x = 0; x < side; ++x) {  // a slope, so no shorter repeat fits
                const int grey = (x + y) * 255 / (2 * side);
                picture.setPixel(x, y, qRgb(grey, grey, grey));
            }
        const PaperGrain grain(picture, scale, 1.0, false);
        for (int i = 0; i < repeats; ++i) {
            EXPECT_EQ(grain.shareAt(i, 1), grain.shareAt(i + 3 * repeats, 1 - repeats)) << side << " px at " << scale << ", " << i;
            if (i > 0) {
                EXPECT_GT(grain.shareAt(i, 1), grain.shareAt(i - 1, 1)) << side << " px at " << scale << ", " << i;
            }
        }
    }
}

TEST(StrokeMerge, GrainThinsFullCoat) {
    DensityTile density;
    density.value[0] = 12.0f;  // past full, in one pass: its passes counted, one
    density.shape[0] = 1.0f;
    density.passes.assign(Tile::kSize * Tile::kSize, 0.0f);
    density.passes[0] = 1.0f;
    StrokePaint paint;
    paint.countsPasses = true;
    paint.grain = std::make_shared<const PaperGrain>(greyPicture(4, 4, 255), 1.0, 0.25, true);
    const double share = std::pow(0.75, 1.2);
    const double full = 1.0 - std::exp(-8.0 * share);  // one pass's full coat holds a density of 8 against the paper
    Tile tile;
    mergeDensityTile(density, paint, tile, nullptr, TileCoord{0, 0});
    EXPECT_NEAR(tile.px[3], full * kChannelOne, 2);
    SelectionTile half;
    half.v.fill(static_cast<std::uint16_t>(kChannelOne / 2));
    Tile selected;
    mergeDensityTile(density, paint, selected, &half, TileCoord{0, 0});
    EXPECT_NEAR(selected.px[3], full * 0.5 * kChannelOne, 2) << "both";
}

TEST(PaperGrain, ATilesSharesAreEachPixelsShare) {
    QImage picture(37, 23, QImage::Format_Grayscale8);  // sizes that don't divide a tile
    for (int y = 0; y < picture.height(); ++y)
        for (int x = 0; x < picture.width(); ++x)
            picture.setPixel(x, y, qRgb((x * 37 + y * 91) % 256, 0, 0));
    for (const double scale : {0.1, 0.73, 1.0, 2.0, 5.0})
        for (const bool invert : {false, true}) {
            const PaperGrain grain(picture, scale, 0.6, invert);
            for (const TileCoord coord : {TileCoord{0, 0}, TileCoord{-3, 7}, TileCoord{12, -1}}) {
                std::array<float, Tile::kSize * Tile::kSize> shares;
                grain.sharesOf(coord, shares.data());
                const QPoint origin = coord.pixelRect().topLeft();
                for (int i = 0; i < Tile::kSize * Tile::kSize; ++i)
                    ASSERT_EQ(shares[static_cast<std::size_t>(i)],
                              grain.shareAt(origin.x() + i % Tile::kSize, origin.y() + i / Tile::kSize))
                        << scale << " " << invert << " " << i;
            }
        }
}

// The paper thins a stamp tool's paint: a light coat shows the grain as a share of itself, a full one keeps the darkest pits.
TEST(StrokeMerge, AStampToolsPaintIsThinnedByThePaper) {
    DensityTile density;
    density.shape[0] = 1.0f;
    const auto alphaWith = [&](float value, int grey) {
        density.value[0] = value;
        StrokePaint paint;
        paint.grain = std::make_shared<const PaperGrain>(greyPicture(4, 4, grey), 1.0, 1.0, true);
        Tile tile;
        mergeDensityTile(density, paint, tile, nullptr, TileCoord{0, 0});
        return tile.px[3] / double(kChannelOne);
    };
    const double light = 1.0 - std::exp(-0.1);  // a coat of density 0.1, as the merge reads it at full Sharpness
    EXPECT_NEAR(alphaWith(0.1f, 0), light, 2e-4) << "black: all of it";
    EXPECT_NEAR(alphaWith(0.1f, 128), 1.0 - std::exp(-0.1 * std::pow(127.0 / 255.0, 1.2)), 2e-4) << "half grey: thinned";
    EXPECT_NEAR(alphaWith(8.0f, 230), 1.0 - std::exp(-8.0 * std::pow(25.0 / 255.0, 1.2)), 2e-4) << "a full coat keeps a light pit open";
    EXPECT_NEAR(alphaWith(20.0f, 230), 1.0 - std::exp(-20.0 * std::pow(25.0 / 255.0, 1.2)), 2e-4) << "more paint fills it further";
    EXPECT_EQ(alphaWith(20.0f, 255), 0.0) << "white: none";
}

// Past the coat's full density the paper's thinned coat goes on building with the density summed, at most kPaperFullDensity more a pass
// after the first where the stroke counts its passes, and never past the coat itself.
TEST(StrokeMerge, PaperCoatBuildsPastFull) {
    const QImage grey = greyPicture(4, 4, 128);
    const double share = std::pow(127.0 / 255.0, 1.2);
    const auto alphaWith = [&](float value, float passes, bool counts, float opacity = 1.0f) {
        DensityTile density;
        density.shape[0] = 1.0f;
        density.value[0] = value;
        if (passes > 0.0f) {
            density.passes.assign(Tile::kSize * Tile::kSize, 0.0f);
            density.passes[0] = passes;
        }
        StrokePaint paint;
        paint.opacity = opacity;
        paint.countsPasses = counts;
        paint.grain = std::make_shared<const PaperGrain>(grey, 1.0, 1.0, true);
        Tile tile;
        mergeDensityTile(density, paint, tile, nullptr, TileCoord{0, 0});
        return tile.px[3] / double(kChannelOne);
    };
    const auto through = [&](double coat) { return 1.0 - std::exp(-coat * share); };
    EXPECT_NEAR(alphaWith(30.0f, 0.0f, false), through(30.0), 2e-4) << "uncounted: by the density alone";
    EXPECT_NEAR(alphaWith(30.0f, 1.0f, true), through(8.0), 2e-4) << "one pass: as it was";
    EXPECT_NEAR(alphaWith(30.0f, 2.0f, true), through(16.0), 2e-4) << "two passes: one more full coat";
    EXPECT_NEAR(alphaWith(12.0f, 2.0f, true), through(12.0), 2e-4) << "the density summed, short of that";
    EXPECT_NEAR(alphaWith(30.0f, 0.0f, true), through(8.0), 2e-4) << "counted, none yet: one pass";
    EXPECT_LE(alphaWith(100.0f, 0.0f, false, 0.5f), 0.5 + 1e-4) << "never past the stroke's opacity";
}

// A pixel stops taking stamps only once more would show nothing: where isFullThroughPaper first says so, for shares from a black spot's to
// the paper's highest tops, the merge lays the same as with a hundred times the paint, at a full coat and at thinner ones.
TEST(StrokeMerge, FullGrainsTakeNoMore) {
    constexpr float kFarMore = 100.0f;
    DensityTile density;
    density.shape[0] = 1.0f;
    density.passes.assign(Tile::kSize * Tile::kSize, 0.0f);
    for (const int grey : {255, 250, 230, 200, 128, 0})
        for (const int opacity : {255, 128, 26}) {  // the panel's steps, each a whole number of 16-bit levels
            StrokePaint paint;
            paint.opacity = static_cast<float>(opacity) / 255.0f;
            paint.countsPasses = true;
            paint.leastShare = blotLeastShare(ToolType::Pencil, 14.4);
            paint.grain = std::make_shared<const PaperGrain>(greyPicture(4, 4, grey), 1.0, 1.0, true);
            const auto laid = [&](float passes) {
                density.passes[0] = passes;
                density.value[0] = passes * kPaperFullDensity;
                Tile tile;
                mergeDensityTile(density, paint, tile, nullptr, TileCoord{0, 0});
                return tile.px[3];
            };
            const float share = shareThroughPaper(paint.grain->shareAt(0, 0), paint.leastShare);
            float passes = kPaperFullCoats / share;
            while (!isFullThroughPaper(passes * kPaperFullDensity, passes, share))
                passes = std::nextafter(passes, std::numeric_limits<float>::infinity());
            EXPECT_EQ(laid(passes), laid(passes * kFarMore)) << "grey " << grey << ", opacity " << opacity;
            EXPECT_LT(laid(passes / 2.0f), laid(passes)) << "grey " << grey << ", opacity " << opacity << ": and not long before";
        }
}

// The least share is one over the brush's size, down to 5 px; smaller brushes take that one's, so a texture isn't washed out.
TEST(StrokeMerge, SmallBrushesShareOneFloor) {
    EXPECT_FLOAT_EQ(blotLeastShare(ToolType::Pencil, 10.0), 2.0f * blotLeastShare(ToolType::Pencil, 20.0));
    EXPECT_GT(blotLeastShare(ToolType::Pencil, 5.0), blotLeastShare(ToolType::Pencil, 5.1));
    for (const double size : {0.1, 1.0, 4.9})
        EXPECT_EQ(blotLeastShare(ToolType::Pencil, size), blotLeastShare(ToolType::Pencil, 5.0)) << size << " px";
}

// Only the dark grains take more than their own share, and none does without both pictures (the least share 0).
TEST(StrokeMerge, LighterGrainsKeepTheirShare) {
    constexpr int kShares = 1 << 16;
    const float least = blotLeastShare(ToolType::Pencil, 14.4);
    float before = 0.0f;
    for (int i = 0; i <= kShares; ++i) {
        const float share = static_cast<float>(i) / kShares, through = shareThroughPaper(share, least);
        ASSERT_EQ(shareThroughPaper(share, 0.0f), share);
        ASSERT_GE(through, std::max(least, before)) << share << ": a lighter grain never takes less";
        if (share > 4.0f * least) {
            ASSERT_EQ(through, share);
        }
        before = through;
    }
}

// A soft Shape's coat is laid through the paper's tops: where its outline is whole the paper shows as a share of the paint,
// and as the outline fades only the paper's higher tops take any.
TEST(StrokeMerge, ASoftEdgeBreaksIntoThePapersTops) {
    DensityTile density;
    density.value[0] = 20.0f;  // past full
    const auto alphaWith = [&](float outline, int grey) {
        density.shape[0] = outline;
        StrokePaint paint;
        paint.softEdge = 1.0f;
        paint.grain = std::make_shared<const PaperGrain>(greyPicture(4, 4, grey), 1.0, 1.0, true);
        Tile tile;
        mergeDensityTile(density, paint, tile, nullptr, TileCoord{0, 0});
        return tile.px[3] / double(kChannelOne);
    };
    EXPECT_NEAR(alphaWith(1.0f, 0), 1.0, 2e-4) << "black, a whole outline: all of it";
    const double share = std::pow(127.0 / 255.0, 1.2);
    EXPECT_NEAR(alphaWith(1.0f, 128), std::pow(share, 0.6), 2e-4) << "half grey, a whole outline: the paper's share of the coat";
    EXPECT_LT(alphaWith(0.9f, 128), alphaWith(1.0f, 128) * 0.9) << "a fading outline takes less than its own share";
    EXPECT_EQ(alphaWith(0.5f, 128), 0.0) << "half grey isn't high enough for a faint rim";
    EXPECT_GT(alphaWith(0.5f, 0), 0.0) << "the paper's highest tops still take it";
    EXPECT_EQ(alphaWith(1.0f, 255), 0.0) << "white: none";
}

// A hard Shape's edge breaks into the paper's tops too: inside the outline the coat is thinned as ever; on its edge, a pixel
// low on the paper loses it, one on its tops keeps it.
TEST(StrokeMerge, AHardEdgeBreaksIntoThePapersTopsToo) {
    DensityTile density;
    const auto alphaWith = [&](float outline, int grey, bool hard) {
        density.value[0] = 20.0f * outline;
        density.shape[0] = outline;
        StrokePaint paint;
        paint.hardEdge = hard;
        paint.grain = std::make_shared<const PaperGrain>(greyPicture(4, 4, grey), 1.0, 1.0, true);
        Tile tile;
        mergeDensityTile(density, paint, tile, nullptr, TileCoord{0, 0});
        return tile.px[3] / double(kChannelOne);
    };
    EXPECT_EQ(alphaWith(1.0f, 128, true), alphaWith(1.0f, 128, false)) << "inside the outline, the thinning alone";
    EXPECT_EQ(alphaWith(0.5f, 200, true), 0.0) << "a light grey, low on the paper, on the edge: none";
    EXPECT_GT(alphaWith(0.5f, 200, false), 0.0) << "as the thinning alone would leave some";
    EXPECT_NEAR(alphaWith(0.5f, 0, true), alphaWith(0.5f, 0, false), 2e-4) << "the paper's top keeps all of it";
}

// A firmer soft Shape goes its share of the way from a hard edge's thinning to the softest's tops.
TEST(StrokeMerge, FirmerShapeIsBetween) {
    DensityTile density;
    density.value[0] = 20.0f * 0.8f;
    density.shape[0] = 0.8f;
    const auto alphaWith = [&](float softness) {
        StrokePaint paint;
        paint.softEdge = softness;
        paint.grain = std::make_shared<const PaperGrain>(greyPicture(4, 4, 60), 1.0, 1.0, true);
        Tile tile;
        mergeDensityTile(density, paint, tile, nullptr, TileCoord{0, 0});
        return double(tile.px[3]);
    };
    const double hard = alphaWith(0.0f), softest = alphaWith(1.0f);
    EXPECT_GT(std::abs(hard - softest), 1000.0) << "the two rules differ here";
    EXPECT_NEAR(alphaWith(0.25f), hard + (softest - hard) * 0.25, 2.0);
}

// Below the soft bar a firmer soft Shape's hard part fades out too, so the paper's low places on a faint rim get nothing: no haze is
// left past its clumps.
TEST(StrokeMerge, FirmerShapeHasNoHaze) {
    DensityTile density;
    density.value[0] = 20.0f * 0.2f;
    density.shape[0] = 0.2f;  // a faint rim: its bar is whole
    StrokePaint paint;
    paint.softEdge = 0.5f;
    paint.grain = std::make_shared<const PaperGrain>(greyPicture(4, 4, 220), 1.0, 1.0, true);  // a low place: well under the bar
    Tile tile;
    mergeDensityTile(density, paint, tile, nullptr, TileCoord{0, 0});
    EXPECT_EQ(tile.px[3], 0);
}

// At Intensity 0 the paper has no depth: a soft edge is laid as without a texture, its faintest rim and all.
TEST(StrokeMerge, FlatPaperKeepsSoftEdge) {
    for (const float outline : {1.0f, 0.6f, 0.2f, 0.02f}) {
        DensityTile density;
        density.value[0] = 20.0f * outline;
        density.shape[0] = outline;
        StrokePaint plain;
        Tile without;
        mergeDensityTile(density, plain, without, nullptr, TileCoord{0, 0});
        StrokePaint paint;
        paint.softEdge = 1.0f;
        paint.grain = std::make_shared<const PaperGrain>(greyPicture(4, 4, 200), 1.0, 0.0, true);
        Tile with;
        mergeDensityTile(density, paint, with, nullptr, TileCoord{0, 0});
        EXPECT_GT(without.px[3], 0) << outline;
        EXPECT_EQ(with.px[3], without.px[3]) << outline;
    }
}

// A mixing tool's painted tile is thinned by the paper as a stamp tool's coat is, its coverage read from how far its alpha went toward
// whole; where the alpha can't say, over paint already whole, it goes the paper's share of its way.
TEST(StrokeMerge, MixingTileTakesGrain) {
    const double share = std::pow(0.75, 1.2);  // a paper that lets 0.75^1.2 of a coat through
    const auto laid = [](Channel beforeAlpha, Channel paintedAlpha, bool thinsCoat = true, bool beforeTile = true) {
        auto painted = std::make_shared<Tile>();
        auto before = beforeTile ? std::make_shared<Tile>() : nullptr;
        for (std::size_t i = 0; i < Tile::kValues; i += 4) {
            painted->px[i + 3] = paintedAlpha;
            if (before)
                before->px[i + 3] = beforeAlpha;
        }
        StrokePaint paint;
        paint.grain = std::make_shared<const PaperGrain>(greyPicture(4, 4, 255), 1.0, 0.25, true);
        paint.thinsCoat = thinsCoat;
        std::vector<TileMergeJob> jobs{{TileCoord{0, 0}, nullptr, nullptr, before, nullptr, painted, nullptr}};
        mergeTiles(jobs, paint);
        EXPECT_NE(jobs.front().fresh, painted) << "a copy, the painted tile kept whole for the stroke to pick up from";
        EXPECT_EQ(painted->px[3], paintedAlpha);
        return jobs.front().fresh->px[3] / double(kChannelOne);
    };
    EXPECT_NEAR(laid(0, kChannelOne), 1.0 - std::exp(-8.0 * share), 2e-4) << "a full coat keeps only the darkest pits";
    EXPECT_NEAR(laid(0, kChannelOne / 10), 1.0 - std::pow(0.9, share), 2e-4) << "a light coat shows the grain as a share of itself";
    EXPECT_NEAR(laid(kChannelOne / 2, kChannelOne * 3 / 4), 0.5 + 0.5 * (1.0 - std::pow(0.5, share)), 2e-4) << "over half";
    EXPECT_NEAR(laid(kChannelOne, kChannelOne), 1.0, 2e-4) << "over paint already whole, the alpha stays";
    EXPECT_NEAR(laid(0, kChannelOne, true, false), 1.0 - std::exp(-8.0 * share), 2e-4) << "with no tile before it";
    EXPECT_NEAR(laid(0, kChannelOne, false), share, 2e-4) << "Blur's goes the paper's share of the way";
}

// The Marker's and Water Color's strokes are whole coats through the paper: each pixel's share is a whole coat's, and the painted tile
// goes that times its top, from the one over clear paper to the one over a whole layer by the alpha before.
TEST(StrokeMerge, WholeCoatTakesGrainShare) {
    const double share = std::pow(64.0 / 255.0, 1.2);  // grey 191, inverted: a paper that lets (64/255)^1.2 of a coat through
    const double whole = 1.0 - std::exp(-16.0 * share);
    EXPECT_NEAR(wholeCoatThroughPaper(PaperGrain(greyPicture(4, 4, 191), 1.0, 1.0, true).shareAt(3, 3), 16.0f), whole, 1e-5);
    const auto laid = [](Channel beforeAlpha) {
        auto painted = std::make_shared<Tile>();
        auto before = std::make_shared<Tile>();
        for (std::size_t i = 0; i < Tile::kValues; i += 4) {
            painted->px[i + 3] = static_cast<Channel>(kChannelOne);
            before->px[i + 3] = beforeAlpha;
        }
        StrokePaint paint;
        auto grain = std::make_shared<PaperGrain>(greyPicture(4, 4, 191), 1.0, 1.0, true);
        grain->keepAlso([](float s) { return wholeCoatThroughPaper(s, 16.0f); });
        paint.grain = grain;
        paint.wholeCoatDensity = 16.0f;
        paint.wholeCoatClear = 1.0f;
        paint.wholeCoatOver = 0.8f;
        std::vector<TileMergeJob> jobs{{TileCoord{0, 0}, nullptr, nullptr, before, nullptr, painted, nullptr}};
        mergeTiles(jobs, paint);
        return jobs.front().fresh->px[3] / double(kChannelOne);
    };
    EXPECT_NEAR(laid(0), whole, 2e-4) << "over clear paper";
    const double half = 0.5 + 0.5 * whole * 0.9;  // halfway from clear to whole, the top halfway from 1 to 0.8
    EXPECT_NEAR(laid(kChannelOne / 2), half, 2e-4) << "over half";
}

// A row's ways worked out together are the floats each pixel's gives alone, as the merge shows them and as the Brush picks them up.
TEST(StrokeMerge, WaysTogetherAsAlone) {
    constexpr int kCount = 61;  // px of a row: some whole lots of eight, and some left over
    std::mt19937 random(1);
    const auto share = [&random] { return static_cast<float>(random() % 1001) / 1000.0f; };
    QImage greys = greyPicture(Tile::kSize, 1, 0);
    for (int x = 0; x < Tile::kSize; ++x)
        greys.scanLine(0)[x] = static_cast<uchar>(random() % 256);
    for (const ToolType tool : {ToolType::Brush, ToolType::Marker}) {
        StrokePaint paint;
        const float density = tool == ToolType::Brush ? kPaperFullDensity : 16.0f;
        paint.thinsCoat = tool == ToolType::Brush;
        paint.uncoatedDensity = paint.thinsCoat ? density : 0.0f;
        paint.wholeCoatClear = paint.thinsCoat ? 0.0f : 1.0f;
        paint.wholeCoatOver = paint.thinsCoat ? 0.0f : 0.8f;
        paint.wholeCoatDensity = density;
        const auto grain = std::make_shared<PaperGrain>(greys, 1.0, 1.0, false);
        grain->keepAlso([density](float through) { return wholeCoatThroughPaper(through, density); });
        paint.grain = grain;
        std::array<float, kCount> before, painted, ways;
        for (std::size_t i = 0; i < before.size(); ++i) {
            before[i] = i % 3 == 0 ? 0.0f : i % 3 == 1 ? 1.0f : share();
            painted[i] = i % 5 == 0 ? before[i] : before[i] + (1.0f - before[i]) * share();
        }
        TilePasses passes;
        for (std::size_t i = 0; i < before.size(); ++i) {
            passes.times[i] = 4.0f * share();
            passes.coats[i] = share();
        }
        for (const auto& [again, thin] : {std::pair{false, false}, {true, false}, {true, true}}) {
            passes.again = again;
            passes.thin = thin;
            mixingWaysThroughPaper(paint, TileCoord{0, 0}, 0, before.data(), painted.data(), kCount, ways.data(), &passes);
            for (int x = 0; x < kCount; ++x) {
                const auto i = static_cast<std::size_t>(x);
                const PixelPasses own = again ? PixelPasses{passes.times[i], thin ? passes.coats[i] : 1.0f} : PixelPasses{};
                const float alone = mixingWayThroughPaper(paint, paint.grain->shareAt(x, 0), before[i], painted[i], 1.0f, own);
                EXPECT_EQ(ways[i], alone) << int(tool) << ", " << x << (thin ? ", thin" : again ? ", again" : "");
            }
        }
    }
}

// A pixel gone over n times goes as far as n separate strokes take it: each a coat of coverage c, of which the paper lets `way` through.
TEST(StrokeMerge, WayAfterPassesAsStrokes) {
    StrokePaint paint;
    paint.wholeCoatClear = paint.wholeCoatOver = 0.8f;
    paint.wholeCoatDensity = 6.0f;
    const float share = 0.2f;
    const double way = mixingWayThroughPaper(paint, share, 0.0f, 0.5f, 1.0f);
    for (const float coat : {0.05f, 0.3f, 1.0f})
        for (const float times : {1.0f, 2.0f, 5.0f}) {
            const double covers = 1.0 - std::exp(-double(kPaperFullDensity) * coat);
            const double strokes = 1.0 - std::pow(1.0 - way * covers, times), plain = 1.0 - std::pow(1.0 - covers, times);
            EXPECT_NEAR(mixingWayThroughPaper(paint, share, 0.0f, 0.5f, 1.0f, {times, coat}), strokes / plain, 1e-3)
                << coat << " " << times;
        }
}

// The Brush's way through the paper: where its alpha says how much it coated, that coat thinned; over paint where it
// can't, a full coat thinned as a stamp tool's; and on its edge the paper's tops alone take it.
TEST(StrokeMerge, TheBrushsWayThroughThePaper) {
    StrokePaint paint;
    paint.thinsCoat = true;
    paint.uncoatedDensity = kPaperFullDensity;
    paint.uncoatedTop = 1.0f;
    paint.edgeBarDepth = 1.5f;
    paint.edgeBarWidth = 0.4f;
    const float share = 0.3f;
    EXPECT_NEAR(mixingWayThroughPaper(paint, share, 1.0f, 1.0f, 1.0f), 1.0 - std::exp(-8.0 * share), 1e-5) << "over paint already whole";
    EXPECT_NEAR(mixingWayThroughPaper(paint, share, 0.0f, 0.5f, 1.0f), mixingCoatShareForTesting(0.0f, 0.5f, share), 1e-6)
        << "a coat it can read";
    EXPECT_LT(mixingWayThroughPaper(paint, share, 0.0f, 0.5f, 0.5f), mixingWayThroughPaper(paint, share, 0.0f, 0.5f, 1.0f)) << "its edge";
    EXPECT_EQ(mixingWayThroughPaper(paint, 1.0f, 0.0f, 0.5f, 0.5f), mixingWayThroughPaper(paint, 1.0f, 0.0f, 0.5f, 1.0f))
        << "the tops keep it";
    paint.edgeBarDepth = 0.0f;
    EXPECT_EQ(mixingWayThroughPaper(paint, share, 0.0f, 0.5f, 0.5f), mixingWayThroughPaper(paint, share, 0.0f, 0.5f, 1.0f))
        << "no bar, no edge";
}

// A mixing tool's coat through the paper is worked out by a near log and exponential, within 1e-5 of the formula.
TEST(StrokeMerge, MixingCoatNearFormula) {
    double worst = 0.0;
    for (const int before : {0, 1, 300, 20000, 50000, 65400})
        for (int after = before + 7; after <= kChannelOne; after += 37)
            for (int si = 0; si <= 100; ++si) {
                const float a0 = static_cast<float>(before) * kChannelToFloat, a1 = static_cast<float>(after) * kChannelToFloat,
                            share = static_cast<float>(si) / 100.0f;
                const double c = (double(a1) - a0) / (1.0 - a0);
                const double exact = (1.0 - std::exp(-std::min(-std::log1p(-std::min(c, 1.0 - 1e-300)), 8.0) * share)) / c;
                worst = std::max(worst, std::abs((mixingCoatShareForTesting(a0, a1, share) - exact) * c));
            }
    EXPECT_LT(worst, 1e-5) << "as a share of a pixel";
}

// A mixing tool's painted tile laid back toward the tile before by a selection's share and the grain's gives each channel
// floor(before + (painted - before) · share + 1/2), the four channels at once or one at a time.
TEST(StrokeMerge, TileMovesItsShare) {
    auto painted = std::make_shared<Tile>();
    auto before = std::make_shared<Tile>();
    SelectionTile selection;
    for (std::size_t i = 0; i < Tile::kValues; ++i) {
        painted->px[i] = static_cast<Channel>((i * 7919u + 13u) % 65536u);
        before->px[i] = static_cast<Channel>((i * 104729u + 7u) % 65536u);
    }
    for (std::size_t i = 0; i < selection.v.size(); ++i)
        selection.v[i] = static_cast<std::uint16_t>((i * 2654435761u) % 65536u);
    QImage picture(37, 23, QImage::Format_Grayscale8);
    for (int y = 0; y < picture.height(); ++y)
        for (int x = 0; x < picture.width(); ++x)
            picture.setPixel(x, y, qRgb((x * 37 + y * 91) % 256, 0, 0));
    StrokePaint paint;
    paint.grain = std::make_shared<const PaperGrain>(picture, 0.73, 0.8, true);
    paint.thinsCoat = true;
    std::vector<TileMergeJob> jobs{{TileCoord{2, -1}, nullptr, &selection, before, nullptr, painted, nullptr}};
    mergeTiles(jobs, paint);
    std::array<float, Tile::kSize * Tile::kSize> grain;
    paint.grain->sharesOf(TileCoord{2, -1}, grain.data());
    for (int i = 0; i < Tile::kSize * Tile::kSize; ++i) {
        // How far the tile goes, as the merge works it out.
        const float a0 = before->px[static_cast<std::size_t>(i * 4 + 3)] * kChannelToFloat;
        const float a1 = painted->px[static_cast<std::size_t>(i * 4 + 3)] * kChannelToFloat;
        float paper = grain[static_cast<std::size_t>(i)];
        if (a1 > a0 + 1e-4f && a0 < 0.999f)  // kCoatLeastRise and kCoatWholeAlpha
            paper = mixingCoatShareForTesting(a0, a1, paper);
        const float share = paper * (selection.v[static_cast<std::size_t>(i)] * kChannelToFloat);
        for (int c = 0; c < 4; ++c) {
            const std::size_t at = static_cast<std::size_t>(i * 4 + c);
            const float old = before->px[at];
            ASSERT_EQ(jobs.front().fresh->px[at], static_cast<Channel>(std::floor(old + (painted->px[at] - old) * share + 0.5f)))
                << i << ", " << c;
        }
    }
}

// A form's picture as a stamp's outline.
TEST(StampForm, IsCentredDarkness) {
    QImage picture = greyPicture(10, 10, 255);
    for (int y = 0; y < 5; ++y)
        for (int x = 0; x < 5; ++x)
            picture.setPixel(x, y, qRgb(0, 0, 0));  // its top left quarter dark
    const StampForm form(picture, 1.0, 1.0, false);
    EXPECT_FLOAT_EQ(form.at(-5.0f, -5.0f, 10.0f), 1.0f) << "the top left, the picture 20 px across";
    EXPECT_FLOAT_EQ(form.at(5.0f, 5.0f, 10.0f), 0.0f) << "the bottom right";
    EXPECT_FLOAT_EQ(form.at(-11.0f, 0.0f, 10.0f), 0.0f) << "past its edge";
    EXPECT_FLOAT_EQ(StampForm(picture, 1.0, 1.0, true).at(5.0f, 5.0f, 10.0f), 1.0f) << "inverted";
    EXPECT_FLOAT_EQ(StampForm(picture, 2.0, 1.0, false).at(-15.0f, -15.0f, 10.0f), 1.0f) << "at Scale 200 % it's 40 px across";
    EXPECT_GE(form.reachFor(10.0f), std::hypot(10.0f, 10.0f)) << "its corners";
}

namespace {

// The Pencil's 1st Shape with a form, at 30 px, along y = 40.5, from the built-in pictures.
TiledImage formedPencil(const QString& form, int strength) {
    static QTemporaryDir folder;
    static const BrushResourceLibrary library(folder.path());
    RebuiltStroke::setResources(&library);
    Document doc(QSize(200, 80), Qt::white);
    BrushSettings settings = defaultSettings(ToolType::Pencil);
    settings.size = 300;
    settings.edge = 0;
    settings.form = form;
    settings.formStrength = strength;
    StrokeController stroke(&doc);
    drawLine(stroke, settings);
    stroke.finish();
    RebuiltStroke::setResources(nullptr);
    return doc.currentLayer()->pixels;
}

}

namespace {

// The Pencil at 14 px on its 5th Shape over the built-in Paper Grain at full Intensity, as a painter's textured pencil, with the blot map
// given (or none).
BrushSettings texturedPencil(const QString& form) {
    BrushSettings settings = defaultSettings(ToolType::Pencil);
    settings.size = 140;
    settings.edge = kEdgePresets - 1;
    settings.pressureSize = false;
    settings.form = form;
    settings.formStrength = 54;
    settings.texture = QStringLiteral("Paper Grain");
    settings.textureStrength = 100;
    settings.textureScale = 26;
    return settings;
}

constexpr int kPassFrom = 20, kPassTo = 180, kPassStep = 3;  // px: a pass along y = 40, its pen samples this far apart
constexpr int kBandLeft = 60, kBandRight = 140, kBandTop = 38, kBandBottom = 42;  // px: the pass's middle, measured

// `passes` passes back and forth along the line, `shift` px to the right, in one stroke or each a stroke of its own.
double scribbled(int passes, bool oneStroke, int shift = 0, TiledImage* layer = nullptr) {
    static QTemporaryDir folder;
    static const BrushResourceLibrary library(folder.path());
    RebuiltStroke::setResources(&library);
    Document doc(QSize(260, 80), Qt::white);
    const BrushSettings settings = texturedPencil(QStringLiteral("Fine Blots"));
    StrokeController stroke(&doc);
    for (int pass = 0; pass < passes; ++pass) {
        const bool back = pass % 2 == 1;
        const int from = (back ? kPassTo : kPassFrom) + shift, to = (back ? kPassFrom : kPassTo) + shift;
        const int step = back ? -kPassStep : kPassStep;
        if (pass == 0 || !oneStroke) {
            EXPECT_TRUE(stroke.begin(pen(from, 40, 1.0), Qt::black, settings));
        }
        for (int x = from + step; back ? x >= to : x <= to; x += step)
            stroke.add(pen(x, 40, 1.0));
        if (!oneStroke)
            stroke.finish();
    }
    if (oneStroke)
        stroke.finish();
    RebuiltStroke::setResources(nullptr);
    double sum = 0.0;
    for (int y = kBandTop; y <= kBandBottom; ++y)
        for (int x = kBandLeft + shift; x <= kBandRight + shift; ++x)
            sum += alphaAt(doc, x, y) / static_cast<double>(kChannelOne);
    if (layer)
        *layer = doc.currentLayer()->pixels;
    return sum / ((kBandBottom - kBandTop + 1) * (kBandRight - kBandLeft + 1));
}

}

// A textured blot-map Pencil scribbled over one place builds up through the paper pass by pass, as the reference's does: 89.9, 95.5,
// 97.8 and 98.7 % of this band after 1, 2, 4 and 8 passes, where it stopped at the paper's full coat, 89.9 %, after the first.
TEST(RebuiltStroke, TexturedPassesBuildUp) {
    const double one = scribbled(1, true), two = scribbled(2, true), four = scribbled(4, true), eight = scribbled(8, true);
    EXPECT_GT(two, one + 0.03) << one << " " << two << " " << four << " " << eight;
    EXPECT_GT(four, two + 0.01) << two << " " << four;
    EXPECT_GT(eight, 0.95) << "past the paper's full coat";
}

namespace {

constexpr int kSpotEvery = 16, kSpotAt = 8;  // px: the texture "Spots" repeats so, white but for the one black pixel here

// A library with a painter's own blot map, "Own Noise", grey all over: unlike Doodlebold's own maps it leaves no empty ground. And
// the texture "Spots".
const BrushResourceLibrary& ownPictures() {
    static QTemporaryDir folder;
    static const BrushResourceLibrary library = [] {
        constexpr int kSide = 64, kDarkest = 40, kGreys = 160;  // px, and its greys: 40 to 199
        std::mt19937 random(1);  // its numbers are the same everywhere, unlike a distribution's
        QImage noise(kSide, kSide, QImage::Format_Grayscale8);
        for (int y = 0; y < kSide; ++y)
            for (int x = 0; x < kSide; ++x)
                noise.scanLine(y)[x] = static_cast<uchar>(kDarkest + random() % kGreys);
        QDir().mkpath(folder.filePath(QStringLiteral("forms/blots")));
        EXPECT_TRUE(noise.save(folder.filePath(QStringLiteral("forms/blots/Own Noise.png"))));
        QImage spots = greyPicture(kSpotEvery, kSpotEvery, 255);
        spots.setPixel(kSpotAt, kSpotAt, qRgb(0, 0, 0));
        QDir().mkpath(folder.filePath(QStringLiteral("textures")));
        EXPECT_TRUE(spots.save(folder.filePath(QStringLiteral("textures/Spots.png"))));
        return BrushResourceLibrary(folder.path());
    }();
    return library;
}

// px: how far a pass of the wandering scribble strays from its line, y = 40, how long the line is, and what of its ends isn't measured.
constexpr double kWanderReach = 3.0;
constexpr int kWanderLength = 660, kWanderEnds = 40;

using Pixel = std::array<Channel, 4>;  // 16-bit premultiplied, red first

// The pixels under the tip's middle after `passes` passes along a line that wanders, as a hand's does, in one stroke or each a stroke
// of its own, over an empty layer or one filled with `ground`, its right half with `groundRight`. `framed`: painted on a thread of its
// own and merged at every pen event. `pressed`: the pressure comes and goes along each pass, from 0.1 to whole.
std::vector<Pixel> goneOver(const BrushResourceLibrary& library, const BrushSettings& settings, int passes, bool oneStroke = true,
                            const QColor& color = Qt::black, const QColor& ground = {}, const QColor& groundRight = {},
                            const SelectionMask* selection = nullptr, bool framed = false, bool pressed = false) {
    const auto pressureAt = [pressed](double x) { return pressed ? 0.55 + 0.45 * std::sin(x * 0.08) : 1.0; };
    RebuiltStroke::setResources(&library);
    Document doc(QSize(kWanderLength, 80), Qt::white);
    if (selection)
        (void)doc.setSelection(*selection);
    if (ground.isValid()) {
        TiledImage& layer = *doc.paintTarget(doc.currentLayerId()).value();
        layer.fill(layer.rect(), ground);
        layer.fill(layer.rect().adjusted(kWanderLength / 2, 0, 0, 0), groundRight.isValid() ? groundRight : ground);
    }
    StrokeController stroke(&doc);
    if (framed)
        stroke.paintInBackground({}, {});
    for (int pass = 0; pass < passes; ++pass)
        for (int along = 0; along <= kWanderLength; along += kPassStep) {
            const double x = pass % 2 == 0 ? along : kWanderLength - along;
            const double y = 40.0 + kWanderReach * std::sin(pass * 2.4 + x * 0.03);  // each pass on a path of its own
            if (along == 0 && (pass == 0 || !oneStroke)) {
                if (pass > 0)
                    stroke.finish();
                EXPECT_TRUE(stroke.begin(pen(x, y, pressureAt(x)), color, settings));
            } else {
                stroke.add(pen(x, y, pressureAt(x)));
            }
            if (framed) {
                stroke.waitUntilCaughtUp();
                stroke.showPaint();
            }
        }
    stroke.finish();
    RebuiltStroke::setResources(nullptr);
    std::vector<Pixel> band;
    for (int y = kBandTop; y <= kBandBottom; ++y)
        for (int x = kWanderEnds; x < kWanderLength - kWanderEnds; ++x)
            band.push_back(doc.currentLayer()->pixels.pixel(x, y));
    return band;
}

// Their alphas.
std::vector<int> wandered(const BrushResourceLibrary& library, const BrushSettings& settings, int passes, bool oneStroke = true) {
    std::vector<int> alphas;
    for (const Pixel& pixel : goneOver(library, settings, passes, oneStroke))
        alphas.push_back(pixel[3]);
    return alphas;
}

}

// A scribble with a blot map and a scaled-down texture leaves no pixel bare under the tip's middle, as the reference's doesn't. Read
// at points, Paper Grain at 26 % left white specks no number of passes filled.
TEST(RebuiltStroke, ScaledTextureLeavesNoSpecks) {
    const std::vector<int> band = wandered(ownPictures(), texturedPencil(QStringLiteral("Own Noise")), 16);
    EXPECT_EQ(std::count(band.begin(), band.end(), 0), 0) << "of " << band.size();
}

namespace {

// The mean coverage, 0 to 1, of the texture "Spots"' pure black spots under the tip's middle after so many passes.
double onBlackSpots(BrushSettings settings, int passes, bool oneStroke = true) {
    settings.texture = QStringLiteral("Spots");
    settings.textureScale = 100;
    const std::vector<int> band = wandered(ownPictures(), settings, passes, oneStroke);
    const int across = kWanderLength - 2 * kWanderEnds;
    double sum = 0.0;
    int spots = 0;
    for (int i = 0; i < static_cast<int>(band.size()); ++i)
        if ((i % across + kWanderEnds) % kSpotEvery == kSpotAt && (i / across + kBandTop) % kSpotEvery == kSpotAt) {
            sum += band[static_cast<std::size_t>(i)] / static_cast<double>(kChannelOne);
            ++spots;
        }
    EXPECT_GT(spots, 30);
    return sum / spots;
}
// The same for the Pencil with the form given.
double onBlackSpots(const QString& form, int passes, bool oneStroke = true, int size = texturedPencil({}).size) {
    BrushSettings settings = texturedPencil(form);
    settings.size = size;
    return onBlackSpots(settings, passes, oneStroke);
}

}

// With a blot map on too, a texture's pure black spots take paint with every pass, as the reference's do: at this size about 11, 36 and
// 82 % after 1, 4 and 16 passes on a line.
TEST(RebuiltStroke, BlotMapFillsBlackSpots) {
    const QString noise = QStringLiteral("Own Noise");
    const double one = onBlackSpots(noise, 1), some = onBlackSpots(noise, 4), more = onBlackSpots(noise, 16);
    EXPECT_GT(one, 0.08);
    EXPECT_LT(one, 0.16) << "a single stroke keeps its grain";
    EXPECT_GT(some, 2.5 * one) << one << " " << some;
    EXPECT_LT(some, 0.5);
    EXPECT_GT(more, 0.75);
    EXPECT_LT(more, 0.92);
}

// A brush twice as large lays half the density there with each pass, as the reference's does.
TEST(RebuiltStroke, LargerBrushFillsSpotsSlower) {
    constexpr int kSmall = 140, kLarge = 280, kPasses = 4;  // tenths of a pixel
    const auto density = [](int size) { return -std::log(1.0 - onBlackSpots(QStringLiteral("Own Noise"), kPasses, true, size)); };
    EXPECT_NEAR(density(kSmall) / density(kLarge), 2.0, 0.3);
}

// One stroke goes on filling them as separate strokes do, past where a stroke's lighter grains are full.
TEST(RebuiltStroke, OneStrokeFillsBlackSpots) {
    const QString noise = QStringLiteral("Own Noise");
    constexpr int kPasses = thread_check::rounds(64, 24);
    EXPECT_NEAR(onBlackSpots(noise, kPasses), onBlackSpots(noise, kPasses, false), 0.02);
}

namespace {

// What `paint` gives with a stroke's tiles shared out over the workers, and on one thread: from inside a job of the workers' pool, its
// further jobs run on their caller. cpu_cores::setLimit doesn't do it, as the pool keeps the threads it was made with. Each side is
// checked to have been painted its own way: `sharedOut` counts, since the program started, the stamps or dabs laid on the workers.
constexpr int kSharedOut = 1000;  // tenths of a px: a 100 px tip, whose stamps and dabs are large enough to share out
constexpr int kLeastSharedOut = 50;  // stamps or dabs: more than the few runs of the pool a stroke makes without sharing its laying out

template <typename Paint, typename Count> void expectSameOnEveryCore(const Count& sharedOut, const Paint& paint) {
    WorkerPool& pool = WorkerPool::forStrokes();
    if (pool.size() < 2)
        GTEST_SKIP() << "one core: nothing to share out";
    decltype(paint()) shared, alone;
    const auto before = sharedOut();
    shared = paint();
    EXPECT_GE(sharedOut() - before, kLeastSharedOut) << "shared out";
    const unsigned afterShared = pool.runsForTests();
    pool.run(2, [&](int job) {
        if (job == 0)
            alone = paint();
    });
    EXPECT_EQ(pool.runsForTests(), afterShared + 1) << "on one thread, but for the run it's painted in";
    EXPECT_EQ(alone, shared);
}
}

// Each pixel stops by its own grain, so what's laid doesn't depend on how many cores share the tiles.
TEST(RebuiltStroke, DarkGrainsSameOnEveryCore) {
    constexpr int kPasses = thread_check::rounds(24, 6);  // past where the lighter grains stop
    BrushSettings settings = texturedPencil(QStringLiteral("Own Noise"));
    settings.size = kSharedOut;
    // A Pencil's stroke too small to share out makes one run of the pool, at its end, so the pool's runs tell.
    const auto stamps = [] { return static_cast<std::int64_t>(WorkerPool::forStrokes().runsForTests()); };
    expectSameOnEveryCore(stamps, [&] { return wandered(ownPictures(), settings, kPasses); });
}

// A mixing stroke through a texture lays back only what changed of a tile since it was last shown: the same pixels as the whole tile, on the
// stroke's own thread and on the caller's, and within a soft selection.
TEST(Background, ChangedPartMergeMatches) {
    constexpr int kHalf = SelectionMask::kOne / 2;
    SelectionMask soft(QSize(460, 120));
    soft.fillRect(QRect(60, 0, 200, 120), kHalf);
    RebuiltStroke::setResources(&ownPictures());
    for (const ToolType tool : {ToolType::Brush, ToolType::Marker, ToolType::WaterColor, ToolType::Blur})
        for (const QString& form : {BrushResourceLibrary::kSimpleCircle, QStringLiteral("Own Noise")}) {
            BrushSettings settings = defaultSettings(tool);
            settings.size = 300;
            settings.edge = kEdgePresets - 1;
            settings.form = form;
            settings.texture = QStringLiteral("Paper Grain");
            const QColor blue(30, 90, 220);
            const std::string what = form.toStdString() + ", tool " + std::to_string(int(tool));
            QImage whole, selected, caughtUp;
            setMergeRebuildsWhole(true);
            const MergedTiles rebuilding = mergedBy([&] {
                whole = strokeShownEvery(0, settings, blue);
                selected = strokeShownEvery(0, settings, blue, &soft);
                caughtUp = strokeShownCaughtUp(settings);
            });
            setMergeRebuildsWhole(false);
            const MergedTiles changing = mergedBy([&] {
                EXPECT_EQ(strokeShownEvery(0, settings, blue), whole) << what;
                EXPECT_EQ(strokeShownEvery(1, settings, blue), whole) << what;
                EXPECT_EQ(strokeShownEvery(0, settings, blue, &soft), selected) << what;
                EXPECT_EQ(strokeShownCaughtUp(settings), caughtUp) << what;
            });
            EXPECT_EQ(rebuilding.changed, 0) << what;
            EXPECT_GT(changing.changed, 0) << what;
        }
    RebuiltStroke::setResources(nullptr);
}

// Without a blot map they stay bare however often a stroke goes over them, as the reference's do; a brush shape is no blot map.
TEST(RebuiltStroke, BlackSpotsStayBareAlone) {
    for (const QString& form : {BrushResourceLibrary::kSimpleCircle, QStringLiteral("Splatter")})
        EXPECT_EQ(onBlackSpots(form, 32), 0.0) << form.toStdString();
}

namespace {

constexpr std::array kMixingTools{ToolType::Brush, ToolType::Marker, ToolType::WaterColor};

// A mixing tool at 14 px on its 5th Shape at full pressure over the built-in Paper Grain at full Intensity, with the form given.
BrushSettings texturedMixer(ToolType tool, const QString& form) {
    const BrushSettings pencil = texturedPencil(form);
    BrushSettings settings = defaultSettings(tool);
    settings.size = pencil.size;
    settings.edge = pencil.edge;
    settings.pressureSize = false;
    settings.form = pencil.form;
    settings.formStrength = pencil.formStrength;
    settings.texture = pencil.texture;
    settings.textureStrength = pencil.textureStrength;
    settings.textureScale = pencil.textureScale;
    return settings;
}

// How far two bands are apart, the furthest channel of each pixel, 8-bit levels: on average.
double levelsApart(const std::vector<Pixel>& a, const std::vector<Pixel>& b) {
    double sum = 0.0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        int most = 0;
        for (std::size_t c = 0; c < 4; ++c)
            most = std::max(most, std::abs(int(a[i][c]) - int(b[i][c])));
        sum += most * 255.0 / kChannelOne;
    }
    return sum / static_cast<double>(a.size());
}

const QString kOwnNoise = QStringLiteral("Own Noise");

}

// The Brush, the Marker and Water Color go on filling a texture within one stroke as separate strokes do, with a blot map or without: they
// stopped once the stroke's own paint was whole, however often it went on over a place.
TEST(RebuiltStroke, MixingStrokeAsSeparate) {
    constexpr int kPasses = thread_check::rounds(16, 12);  // at 10 the Water Color is still 6.1 levels apart
    int number = 0;  // by turns with one form and the other, so that each tool and each form is still met
    constexpr double kAlike = 6.0;  // 8-bit levels: 0.0 to 0.1 here, and Water Color 2.4 and 4.8, as it picks up its own thinned paint
    for (const ToolType tool : kMixingTools) {
        for (const QString& form : {BrushResourceLibrary::kSimpleCircle, kOwnNoise}) {
            if (thread_check::leftOut(number++, 2))
                continue;
            const BrushSettings settings = texturedMixer(tool, form);
            const auto one = goneOver(ownPictures(), settings, kPasses), separate = goneOver(ownPictures(), settings, kPasses, false);
            EXPECT_LT(levelsApart(one, separate), kAlike) << toolTypeKey(tool).toStdString() << " " << form.toStdString();
        }
        ++number;
    }
}

// Thin paint over a painted layer too, which no pixel's alpha can tell: one stroke moves its colour as far as separate strokes do.
TEST(RebuiltStroke, ThinMixingAsSeparate) {
    constexpr double kAlike = 5.0;  // 8-bit levels: 0.6 to 2.9 here, where they were 6 to 74
    for (const ToolType tool : {ToolType::Brush, ToolType::WaterColor})
        for (const int passes : {4, thread_check::rounds(16, 6)}) {
            BrushSettings settings = texturedMixer(tool, BrushResourceLibrary::kSimpleCircle);
            settings.density = 30;
            settings.blending = 0;
            const auto after = [&](bool oneStroke) { return goneOver(ownPictures(), settings, passes, oneStroke, Qt::white, Qt::black); };
            EXPECT_LT(levelsApart(after(true), after(false)), kAlike) << toolTypeKey(tool).toStdString() << ", " << passes << " passes";
        }
}

// Over an edge between two colours, one stroke leaves the colours separate strokes do on both sides.
TEST(RebuiltStroke, MixingOverAnEdgeAsSeparate) {
    constexpr int kPasses = 16;
    constexpr double kAlike = 5.0;  // 8-bit levels: 1.0 to 2.7 here, where they were 41 to 54
    for (const ToolType tool : kMixingTools) {
        const BrushSettings settings = texturedMixer(tool, kOwnNoise);
        const auto after = [&](bool oneStroke) {
            return goneOver(ownPictures(), settings, kPasses, oneStroke, QColor(250, 210, 40), QColor(200, 40, 40), QColor(40, 60, 200));
        };
        EXPECT_LT(levelsApart(after(true), after(false)), kAlike) << toolTypeKey(tool).toStdString();
    }
}

// With a blot map on too they fill a texture's pure black spots pass by pass, and with the texture alone never, as the reference's do.
TEST(RebuiltStroke, MixingFillsBlackSpots) {
    constexpr int kPasses = thread_check::rounds(16, 8);
    for (const ToolType tool : kMixingTools) {
        const BrushSettings both = texturedMixer(tool, kOwnNoise);
        const double one = onBlackSpots(both, 1), more = onBlackSpots(both, kPasses);
        EXPECT_GT(one, 0.02) << toolTypeKey(tool).toStdString();
        EXPECT_LT(one, 0.20) << toolTypeKey(tool).toStdString() << ": a single stroke keeps its grain";
        EXPECT_GT(more, 0.60) << toolTypeKey(tool).toStdString();
        EXPECT_EQ(onBlackSpots(texturedMixer(tool, BrushResourceLibrary::kSimpleCircle), kPasses), 0.0) << toolTypeKey(tool).toStdString();
    }
}

// The Eraser, and any tool painting the transparent colour, stop where they did: once a stroke is full, more passes take nothing more, and a
// texture's black spots keep their paint.
TEST(RebuiltStroke, ErasingStillStops) {
    constexpr int kFull = thread_check::rounds(24, 8), kMore = 2 * kFull;  // passes: past where each is full, which 6 are too
    int number = 0;  // by turns with one form and the other, as above
    const QColor clear(0, 0, 0, 0);
    for (const ToolType tool : {ToolType::Eraser, ToolType::Pencil, ToolType::Brush}) {
        for (const QString& form : {BrushResourceLibrary::kSimpleCircle, kOwnNoise}) {
            if (thread_check::leftOut(number++, 2))
                continue;
            BrushSettings settings = texturedMixer(tool, form);
            settings.textureEraseLow = false;  // black spots stay the hard ones
            settings.texture = QStringLiteral("Spots");
            settings.textureScale = 100;
            const auto after = [&](int passes) { return goneOver(ownPictures(), settings, passes, true, clear, Qt::black); };
            const auto full = after(kFull);
            EXPECT_EQ(after(kMore), full) << toolTypeKey(tool).toStdString() << " " << form.toStdString();
            EXPECT_EQ(std::ranges::max(full, {}, [](const Pixel& p) { return p[3]; })[3], kChannelOne) << "a black spot";
        }
        ++number;
    }
}

// Inside a selection's hard edge the passes add up as without one, and outside nothing is painted.
TEST(RebuiltStroke, MixingWithinASelection) {
    constexpr int kSelected = kWanderLength / 2;  // px: the left half
    const QRect canvas(0, 0, kWanderLength, 80);
    SelectionMask left(canvas.size());
    left.fillRect(QRect(0, 0, kSelected, canvas.height()), SelectionMask::kOne);
    for (const ToolType tool : kMixingTools) {
        const BrushSettings settings = texturedMixer(tool, kOwnNoise);
        const auto all = goneOver(ownPictures(), settings, 6), some = goneOver(ownPictures(), settings, 6, true, Qt::black, {}, {}, &left);
        const int width = kWanderLength - 2 * kWanderEnds;
        for (std::size_t i = 0; i < all.size(); ++i)
            ASSERT_EQ(some[i], int(i) % width + kWanderEnds < kSelected ? all[i] : Pixel{}) << toolTypeKey(tool).toStdString() << " " << i;
    }
}

// A frame that merges only what changed shows each pass as a whole merge does, where a stroke goes back over itself, its size and paint
// changing with the pressure.
TEST(Background, ScribbleMergeMatches) {
    const int passes = thread_check::rounds(5, 2);  // two, as it has to go back over itself
    int number = 0;
    for (const ToolType tool : kMixingTools)
        for (const QString& form : {BrushResourceLibrary::kSimpleCircle, kOwnNoise, QStringLiteral("Splatter")})
            for (const int size : {20, 50, 144, 600})  // tenths of a px
                for (const int edge : {0, kEdgePresets - 1}) {
                    // The only one of these to share out a pen event's stamps (DabPainter's layPart), so the thread check always has it.
                    const bool sharesEvents =
                        tool == ToolType::Marker && form == BrushResourceLibrary::kSimpleCircle && size == 600 && edge == 0;
                    if (thread_check::leftOut(number++) && !sharesEvents)
                        continue;
                    BrushSettings settings = texturedMixer(tool, form);
                    settings.size = size;
                    settings.edge = edge;
                    settings.pressureSize = true;
                    settings.minSize = 10;
                    const auto after = [&](bool framed) {
                        return goneOver(ownPictures(), settings, passes, true, Qt::black, {}, {}, nullptr, framed, true);
                    };
                    std::vector<Pixel> whole;
                    setMergeRebuildsWhole(true);
                    const MergedTiles rebuilding = mergedBy([&] { whole = after(true); });
                    setMergeRebuildsWhole(false);
                    const std::string what = toolTypeKey(tool).toStdString() + " " + form.toStdString() + " " + std::to_string(size) +
                                             ", Shape " + std::to_string(edge + 1);
                    const MergedTiles changing = mergedBy([&] { EXPECT_EQ(after(true), whole) << what; });
                    EXPECT_EQ(after(false), whole) << what << ", without a thread";
                    // A round tip on the 1st Shape takes the paper a dab at a time: its tiles come out painted, with nothing to merge.
                    const bool merges = form != BrushResourceLibrary::kSimpleCircle || edge != 0;
                    EXPECT_EQ(rebuilding.whole > 0, merges) << what;
                    EXPECT_EQ(rebuilding.changed, 0) << what;
                    EXPECT_EQ(changing.changed > 0, merges) << what;
                }
}

// The passes are counted on the stroke's own thread, so what's laid doesn't depend on how many cores share the tiles.
TEST(RebuiltStroke, MixingSameOnEveryCore) {
    for (const ToolType tool : kMixingTools) {
        BrushSettings settings = texturedMixer(tool, kOwnNoise);
        settings.density = 60;
        settings.size = kSharedOut;
        SCOPED_TRACE(toolTypeKey(tool).toStdString());
        expectSameOnEveryCore(DabPainter::dabsOnWorkersForTesting, [&] { return goneOver(ownPictures(), settings, 2); });
    }
}

// Stamps along a line add up to one pass at its middle, whichever way they're read, and a second line over it to two.
TEST(StrokePasses, LinesAddOnePassEach) {
    constexpr double kRadius = 20.0, kStep = 2.0, kCoat = 0.25;  // px, px, and a stamp's share of a full coat
    constexpr int kPasses = 2, kAt = 100;  // px: a pixel on the line, well inside its ends
    const QRect canvas(0, 0, 256, 128);
    StrokePasses passes;
    for (int pass = 0; pass < kPasses; ++pass)
        for (double x = 0.0; x <= 200.0; x += kStep)
            passes.add(QPointF(x, 64.0), kRadius, kStep / (2.0 * kRadius), pass == 0 ? 1.0 : kCoat, canvas);
    TilePasses tile;
    const TileCoord coord{kAt / Tile::kSize, 1};
    passes.read(coord, 0.0f, 0, Tile::kSize - 1, tile);
    EXPECT_TRUE(tile.again);
    EXPECT_TRUE(tile.thin);
    EXPECT_NEAR(tile.times[kAt % Tile::kSize], kPasses, kStep / (2.0 * kRadius) * kPasses);
    EXPECT_NEAR(tile.coats[kAt % Tile::kSize], (1.0 + kCoat) / 2.0, 0.01);
    for (int i = 0; i < Tile::kSize * Tile::kSize; ++i) {
        const PixelPasses one = passes.at(coord, i, 0.0f);
        ASSERT_EQ(one.times, tile.times[static_cast<std::size_t>(i)]) << i;
        ASSERT_EQ(one.coat, tile.coats[static_cast<std::size_t>(i)]) << i;
    }
    EXPECT_EQ(passes.at({0, 0}, 0, 0.0f).times, 0.0f) << "past the line's edge";
}

// One stroke going over a place again builds up as separate strokes do, so a scribble is as dark as the strokes it's made of.
TEST(RebuiltStroke, TexturedOneStrokeAsSeparate) {
    for (const int passes : {2, 4, 8})
        EXPECT_NEAR(scribbled(passes, true), scribbled(passes, false), 0.01) << passes << " passes";
}

// As it builds up, the blot map and the paper stay where they are on the canvas: the same scribble 37 px to the right lays the same
// pixels at the same canvas places.
TEST(RebuiltStroke, TexturedBuildUpFixedToCanvas) {
    constexpr int kShift = 37;
    // 8-bit levels: the stamps fall a fraction of their spacing apart in the two (2.4 levels at most here; the reference's, 11).
    constexpr int kSameCanvasLevels = 4;
    TiledImage first, moved;
    scribbled(4, true, 0, &first);
    scribbled(4, true, kShift, &moved);
    int most = 0, mostAlong = 0;
    for (int y = kBandTop; y <= kBandBottom; ++y)
        for (int x = kBandLeft + kShift; x <= kBandRight; ++x) {
            most = std::max(most, std::abs(first.pixel(x, y)[3] - moved.pixel(x, y)[3]));
            mostAlong = std::max(mostAlong, std::abs(first.pixel(x - kShift, y)[3] - moved.pixel(x, y)[3]));
        }
    EXPECT_LE(most, kSameCanvasLevels * kChannelOne / 255) << "within a few levels at the same canvas place";
    EXPECT_GT(mostAlong, kChannelOne / 10) << "not the same at the same place along the stroke";
}

// A blot map at Mess. 0 plays no part: whichever picture it is, the stroke is the bare cone through its Shape's window, as the
// reference paints it.
TEST(FormedStamps, StrengthZeroIgnoresMap) {
    const TiledImage blots = formedPencil(QStringLiteral("Blots"), 0);
    const TiledImage fine = formedPencil(QStringLiteral("Fine Blots"), 0);
    for (int y = 0; y < 80; ++y)
        for (int x = 0; x < 200; ++x)
            ASSERT_EQ(blots.pixel(x, y), fine.pixel(x, y)) << x << ", " << y;
}

// A blot map lies on the canvas as a second paper, repeating from its top left at its own size times Scale; it doesn't travel with
// the stamps (the reference's, painted: a stroke moved by the picture's width is the same, moved, and moved by less it isn't).
TEST(StampForm, ABlotMapIsFixedToTheCanvas) {
    QImage picture = greyPicture(8, 8, 255);
    for (int x = 0; x < 4; ++x)
        for (int y = 0; y < 8; ++y)
            picture.setPixel(x, y, qRgb(0, 0, 0));  // its left half dark, its right half light
    const StampForm blot(picture, 1.0, 1.0, false, true);
    EXPECT_FLOAT_EQ(blot.blotShape(0.0f, 10.0f, 0, 0, 4), blot.blotShape(0.0f, 10.0f, 8, 16, 4)) << "it repeats every 8 px";
    EXPECT_GT(blot.blotShape(0.0f, 10.0f, 1, 0, 4), blot.blotShape(0.0f, 10.0f, 5, 0, 4)) << "its light parts take away";
    EXPECT_FLOAT_EQ(blot.blotShape(0.0f, 10.0f, 1, 0, 4), blot.blotShape(0.0f, 300.0f, 1, 0, 4)) << "whatever the tip's size";
    EXPECT_FLOAT_EQ(blot.blotShape(20.0f, 10.0f, 1, 0, 4), 0.0f) << "past the cone";
    const StampForm doubled(picture, 2.0, 1.0, false, true);
    EXPECT_FLOAT_EQ(doubled.blotShape(0.0f, 10.0f, 7, 0, 4), blot.blotShape(0.0f, 10.0f, 3, 0, 4)) << "at Scale 200 % it's 16 px across";
}

// Doodlebold's own blot maps leave their white ground empty, so no band runs along a stroke's middle (feedback: "I dont like the
// line"): from Mess. 25 up, nothing at the cone's middle where the picture is white, on every Shape and window; at Mess. 0 the
// plain round stamp still; where the picture is dark, the rule as it was.
TEST(StampForm, OwnMapsLeaveGroundEmpty) {
    const QImage white = greyPicture(8, 8, 255), black = greyPicture(8, 8, 0);
    using Window = StampForm::BlotWindow;
    for (const Window window : {Window::Stamp, Window::Mixing, Window::BrushFifth, Window::MarkerSoft})
        for (int edge = 0; edge < kEdgePresets; ++edge) {
            const auto shape = [&](const QImage& picture, double mess, bool groundEmpty) {
                const StampForm form(picture, 1.0, mess, false, true, false, false, false, false, false, groundEmpty);
                return form.blotShape(0.5f, 10.0f, 3, 3, edge, window);
            };
            EXPECT_GT(shape(white, 0.5, false), 0.0f) << "the band, edge " << edge;
            for (const double mess : {0.25, 0.5, 0.75, 1.0})
                EXPECT_FLOAT_EQ(shape(white, mess, true), 0.0f) << "edge " << edge << ", Mess. " << mess;
            EXPECT_FLOAT_EQ(shape(white, 0.0, true), shape(white, 0.0, false)) << "Mess. 0, edge " << edge;
            EXPECT_LE(shape(white, 0.1, true), shape(white, 0.1, false)) << "a narrower band at a low Mess., edge " << edge;
            if (window == Window::Stamp && edge == 0) {  // the narrow windows are still whole there, only further out less
                EXPECT_LT(shape(white, 0.1, true), shape(white, 0.1, false));
            }
            for (const double mess : {0.0, 0.25, 0.5, 1.0})
                EXPECT_FLOAT_EQ(shape(black, mess, true), shape(black, mess, false)) << "the blots, edge " << edge;
        }
}

// Only the pictures that come with Doodlebold: a user's own blot map, even one that takes a built-in's name, paints by the rule alone.
TEST(StampForm, OnlyBuiltInsLeaveGround) {
    QTemporaryDir folder;
    BrushResourceLibrary library(folder.path());
    for (const char* name : {"Blots", "Fine Blots", "Mottled Blots"})
        EXPECT_TRUE(groundLaysNothing(*library.form(QString::fromLatin1(name)))) << name;
    for (const char* name : {"Chalk", "Flat Nib", "Round Bristle"})
        EXPECT_FALSE(groundLaysNothing(*library.form(QString::fromLatin1(name)))) << name;
    ASSERT_TRUE(library
                    .add({{ResourceKind::BlotMap, QStringLiteral("Blots"), greyPicture(8, 8, 255)},
                          {ResourceKind::BlotMap, QStringLiteral("My Blots"), greyPicture(8, 8, 255)}})
                    .ok());
    EXPECT_FALSE(library.form(QStringLiteral("Blots"))->builtIn) << "the user's takes its place";
    EXPECT_FALSE(groundLaysNothing(*library.form(QStringLiteral("Blots"))));
    EXPECT_FALSE(groundLaysNothing(*library.form(QStringLiteral("My Blots"))));
}

TEST(FormedStamps, AFormBreaksTheLineIntoItsPicture) {
    const TiledImage round = formedPencil(BrushResourceLibrary::kSimpleCircle, 100);
    const TiledImage formed = formedPencil(QStringLiteral("Blots"), 100);
    int differ = 0;
    for (int x = 40; x < 160; ++x)
        differ += formed.pixel(x, 40) != round.pixel(x, 40);
    EXPECT_GT(differ, 10) << "the middle of the line isn't the round Pencil's";
    EXPECT_EQ(formed.pixel(100, 5)[3], 0) << "nothing far outside it";
}

namespace {

// A mixing tool at 30 px along y = 40.5 with a form from the built-in pictures, over a Pencil line across its path for Blur and Smudge
// to move.
TiledImage formedMixing(ToolType tool, const QString& form) {
    static QTemporaryDir folder;
    static const BrushResourceLibrary library(folder.path());
    RebuiltStroke::setResources(&library);
    Document doc(QSize(200, 80), Qt::white);
    if (tool == ToolType::Blur || tool == ToolType::Smudge) {
        BrushSettings line = defaultSettings(ToolType::Pencil);
        line.size = 100;
        StrokeController across(&doc);
        EXPECT_TRUE(across.begin(pen(100, 5, 1.0), Qt::black, line));
        for (int y = 10; y <= 75; y += 5)
            across.add(pen(100, y, 1.0));
        across.finish();
    }
    BrushSettings settings = defaultSettings(tool);
    settings.size = 300;
    settings.form = form;
    settings.formStrength = 100;
    StrokeController stroke(&doc);
    drawLine(stroke, settings);
    stroke.finish();
    RebuiltStroke::setResources(nullptr);
    return doc.currentLayer()->pixels;
}

}

// A form is the mixing tools' outline too: their dabs take the picture, and Blur and Smudge move what's under only where it is.
TEST(FormedDabs, AFormShapesEachMixingTool) {
    for (const ToolType tool : {ToolType::Brush, ToolType::WaterColor, ToolType::Marker, ToolType::Blur, ToolType::Smudge}) {
        const TiledImage round = formedMixing(tool, BrushResourceLibrary::kSimpleCircle);
        const TiledImage formed = formedMixing(tool, QStringLiteral("Blots"));
        int differ = 0;
        for (int y = 20; y <= 60; y += 2)  // across the whole line: a blot map's outline is its own
            for (int x = 40; x < 160; ++x)
                differ += formed.pixel(x, y) != round.pixel(x, y);
        // A blot map's Smudge is still open: it reads the picture only inside its own round reach, where at 30 px the
        // mixing tools' narrow window cuts nothing of this picture.
        if (tool != ToolType::Smudge) {
            EXPECT_GT(differ, 20) << "tool " << int(tool) << ": the line isn't its round self";
        }
        EXPECT_EQ(formed.pixel(30, 5), round.pixel(30, 5)) << "tool " << int(tool) << ": nothing far outside it";
    }
}

// Erasing turns the paper over with the switch on, as the reference's does, the Eraser and any tool painting the transparent colour
// alike: with the picture read dark as paint (Invert), they take most where it's light. Off, they take most where it's dark, as
// painting lays paint.
TEST(PaperGrain, ErasingFlipsPaper) {
    static QTemporaryDir folder;
    static const BrushResourceLibrary library(folder.path());
    RebuiltStroke::setResources(&library);
    const QImage picture = library.texture(QStringLiteral("Paper Grain"))->image.convertToFormat(QImage::Format_Grayscale8);
    const auto takenBy = [](ToolType tool, const QColor& colour, bool switchOn) {
        BrushSettings settings = defaultSettings(tool);
        settings.size = 300;
        settings.texture = QStringLiteral("Paper Grain");
        settings.textureInvert = true;  // dark where painting goes, as Doodlebold draws its pictures
        settings.textureEraseLow = switchOn;
        Document doc(QSize(200, 80), Qt::white);
        doc.paintTarget(doc.currentLayerId()).value()->fill(Qt::black);
        drawPixelArt(doc, settings, colour);
        return doc.currentLayer()->pixels;
    };
    // How the share taken follows the picture's lightness, over the stroke's middle: Pearson's correlation.
    const auto withLightness = [&picture](const TiledImage& layer) {
        double n = 0, sx = 0, sy = 0, sxx = 0, syy = 0, sxy = 0;
        for (int y = 32; y <= 48; ++y)
            for (int x = 40; x < 160; ++x) {
                const double light = qGray(picture.pixel(x % picture.width(), y % picture.height())) / 255.0;
                const double taken = 1.0 - layer.pixel(x, y)[3] / double(kChannelOne);
                n += 1, sx += light, sy += taken, sxx += light * light, syy += taken * taken, sxy += light * taken;
            }
        return (n * sxy - sx * sy) / std::sqrt((n * sxx - sx * sx) * (n * syy - sy * sy));
    };
    // A transparent colour's near-full coat clears most pixels outright, so its correlations are weaker than the Eraser's.
    EXPECT_GT(withLightness(takenBy(ToolType::Eraser, Qt::black, true)), 0.5) << "the Eraser, on: most where the picture is light";
    EXPECT_GT(withLightness(takenBy(ToolType::Pencil, Qt::transparent, true)), 0.1) << "a transparent colour, on: the same";
    EXPECT_LT(withLightness(takenBy(ToolType::Eraser, Qt::black, false)), -0.5) << "the Eraser, off: most where it's dark";
    EXPECT_LT(withLightness(takenBy(ToolType::Pencil, Qt::transparent, false)), -0.1) << "a transparent colour, off: the same";
    RebuiltStroke::setResources(nullptr);
}

// The Smudge leaves the paper as it is: with a texture it smudges as without, to the bit.
TEST(PaperGrain, TheSmudgeIgnoresIt) {
    static QTemporaryDir folder;
    static const BrushResourceLibrary library(folder.path());
    RebuiltStroke::setResources(&library);
    const auto smudged = [](const QString& texture) {
        Document doc(QSize(200, 80), Qt::white);
        drawPixelArt(doc, defaultSettings(ToolType::Pencil), Qt::black);  // a line along y = 40.5 to smudge
        BrushSettings smudge = defaultSettings(ToolType::Smudge);
        smudge.size = 300;
        smudge.texture = texture;
        StrokeController stroke(&doc);
        EXPECT_TRUE(stroke.begin(pen(100, 5, 1.0), Qt::black, smudge));
        for (int y = 10; y <= 75; y += 5)
            stroke.add(pen(100, y, 1.0));
        stroke.finish();
        return doc.currentLayer()->pixels;
    };
    const TiledImage textured = smudged(QStringLiteral("Paper Grain")), plain = smudged(BrushResourceLibrary::kNoTexture);
    RebuiltStroke::setResources(nullptr);
    int moved = 0;
    for (int y = 0; y < 80; ++y)
        for (int x = 0; x < 200; ++x) {
            for (int c = 0; c < 4; ++c)
                ASSERT_EQ(textured.pixel(x, y)[c], plain.pixel(x, y)[c]) << x << ", " << y;
            moved += plain.pixel(x, 60)[3] > 0 ? 1 : 0;
        }
    EXPECT_GT(moved, 0) << "the line was smudged";
}

// The Marker's soft Shapes lay their edge where the reference's does. On its C at 35 px, ours laid the 2nd Shape's edge 0.85 px out
// at half the line's top on either side; read further in (kMarkerEdgeShiftSmall), with its blur, this line is 1.3 px narrower there.
TEST(MarkerEdges, SecondShapeEdgeMatches) {
    Document doc(QSize(200, 80), Qt::white);
    BrushSettings settings = defaultSettings(ToolType::Marker);
    settings.size = 350;
    settings.edge = 1;
    settings.sharpness = 50;
    StrokeController stroke(&doc);
    drawLine(stroke, settings);
    stroke.finish();
    // its width at half its top, each side's crossing read between the two pixels either side of it, over the line's middle
    double across = 0.0;
    for (int x = 80; x < 120; ++x) {
        int top = 0;
        for (int y = 0; y < 80; ++y)
            top = std::max(top, alphaAt(doc, x, y));
        const double half = top / 2.0;
        double from = 0.0, to = 0.0;
        for (int y = 1; y < 80; ++y) {
            const double above = alphaAt(doc, x, y - 1), here = alphaAt(doc, x, y);
            if (above < half && here >= half)
                from = y - 1 + (half - above) / (here - above);
            if (above >= half && here < half)
                to = y - 1 + (above - half) / (above - here);
        }
        across += (to - from) / 40.0;
    }
    EXPECT_LT(across, 31.5);  // 32.18 before, 30.84 now
    EXPECT_GT(across, 30.2);
}

// The Brush's 5th Shape with a blot map lays nothing between the blots, as the reference's does at Strength 100. Its skirt, put back
// on by the Brush's own shaping after the form had taken it off, laid the round stamp's paint there, a wash of about 0.4.
TEST(FormedDabs, TheBrushLaysNothingBetweenItsBlots) {
    QTemporaryDir folder;
    const BrushResourceLibrary library(folder.path());
    RebuiltStroke::setResources(&library);
    const BrushResource* blots = library.form(QStringLiteral("Blots"));
    ASSERT_TRUE(blots && !blots->image.isNull());
    const QImage picture = blots->image.convertToFormat(QImage::Format_Grayscale8);
    Document doc(QSize(400, 120), Qt::white);
    BrushSettings settings = defaultSettings(ToolType::Brush);
    settings.size = 350;
    settings.form = QStringLiteral("Blots");
    settings.formStrength = 100;
    StrokeController stroke(&doc);
    ASSERT_TRUE(stroke.begin(pen(20, 60.5, 1.0), Qt::black, settings));
    for (int x = 30; x <= 380; x += 10)
        stroke.add(pen(x, 60.5, 1.0));
    stroke.finish();
    RebuiltStroke::setResources(nullptr);
    // Where the picture is white two pixels all round, the reference lays none; inside its darkest parts, it lays the stroke.
    const auto lightAround = [&](int x, int y, bool white) {
        for (int dy = -2; dy <= 2; ++dy)
            for (int dx = -2; dx <= 2; ++dx) {
                const int px = ((x + dx) % picture.width() + picture.width()) % picture.width();
                const int py = ((y + dy) % picture.height() + picture.height()) % picture.height();
                const int grey = picture.constScanLine(py)[px];
                if (white ? grey < 255 : grey > 0)
                    return false;
            }
        return true;
    };
    int between = 0, laidBetween = 0, inBlots = 0, laidInBlots = 0;
    for (int y = 52; y < 69; ++y)  // the line's middle
        for (int x = 60; x < 340; ++x) {
            const int alpha = alphaAt(doc, x, y);
            if (lightAround(x, y, true)) {
                ++between;
                laidBetween += alpha > kChannelOne / 100 ? 1 : 0;
            } else if (lightAround(x, y, false)) {
                ++inBlots;
                laidInBlots += alpha > kChannelOne / 2 ? 1 : 0;
            }
        }
    ASSERT_GT(between, 200);
    ASSERT_GT(inBlots, 200);
    EXPECT_EQ(laidBetween, 0);
    EXPECT_GT(laidInBlots, inBlots * 9 / 10);
}

namespace {

// A brush shape's stroke on an empty layer: a mouse click at `at`, or a pen line through `points` at pressure 0.8.
TiledImage shapeStroke(ToolType tool, const QString& form, int size, const std::vector<QPointF>& points, int angleControl = 0,
                       const std::function<void(BrushSettings&)>& adjust = {}) {
    Document doc(QSize(320, 240), Qt::white);
    BrushSettings settings = defaultSettings(tool);
    settings.size = size * 10;  // tenths of a pixel
    settings.form = form;
    settings.shapeAngleControl = angleControl;
    if (adjust)
        adjust(settings);
    StrokeController stroke(&doc);
    InputSample first = pen(points.front().x(), points.front().y(), 0.8);
    if (points.size() == 1)
        first.kind = PointerKind::Mouse;
    EXPECT_TRUE(stroke.begin(first, Qt::black, settings));
    for (std::size_t i = 1; i < points.size(); ++i)
        stroke.add(pen(points[i].x(), points[i].y(), 0.8));
    stroke.finish();
    return doc.currentLayer()->pixels;
}

int alphaOf(const TiledImage& image, int x, int y) {
    return image.pixel(x, y)[3];
}

}

// The reference stamps a brush shape's picture whole: a click lays the picture itself, its lightness the alpha, bilinear between its
// pixels, centred and as wide as the size, on the Pencil and the Brush alike (the two tools' clicks the same
// to the pixel). Any picture: Soft Edge and Chalk, each at its own size, where no halved copy is read.
TEST(BrushShapes, ClickLaysWholePicture) {
    QTemporaryDir folder;
    const BrushResourceLibrary library(folder.path());
    RebuiltStroke::setResources(&library);
    for (const QString& form : {QStringLiteral("Soft Edge"), QStringLiteral("Chalk")}) {
        const QImage picture = library.form(form)->image.convertToFormat(QImage::Format_Grayscale8);
        const int side = std::max(picture.width(), picture.height());
        // A brush shape paints where it's light.
        const auto dark = [&](int x, int y) {
            return picture.constScanLine(std::clamp(y, 0, picture.height() - 1))[std::clamp(x, 0, picture.width() - 1)] / 255.0;
        };
        TiledImage first;
        for (const ToolType tool : {ToolType::Pencil, ToolType::Brush}) {
            const TiledImage laid = shapeStroke(tool, form, side, {QPointF(160.5, 120.5)});
            int off = 0, painted = 0;
            for (int y = 0; y < 240; ++y)
                for (int x = 0; x < 320; ++x) {
                    const double px = (x + 0.5 - 160.5) + picture.width() / 2.0 - 0.5;
                    const double py = (y + 0.5 - 120.5) + picture.height() / 2.0 - 0.5;
                    double expected = 0.0;
                    if (px >= -0.5 && py >= -0.5 && px <= picture.width() - 0.5 && py <= picture.height() - 0.5) {
                        const int x0 = static_cast<int>(std::floor(px)), y0 = static_cast<int>(std::floor(py));
                        const double fx = std::clamp(px - x0, 0.0, 1.0), fy = std::clamp(py - y0, 0.0, 1.0);
                        expected = (dark(x0, y0) * (1 - fx) + dark(x0 + 1, y0) * fx) * (1 - fy) +
                                   (dark(x0, y0 + 1) * (1 - fx) + dark(x0 + 1, y0 + 1) * fx) * fy;
                    }
                    const double alpha = alphaOf(laid, x, y) / double(kChannelOne);
                    off += std::abs(alpha - expected) > 3.0 / 255.0 ? 1 : 0;
                    painted += alpha > 0.0 ? 1 : 0;
                }
            EXPECT_GT(painted, 5000) << form.toStdString() << " tool " << int(tool);
            EXPECT_LT(off, painted / 200) << form.toStdString() << " tool " << int(tool);
            if (tool == ToolType::Pencil)
                first = laid;
            else
                for (int y = 0; y < 240; y += 3)
                    for (int x = 0; x < 320; x += 3)
                        ASSERT_EQ(alphaOf(laid, x, y), alphaOf(first, x, y)) << form.toStdString() << " at " << x << ", " << y;
        }
    }
    RebuiltStroke::setResources(nullptr);
}

// A brush shape's stamps lay over each other, as the reference's do: one Soft Edge stamp lays 254/255 at its middle, and a line's
// middle, where stamps overlap, builds up past it (the reference's C 0.9999); keeping the most of them would hold it at 254/255.
TEST(BrushShapes, ItsStampsLayOverEachOther) {
    QTemporaryDir folder;
    const BrushResourceLibrary library(folder.path());
    RebuiltStroke::setResources(&library);
    const TiledImage click = shapeStroke(ToolType::Pencil, QStringLiteral("Soft Edge"), 120, {QPointF(160.5, 120.5)});
    std::vector<QPointF> points;
    for (int x = 20; x <= 300; x += 10)
        points.emplace_back(x, 120.5);
    const TiledImage line = shapeStroke(ToolType::Pencil, QStringLiteral("Soft Edge"), 120, points);
    RebuiltStroke::setResources(nullptr);
    const double one = alphaOf(click, 160, 120) / double(kChannelOne);
    EXPECT_NEAR(one, 254.0 / 255.0, 2.0 / 255.0);
    EXPECT_GT(alphaOf(line, 160, 120) / double(kChannelOne), 1.0 - (1.0 - one) / 2.0);
}

// With Angle Control "along the stroke" a brush shape turns with the way the stroke goes: Flat Nib's line is as wide across on the
// diagonal as across the level; fixed, the diagonal crosses the nib.
TEST(BrushShapes, AlongTheStrokeTheShapeTurnsWithIt) {
    QTemporaryDir folder;
    const BrushResourceLibrary library(folder.path());
    RebuiltStroke::setResources(&library);
    const auto widthAcross = [](ToolType tool, bool diagonal, int control) {
        std::vector<QPointF> points;
        const double dx = diagonal ? std::sqrt(0.5) : 1.0, dy = diagonal ? std::sqrt(0.5) : 0.0;
        for (int i = 0; i <= 20; ++i)
            points.emplace_back(60.0 + dx * i * 8.0, (diagonal ? 40.0 : 120.0) + dy * i * 8.0);
        const TiledImage doc = shapeStroke(tool, QStringLiteral("Flat Nib"), 50, points, control);
        double lo = 1e9, hi = -1e9;
        for (int y = 0; y < 240; ++y)
            for (int x = 0; x < 320; ++x) {
                const double ox = x + 0.5 - 60.0, oy = y + 0.5 - (diagonal ? 40.0 : 120.0);
                const double along = ox * dx + oy * dy, across = -ox * dy + oy * dx;
                if (along > 50.0 && along < 110.0 && alphaOf(doc, x, y) > kChannelOne / 2) {
                    lo = std::min(lo, across);
                    hi = std::max(hi, across);
                }
            }
        return hi - lo;
    };
    for (const ToolType tool : {ToolType::Pencil, ToolType::Brush}) {
        EXPECT_NEAR(widthAcross(tool, true, 1), widthAcross(tool, false, 1), 2.0) << "tool " << int(tool);
        EXPECT_GT(widthAcross(tool, true, 0), widthAcross(tool, false, 0) + 10.0) << "tool " << int(tool);
    }
    RebuiltStroke::setResources(nullptr);
}

// Flat Nib with its own settings file, held still and its stamps 1 % of the size apart, lays a level line whose edge, traced
// by the nib's corners, runs straight: no stamp shows. At the shapes' usual Spacing, 25, each stamp's corner stands out as a step.
TEST(BrushShapes, FlatNibsOwnSettingsLayNoSteps) {
    QTemporaryDir folder;
    const BrushResourceLibrary library(folder.path());
    RebuiltStroke::setResources(&library);
    const ShapeSettings nib = *library.form(QStringLiteral("Flat Nib"))->shapeSettings;
    const auto edgeWobble = [&](int spacing) {
        std::vector<QPointF> points;
        for (int x = 40; x <= 280; x += 8)
            points.emplace_back(x, 120.5);
        const TiledImage doc =
            shapeStroke(ToolType::Brush, QStringLiteral("Flat Nib"), 60, points, nib.angleControl, [&](BrushSettings& s) {
                applyShapeSettings(s, nib);
                s.shapeSpacing = spacing;
            });
        double lo = 1e9, hi = -1e9;
        for (int x = 100; x < 220; ++x)  // the line's middle: where its top edge crosses half cover, between whole pixels
            for (int y = 1; y < 120; ++y)
                if (alphaOf(doc, x, y) >= kChannelOne / 2) {
                    const double above = alphaOf(doc, x, y - 1), here = alphaOf(doc, x, y), half = kChannelOne / 2.0;
                    const double edge = y - (here - half) / std::max(here - above, 1.0);
                    lo = std::min(lo, edge);
                    hi = std::max(hi, edge);
                    break;
                }
        return hi - lo;
    };
    EXPECT_LT(edgeWobble(nib.spacing), 0.25);
    EXPECT_GT(edgeWobble(25), 2.0);
    RebuiltStroke::setResources(nullptr);
}

// Flat Nib's stamps, 1 % apart, lay as one stroke: its line's tone is Dens. times the tool's Density, the same all along it, not
// built up to solid by the close stamps as another shape's would be, a click's the same; and its footprint is Dens. 100's at any Dens.
TEST(BrushShapes, FlatNibsDensitySetsItsTone) {
    QTemporaryDir folder;
    const BrushResourceLibrary library(folder.path());
    RebuiltStroke::setResources(&library);
    const ShapeSettings nib = *library.form(QStringLiteral("Flat Nib"))->shapeSettings;
    std::vector<QPointF> points;
    for (int x = 40; x <= 280; x += 8)
        points.emplace_back(x, 120.5);
    const auto line = [&](ToolType tool, int dens, int density) {
        return shapeStroke(tool, QStringLiteral("Flat Nib"), 60, points, nib.angleControl, [&](BrushSettings& s) {
            applyShapeSettings(s, nib);
            s.shapeDensity = dens;
            s.density = density;
            s.pressureDensity = false;  // the pen's 0.8 would lighten it too
        });
    };
    const auto painted = [](const TiledImage& doc) {
        int count = 0;
        for (int y = 60; y < 180; ++y)
            count += alphaOf(doc, 160, y) > 0 ? 1 : 0;
        return count;
    };
    constexpr double kOneLevel = 1.0 / 255.0;
    for (const ToolType tool : {ToolType::Pencil, ToolType::Brush}) {
        const TiledImage full = line(tool, 100, 100);
        for (const auto& [dens, density, tone] :
             {std::tuple{50, 100, 0.5}, std::tuple{25, 100, 0.25}, std::tuple{100, 50, 0.5}, std::tuple{50, 50, 0.25}}) {
            const TiledImage doc = line(tool, dens, density);
            for (const int x : {80, 160, 240})
                EXPECT_NEAR(alphaOf(doc, x, 120) / double(kChannelOne), tone, kOneLevel)
                    << "tool " << int(tool) << " Dens. " << dens << " Density " << density << " at " << x;
            EXPECT_EQ(painted(doc), painted(full)) << "tool " << int(tool) << " Dens. " << dens;
        }
        // One stamp alone, a click, fills its outline as one at Dens. 100 fills the whole.
        const TiledImage click =
            shapeStroke(tool, QStringLiteral("Flat Nib"), 60, {QPointF(160.5, 120.5)}, nib.angleControl, [&](BrushSettings& s) {
                applyShapeSettings(s, nib);
                s.shapeDensity = 50;
            });
        EXPECT_NEAR(alphaOf(click, 160, 120) / double(kChannelOne), 0.5, kOneLevel) << "tool " << int(tool);
    }
    // Water Color's own wash, about 0.7 at Dens. 100, falls with Dens. too, though not in proportion: at full pressure its pick-up,
    // lighter over a lighter wash, takes Dens. 50 a little under half (0.31 of 0.71 on 100 px lines); below it, as at this pen's 0.8,
    // its melt moves what's under toward the blurred wash, which the outline doesn't hold, and Dens. 50 keeps about three quarters (0.54
    // of 0.70; open).
    const double washFull = alphaOf(line(ToolType::WaterColor, 100, 100), 160, 120) / double(kChannelOne);
    const double washHalf = alphaOf(line(ToolType::WaterColor, 50, 100), 160, 120) / double(kChannelOne);
    const double washQuarter = alphaOf(line(ToolType::WaterColor, 25, 100), 160, 120) / double(kChannelOne);
    EXPECT_GT(washFull, 0.6);
    EXPECT_LT(washHalf, 0.85 * washFull);
    EXPECT_LT(washQuarter, 0.85 * washHalf);
    RebuiltStroke::setResources(nullptr);
}

// The Eraser takes a brush shape away as the shape itself, as it paints, though Invert for Transparency is on from the start: turned
// over, the stamp, whole, erased the square around the picture and left the picture.
TEST(BrushShapes, TheEraserTakesTheShapeAway) {
    QTemporaryDir folder;
    const BrushResourceLibrary library(folder.path());
    RebuiltStroke::setResources(&library);
    TiledImage image(QSize(320, 240));
    image.fill(QColor(200, 60, 40));
    BrushSettings settings = defaultSettings(ToolType::Eraser);
    ASSERT_TRUE(settings.formEraseLow);
    settings.size = 2000;
    settings.form = QStringLiteral("Soft Edge");
    RebuiltStroke stroke;
    InputSample click = pen(160.5, 120.5, 1.0);
    click.kind = PointerKind::Mouse;
    stroke.begin(&image, Qt::black, settings, click);
    stroke.end();
    RebuiltStroke::setResources(nullptr);
    EXPECT_LT(image.pixel(160, 120)[3], kChannelOne / 10) << "the core is taken away";
    EXPECT_GT(image.pixel(160 + 95, 120 + 95)[3], kChannelOne * 9 / 10) << "the square's corner is left";
}

// On a soft Shape a mixing tool takes the paper dab by dab, as the Pencil does: each stamp's dab less the paper's darkness times
// Intensity, down to nothing. So with a texture its faint fringe keeps only the paper's tops, as the reference's: at Shape 1 its
// textured Brush, Marker and Water Color lay about 0.4 of their plain lines' pixels, where taking the paper afterwards kept all of them.
TEST(PaperGrain, MixingShapeTakesPaper) {
    static QTemporaryDir folder;
    static const BrushResourceLibrary library(folder.path());
    RebuiltStroke::setResources(&library);
    const auto painted = [](ToolType tool, bool textured) {
        BrushSettings settings = defaultSettings(tool);
        settings.size = 600;
        settings.edge = 0;
        if (textured) {
            settings.texture = QStringLiteral("Paper Grain");
            settings.textureStrength = 95;
        }
        Document doc(QSize(240, 80), Qt::white);
        StrokeController stroke(&doc);
        EXPECT_TRUE(stroke.begin(pen(20, 40.5, 0.7), Qt::black, settings));
        for (int x = 30; x <= 220; x += 6)
            stroke.add(pen(x, 40.5, 0.7));
        stroke.finish();
        int count = 0;
        for (int y = 0; y < 80; ++y)
            for (int x = 40; x < 200; ++x)
                count += alphaAt(doc, x, y) > kChannelOne / 500 ? 1 : 0;
        return count;
    };
    for (const ToolType tool : {ToolType::Brush, ToolType::Marker, ToolType::WaterColor}) {
        const int plain = painted(tool, false), textured = painted(tool, true);
        EXPECT_GT(plain, 3000) << "tool " << int(tool);
        EXPECT_LT(textured, plain * 3 / 4) << "tool " << int(tool);
    }
    RebuiltStroke::setResources(nullptr);
}

// On the softer Shapes a blot map eats into the stamp tools' stamps less deep, through a wider window, as the reference's: the
// Pencil with Blots at Strength 50 lays nearly all of its plain line's pixels at Shape 1, where the 5th Shape's depth left 12 % fewer
// than the reference's.
TEST(FormedDabs, SoftestMapEatsLess) {
    QTemporaryDir folder;
    const BrushResourceLibrary library(folder.path());
    RebuiltStroke::setResources(&library);
    const auto painted = [](const QString& form) {
        BrushSettings settings = defaultSettings(ToolType::Pencil);
        settings.size = 600;
        settings.edge = 0;
        settings.form = form;
        settings.formStrength = 50;
        Document doc(QSize(240, 80), Qt::white);
        StrokeController stroke(&doc);
        EXPECT_TRUE(stroke.begin(pen(20, 40.5, 0.7), Qt::black, settings));
        for (int x = 30; x <= 220; x += 6)
            stroke.add(pen(x, 40.5, 0.7));
        stroke.finish();
        double sum = 0.0;
        for (int y = 0; y < 80; ++y)
            for (int x = 40; x < 200; ++x)
                sum += alphaAt(doc, x, y) / double(kChannelOne);
        return sum;
    };
    const double plain = painted(BrushResourceLibrary::kSimpleCircle), blots = painted(QStringLiteral("Blots"));
    RebuiltStroke::setResources(nullptr);
    EXPECT_GT(blots, plain * 0.8);
}

namespace {

// A bristle map of 63 x 63, its hairs at these pixels, in a library folder of its own.
void writeBristleMap(const QString& folder, const QString& name, const std::vector<QPoint>& hairs) {
    QImage map(63, 63, QImage::Format_Grayscale8);
    map.fill(255);
    for (const QPoint& hair : hairs)
        map.setPixel(hair, qRgb(0, 0, 0));
    ASSERT_TRUE(QDir().mkpath(folder + QStringLiteral("/forms/bristles")));
    ASSERT_TRUE(map.save(folder + QStringLiteral("/forms/bristles/") + name + QStringLiteral(".png")));
}

// A Pencil stroke with a bristle map, straight along y = 120 from x = 40 to 280, Size 100 px.
TiledImage bristleLine(const QString& form, int bristleSize) {
    Document doc(QSize(320, 240), Qt::white);
    BrushSettings settings = defaultSettings(ToolType::Pencil);
    settings.size = 1000;  // tenths of a pixel
    settings.pressureSize = false;
    settings.form = form;
    settings.bristleSize = bristleSize;
    StrokeController stroke(&doc);
    EXPECT_TRUE(stroke.begin(pen(40.0, 120.0, 1.0), Qt::black, settings));
    for (double x = 50.0; x <= 280.0; x += 10.0)
        stroke.add(pen(x, 120.0, 1.0));
    stroke.finish();
    return doc.currentLayer()->pixels;
}

}

// Each dark pixel of a bristle map is a hair of its own, a line along the stroke at its place across the map, the map's right to the
// stroke's right, the map's longest side kHairSpreadShare of the size: two hairs at either side of the map leave two lines,
// nothing between them. Each is kHairWidthShare of the size wide, times Bristle Size.
TEST(Bristles, EachHairIsALine) {
    QTemporaryDir folder;
    writeBristleMap(folder.path(), QStringLiteral("Two Hairs"), {QPoint(10, 31), QPoint(52, 31)});
    const BrushResourceLibrary library(folder.path());
    RebuiltStroke::setResources(&library);
    const TiledImage whole = bristleLine(QStringLiteral("Two Hairs"), 100);
    const TiledImage half = bristleLine(QStringLiteral("Two Hairs"), 50);
    RebuiltStroke::setResources(nullptr);
    // Going right, the stroke's right is down the canvas: map column 52 lands (52.5 - 31.5) / 31.5 of the map's half span below.
    const double halfSpan = kHairSpreadShare * 50.0;
    const int below = 120 + static_cast<int>(std::lround((52.5 - 31.5) / 31.5 * halfSpan));
    const int above = 120 + static_cast<int>(std::lround((10.5 - 31.5) / 31.5 * halfSpan));
    EXPECT_GT(alphaOf(whole, 160, below), kChannelOne / 2);
    EXPECT_GT(alphaOf(whole, 160, above), kChannelOne / 2);
    EXPECT_EQ(alphaOf(whole, 160, 120), 0) << "nothing between the hairs";
    const auto widthAt = [](const TiledImage& image, int y0) {
        int painted = 0;
        for (int y = y0 - 15; y <= y0 + 15; ++y)
            painted += alphaOf(image, 160, y) > kChannelOne / 2 ? 1 : 0;
        return painted;
    };
    EXPECT_NEAR(widthAt(whole, below), kHairWidthShare * 100.0, 1.5) << "a hair kHairWidthShare of the size wide";
    EXPECT_NEAR(widthAt(half, below), kHairWidthShare * 50.0, 1.5);
}

// The Marker lays a bristle map's hairs too: two hairs at the map's sides leave two lines and nothing between them, where laid as
// round stamps its events filled the band between.
TEST(Bristles, TheMarkerLaysItsHairs) {
    QTemporaryDir folder;
    writeBristleMap(folder.path(), QStringLiteral("Two Hairs"), {QPoint(10, 31), QPoint(52, 31)});
    const BrushResourceLibrary library(folder.path());
    RebuiltStroke::setResources(&library);
    Document doc(QSize(320, 240), Qt::white);
    BrushSettings settings = defaultSettings(ToolType::Marker);
    settings.size = 1000;  // tenths of a pixel
    settings.pressureSize = false;
    settings.form = QStringLiteral("Two Hairs");
    StrokeController stroke(&doc);
    EXPECT_TRUE(stroke.begin(pen(40.0, 120.0, 1.0), Qt::black, settings));
    for (double x = 50.0; x <= 280.0; x += 10.0)
        stroke.add(pen(x, 120.0, 1.0));
    stroke.finish();
    RebuiltStroke::setResources(nullptr);
    const TiledImage& line = doc.currentLayer()->pixels;
    const double halfSpan = kHairSpreadShare * 50.0;
    const int below = 120 + static_cast<int>(std::lround((52.5 - 31.5) / 31.5 * halfSpan));
    EXPECT_GT(alphaOf(line, 160, below), 0);
    EXPECT_EQ(alphaOf(line, 160, 120), 0) << "nothing between the hairs";
}

// A hair whose path swings sideways or back as the stroke turns about it, the inner hair of a tight turn, is laid whole all the same, as
// the reference's is (it used to fade).
TEST(Bristles, AHairThatSwingsBackIsLaidWhole) {
    StampTip tip{20.0, 1.0, kEdgePresets - 1, 0.0};
    auto bristles = std::make_shared<Bristles>();
    bristles->hairs.push_back({1.0, 0.0});  // at the stroke's right
    tip.bristles = bristles;
    tip.bristleSpread = 20.0;
    tip.hairRadius = 2.0;
    StampWalk walk(tip);
    walk.begin(pen(0.0, 0.0, 1.0), {});
    std::vector<Stamp> stamps;
    const auto add = [&](double x, double y) {
        for (const Stamp& stamp : walk.add(pen(x, y, 1.0), {}))
            stamps.push_back(stamp);
    };
    for (double x = 10.0; x <= 40.0; x += 10.0)
        add(x, 0.0);
    add(42.0, 10.0);  // a tight turn to the right, toward the hair: it swings back
    for (double y = 20.0; y <= 120.0; y += 10.0)
        add(42.0, y);
    for (const Stamp& stamp : walk.end())
        stamps.push_back(stamp);
    int backwards = 0;
    for (std::size_t i = 1; i < stamps.size(); ++i) {
        const QPointF step = stamps[i].centre - stamps[i - 1].centre;
        for (const Stamp::HairDot& dot : *stamps[i].hairs) {
            const QPointF run(dot.dx - dot.fromX, dot.dy - dot.fromY);
            backwards += run.x() * step.x() + run.y() * step.y() < 0.0 ? 1 : 0;
            EXPECT_FLOAT_EQ(hairCoverage(stamps[i], dot.dx, dot.dy), 1.0f) << "stamp " << i;
        }
    }
    EXPECT_GT(backwards, 0) << "the turn swings the hair back";
}

namespace {

// A bristle map of `count` hairs spread over the map, the same every time.
std::shared_ptr<Bristles> manyHairs(std::size_t count) {
    auto bristles = std::make_shared<Bristles>();
    const auto side = static_cast<std::size_t>(std::ceil(std::sqrt(static_cast<double>(count))));
    for (std::size_t i = 0; i < count; ++i)
        bristles->hairs.push_back({2.0 * (static_cast<double>(i % side) + 0.5) / static_cast<double>(side) - 1.0,
                                   2.0 * (static_cast<double>(i / side) + 0.5) / static_cast<double>(side) - 1.0});
    return bristles;
}

// A straight stroke of a bristle tip `radius` px across its radius, `length` px long, its stamps in order; `fits` asked as
// StampWalk::setHairsFit says.
std::vector<Stamp> bristleWalk(std::size_t hairs, double radius, double length, std::function<bool(std::int64_t)> fits = {}) {
    StampTip tip{radius, 1.0, kEdgePresets - 1, 0.0};
    tip.bristles = manyHairs(hairs);
    tip.bristleSpread = radius;
    tip.hairRadius = 0.5;
    StampWalk walk(tip);
    walk.setHairsFit(std::move(fits));
    walk.begin(pen(0.0, 0.0, 1.0), {});
    std::vector<Stamp> stamps;
    for (double x = 10.0; x <= length; x += 10.0)
        for (const Stamp& stamp : walk.add(pen(x, 0.0, 1.0), {}))
            stamps.push_back(stamp);
    for (const Stamp& stamp : walk.end())
        stamps.push_back(stamp);
    return stamps;
}

}

// What a stamp holds for its hairs grows with the map's hairs, and its list of them is made at its size, not doubled as it grew.
TEST(Bristles, AStampHoldsMoreForMoreHairs) {
    std::int64_t before = 0;
    for (const std::size_t hairs : {std::size_t(10), std::size_t(100), std::size_t(1000)}) {
        const std::vector<Stamp> stamps = bristleWalk(hairs, 20.0, 100.0);
        ASSERT_GT(stamps.size(), 2u);
        const Stamp& stamp = stamps[stamps.size() / 2];
        EXPECT_EQ(stamp.hairs->capacity(), stamp.hairs->size());
        const std::int64_t bytes = hairBytesOf(stamp);
        EXPECT_GE(bytes, static_cast<std::int64_t>(hairs * sizeof(Stamp::HairDot)));
        EXPECT_GT(bytes, before) << hairs << " hairs";
        before = bytes;
    }
}

// Once the stroke's memory says the next stamp's hairs don't fit, that stamp and every later one take none, so they lay nothing: the
// stroke stops there. It's asked with what the stamp before held.
TEST(Bristles, StopsAddingHairsWhenFull) {
    std::vector<std::int64_t> asked;
    const std::vector<Stamp> stamps = bristleWalk(2000, 20.0, 4000.0, [&](std::int64_t bytes) {
        asked.push_back(bytes);
        return asked.size() < 3;
    });
    ASSERT_EQ(asked.size(), 3u) << "asked again until it said no, and never after";
    const auto refused = std::ranges::find_if(stamps, [](const Stamp& stamp) { return stamp.hairs->empty(); });
    ASSERT_NE(refused, stamps.end());
    ASSERT_NE(refused, stamps.begin());
    EXPECT_EQ(asked.back(), hairBytesOf(*(refused - 1))) << "the bytes the last stamp held";
    for (auto stamp = refused; stamp != stamps.end(); ++stamp) {
        EXPECT_TRUE(stamp->hairs->empty());
        EXPECT_FALSE(stamp->hairCells);
        EXPECT_EQ(hairBytesOf(*stamp), 0);
    }
}

// Between two looks the stamps make no more than kHairBytesBetweenLooks and one stamp's hairs: a lot of stamps can't run far past
// what the stroke may hold before it's looked at.
TEST(Bristles, HairsCheckedEarly) {
    int looks = 0;
    const std::vector<Stamp> stamps = bristleWalk(2000, 20.0, 4000.0, [&](std::int64_t) {
        ++looks;
        return true;
    });
    std::int64_t made = 0, most = 0;
    for (const Stamp& stamp : stamps) {
        made += hairBytesOf(stamp);
        most = std::max(most, hairBytesOf(stamp));
    }
    ASSERT_GT(made, 2 * kHairBytesBetweenLooks) << "a stroke long enough to look more than once";
    EXPECT_LE(made, (looks + 1) * (kHairBytesBetweenLooks + most));
}

// Hair Min: with Size on pressure a hair's width follows the size's pressure response, from Hair Min's share of its full width at
// no pressure to all of it at full; at Hair Min 100 %, or with Size off pressure, it keeps its full width.
TEST(Bristles, HairMinIsLightestWidth) {
    const auto hairRadiusAt = [](double pressure, double least, bool follows) {
        StampTip tip{20.0, 1.0, kEdgePresets - 1, 0.0};
        auto bristles = std::make_shared<Bristles>();
        bristles->hairs.push_back({1.0, 0.0});
        tip.bristles = bristles;
        tip.bristleSpread = 20.0;
        tip.hairRadius = 2.0;
        tip.hairLeast = least;
        tip.hairFollowsPressure = follows;
        tip.hairSensitivity = 100;  // a straight response
        StampWalk walk(tip);
        walk.begin(pen(0.0, 0.0, pressure), {});
        std::vector<Stamp> stamps;
        for (double x = 10.0; x <= 60.0; x += 10.0)
            for (const Stamp& stamp : walk.add(pen(x, 0.0, pressure), {}))
                stamps.push_back(stamp);
        EXPECT_FALSE(stamps.empty());
        return stamps.empty() ? 0.0f : stamps[stamps.size() / 2].hairRadius;
    };
    EXPECT_FLOAT_EQ(hairRadiusAt(1.0, 0.0, true), 2.0f) << "full width at full pressure";
    EXPECT_FLOAT_EQ(hairRadiusAt(0.5, 0.0, true), 1.0f);
    EXPECT_FLOAT_EQ(hairRadiusAt(0.5, 0.5, true), 1.5f) << "half way from Hair Min's share to the whole";
    EXPECT_FLOAT_EQ(hairRadiusAt(0.5, 1.0, true), 2.0f) << "at 100 % the hairs keep their width";
    EXPECT_FLOAT_EQ(hairRadiusAt(0.5, 0.0, false), 2.0f) << "Size off pressure: Hair Min does nothing";
}

// Direction: Auto turns the bristle map with the stroke, its right to the stroke's right; None keeps it as for a stroke going
// right, whichever way the stroke goes. A hair at the map's right, on a stroke going down the canvas.
TEST(Bristles, DirectionNoneFacesRight) {
    const auto hairAt = [](bool turns) {
        StampTip tip{20.0, 1.0, kEdgePresets - 1, 0.0};
        auto bristles = std::make_shared<Bristles>();
        bristles->hairs.push_back({1.0, 0.0});
        tip.bristles = bristles;
        tip.bristleSpread = 20.0;
        tip.hairRadius = 2.0;
        tip.hairWay = turns ? StampTip::HairWay::AlongStroke : StampTip::HairWay::Fixed;
        StampWalk walk(tip);
        walk.begin(pen(0.0, 0.0, 1.0), {});
        std::vector<Stamp> stamps;
        for (double y = 10.0; y <= 60.0; y += 10.0)
            for (const Stamp& stamp : walk.add(pen(0.0, y, 1.0), {}))
                stamps.push_back(stamp);
        EXPECT_FALSE(stamps.empty());
        const Stamp::HairDot dot = stamps.empty() ? Stamp::HairDot{} : stamps[stamps.size() / 2].hairs->front();
        return QPointF(dot.dx, dot.dy);
    };
    const QPointF autoWay = hairAt(true), none = hairAt(false);
    EXPECT_NEAR(autoWay.x(), -20.0, 1e-3) << "going down, the stroke's right is the canvas's left";
    EXPECT_NEAR(autoWay.y(), 0.0, 1e-3);
    EXPECT_NEAR(none.x(), 0.0, 1e-3);
    EXPECT_NEAR(none.y(), 20.0, 1e-3) << "as for a stroke going right: the map's right down the canvas";
}

namespace {

// A walk's stamps along `points`, its hairs at `hairs` in the map (halves of its span), spread 20 px and 2 px across, set by `adjust`;
// each sample made by `sample`.
std::vector<Stamp> hairWalk(const std::vector<Hair>& hairs, const std::vector<QPointF>& points,
                            const std::function<void(StampTip&)>& adjust, const std::function<InputSample(QPointF, std::size_t)>& sample) {
    StampTip tip{20.0, 1.0, kEdgePresets - 1, 0.0};
    auto bristles = std::make_shared<Bristles>();
    bristles->hairs = hairs;
    tip.bristles = bristles;
    tip.bristleSpread = 20.0;
    tip.hairRadius = 2.0;
    adjust(tip);
    StampWalk walk(tip);
    walk.begin(sample(points.front(), 0), {});
    std::vector<Stamp> stamps;
    for (std::size_t i = 1; i < points.size(); ++i)
        for (const Stamp& stamp : walk.add(sample(points[i], i), {}))
            stamps.push_back(stamp);
    for (const Stamp& stamp : walk.end())
        stamps.push_back(stamp);
    return stamps;
}

InputSample plainSample(QPointF at, std::size_t) {
    return pen(at.x(), at.y(), 1.0);
}

}

// Pen Direction: the map's top points the way the pen leans, whichever way the stroke goes; a pen with no lean, or a mouse, lays
// it as None. A hair at the map's right, on a stroke going right, the pen leaning down the canvas.
TEST(Bristles, PenDirectionFollowsLean) {
    std::vector<QPointF> points;
    for (double x = 0.0; x <= 60.0; x += 10.0)
        points.emplace_back(x, 0.0);
    const auto hairOf = [&](double tiltY) {
        const std::vector<Stamp> stamps = hairWalk(
            {{1.0, 0.0}}, points, [](StampTip& t) { t.hairWay = StampTip::HairWay::WithPen; },
            [&](QPointF at, std::size_t) {
                InputSample s = pen(at.x(), at.y(), 1.0);
                s.tiltY = tiltY;
                return s;
            });
        EXPECT_FALSE(stamps.empty());
        const Stamp::HairDot dot = stamps[stamps.size() / 2].hairs->back();
        return QPointF(dot.dx, dot.dy);
    };
    const QPointF leaning = hairOf(30.0), upright = hairOf(0.0);
    EXPECT_NEAR(leaning.x(), -20.0, 1e-3) << "the map's top down the canvas: its right is the canvas's left";
    EXPECT_NEAR(leaning.y(), 0.0, 1e-3);
    EXPECT_NEAR(upright.x(), 0.0, 1e-3) << "no lean: as None";
    EXPECT_NEAR(upright.y(), 20.0, 1e-3);
}

// Auto on a tight turn: a hair's run from its last place is split into pieces that turn the map kHairMostTurnStep at the most,
// so the turn's hairs stay smooth; with Detect Turn a corner far sharper than the stroke has been turning starts them afresh instead,
// no run from before.
TEST(Bristles, CornersSwingOrRestart) {
    std::vector<QPointF> points;
    for (double x = 0.0; x <= 100.0; x += 10.0)
        points.emplace_back(x, 0.0);
    for (double y = 10.0; y <= 100.0; y += 10.0)
        points.emplace_back(100.0, y);
    const auto corner = [&](bool detect) {
        const std::vector<Stamp> stamps = hairWalk({{1.0, 0.0}}, points, [&](StampTip& t) { t.hairDetectTurn = detect; }, plainSample);
        std::size_t most = 0, fresh = 0;
        for (std::size_t i = 1; i < stamps.size(); ++i) {
            most = std::max(most, stamps[i].hairs->size());
            for (const Stamp::HairDot& dot : *stamps[i].hairs)
                fresh += dot.dx == dot.fromX && dot.dy == dot.fromY ? 1 : 0;
        }
        return std::pair{most, fresh};
    };
    const auto [swingPieces, swingFresh] = corner(false);
    const auto [turnPieces, turnFresh] = corner(true);
    EXPECT_GT(swingPieces, 10u) << "a quarter turn in pieces of 5 degrees at the most";
    EXPECT_EQ(swingFresh, 0u);
    EXPECT_EQ(turnFresh, 1u) << "afresh once, at the corner";
    EXPECT_EQ(turnPieces, 1u);
}

// Detect Turn on a hairpin: the hairs end where the bend is caught, cut off, and lay nothing round it, the map not sweeping round;
// past it they start afresh. Off, they swing round it.
TEST(Bristles, OnAHairpinDetectTurnCutsTheHairsOff) {
    std::vector<QPointF> points;
    for (double x = 0.0; x <= 100.0; x += 5.0)
        points.emplace_back(x, 0.0);
    for (int a = 1; a < 12; ++a) {  // a half turn of radius 7 px, down and back
        const double angle = std::numbers::pi / 2.0 - std::numbers::pi * a / 12.0;
        points.emplace_back(100.0 + 7.0 * std::cos(angle), 7.0 - 7.0 * std::sin(angle));
    }
    for (double x = 100.0; x >= 0.0; x -= 5.0)
        points.emplace_back(x, 14.0);
    const auto bare = [&](bool detect) {
        const std::vector<Stamp> stamps = hairWalk({{1.0, 0.0}}, points, [&](StampTip& t) { t.hairDetectTurn = detect; }, plainSample);
        return std::count_if(stamps.begin(), stamps.end(), [](const Stamp& s) { return s.hairs->empty(); });
    };
    EXPECT_GT(bare(true), 0) << "nothing laid round the bend";
    EXPECT_EQ(bare(false), 0);
}

// Randomize: each hair wanders about its place, the map's middle most and its edge not at all; the wander is new each stroke,
// set by where and when it lands, so a stroke replays the same.
TEST(Bristles, RandomizeIsPerStroke) {
    std::vector<QPointF> points;
    for (double x = 0.0; x <= 400.0; x += 10.0)
        points.emplace_back(x, 0.0);
    const auto acrossOf = [&](std::uint64_t landedAt) {
        const std::vector<Stamp> stamps = hairWalk(
            {{0.0, 0.0}, {1.0, 0.0}}, points, [](StampTip& t) { t.hairWander = 1.0; },
            [&](QPointF at, std::size_t i) {
                InputSample s = pen(at.x(), at.y(), 1.0);
                s.timestampMs = landedAt + 8 * i;
                return s;
            });
        std::vector<std::pair<double, double>> across;  // the middle hair's and the edge hair's, down the canvas from the stamp
        across.reserve(stamps.size());
        for (const Stamp& stamp : stamps)
            across.emplace_back(stamp.hairs->front().dy, stamp.hairs->back().dy);
        return across;
    };
    const auto first = acrossOf(1000), again = acrossOf(1000), other = acrossOf(5000);
    double most = 0.0;
    for (const auto& [middle, edge] : first) {
        most = std::max(most, std::abs(middle));
        EXPECT_NEAR(edge, 20.0, 1e-3) << "the edge hair stays in its place";
    }
    EXPECT_GT(most, 0.1) << "the middle hair wanders";
    EXPECT_LE(most, 20.0 * 0.025 + 1e-6) << "by kHairWanderMost of half the span at the most";
    EXPECT_EQ(first, again) << "the same stroke, landed at the same time, replays the same";
    EXPECT_NE(first, other) << "painted again, it wanders anew";
}

namespace {

// A brush shape of the user's own, light where it paints, `light(x, y)` 0 to 255 over a picture `side` px a side.
void writeShape(const QString& folder, const QString& name, int side, const std::function<int(int, int)>& light) {
    QImage picture(side, side, QImage::Format_Grayscale8);
    for (int y = 0; y < side; ++y)
        for (int x = 0; x < side; ++x)
            picture.setPixel(x, y, qRgb(light(x, y), light(x, y), light(x, y)));
    ASSERT_TRUE(QDir().mkpath(folder + QStringLiteral("/forms/shapes")));
    ASSERT_TRUE(picture.save(folder + QStringLiteral("/forms/shapes/") + name + QStringLiteral(".png")));
}

// A Pencil stroke on a 320 x 240 canvas with a brush shape, its settings changed by `change`.
TiledImage shapedPencil(const QString& form, const std::function<void(BrushSettings&)>& change, const std::vector<QPointF>& points) {
    Document doc(QSize(320, 240), Qt::white);
    BrushSettings settings = defaultSettings(ToolType::Pencil);
    settings.size = 400;  // tenths of a pixel
    settings.pressureSize = false;
    settings.form = form;
    settings.shapeAngleControl = 0;
    change(settings);
    StrokeController stroke(&doc);
    InputSample first = pen(points.front().x(), points.front().y(), 1.0);
    if (points.size() == 1)
        first.kind = PointerKind::Mouse;
    EXPECT_TRUE(stroke.begin(first, Qt::black, settings));
    for (std::size_t i = 1; i < points.size(); ++i)
        stroke.add(pen(points[i].x(), points[i].y(), 1.0));
    stroke.finish();
    return doc.currentLayer()->pixels;
}

double alphaShare(const TiledImage& image, int x, int y) {
    return image.pixel(x, y)[3] / double(kChannelOne);
}

std::vector<QPointF> levelLine() {
    std::vector<QPointF> points;
    for (int x = 40; x <= 280; x += 8)
        points.emplace_back(x + 0.5, 120.5);
    return points;
}

}

// A brush shape's own settings paint: its opacity is Dens. times the tool's Density, Scaling sizes it against the tip, and its
// stamps go its Spacing of the size apart.
TEST(BrushShapes, DensityScalingAndSpacingAreItsOwn) {
    QTemporaryDir folder;
    writeShape(folder.path(), QStringLiteral("Square"), 64, [](int, int) { return 255; });
    writeShape(folder.path(), QStringLiteral("Bar"), 64, [](int x, int) { return x >= 30 && x < 34 ? 255 : 0; });
    const BrushResourceLibrary library(folder.path());
    RebuiltStroke::setResources(&library);
    const QPointF middle(160.5, 120.5);
    const TiledImage half = shapedPencil(QStringLiteral("Square"), [](BrushSettings& s) { s.shapeDensity = 50; }, {middle});
    const TiledImage quarter = shapedPencil(QStringLiteral("Square"),
                                            [](BrushSettings& s) {
                                                s.shapeDensity = 50;
                                                s.density = 50;
                                            },
                                            {middle});
    const TiledImage scaled = shapedPencil(QStringLiteral("Square"), [](BrushSettings& s) { s.shapeScaling = 150; }, {middle});
    const TiledImage bars = shapedPencil(QStringLiteral("Bar"), [](BrushSettings& s) { s.shapeSpacing = 50; }, levelLine());
    RebuiltStroke::setResources(nullptr);
    EXPECT_NEAR(alphaShare(half, 160, 120), 0.5, 2.0 / 255.0);
    EXPECT_NEAR(alphaShare(quarter, 160, 120), 0.25, 2.0 / 255.0);
    const auto across = [](const TiledImage& image) {
        int painted = 0;
        for (int x = 0; x < 320; ++x)
            painted += alphaShare(image, x, 120) > 0.5 ? 1 : 0;
        return painted;
    };
    EXPECT_NEAR(across(half), 40, 1);
    EXPECT_NEAR(across(scaled), 60, 1);
    // A bar every 20 px, half the 40 px size: the row between them holds runs of paint as many as the stamps.
    int runs = 0;
    for (int x = 80; x < 240; ++x)
        runs += alphaShare(bars, x, 120) > 0.5 && alphaShare(bars, x - 1, 120) <= 0.5 ? 1 : 0;
    EXPECT_EQ(runs, 8);
}

// A stamp much smaller than its picture reads the halved copies: a picture of single-pixel checks, 256 px, on a 40 px click is
// an even grey, where reading the picture itself picks checks and leaves a pattern. HQ Down Scaling averages it too.
TEST(BrushShapes, ASmallStampReadsTheHalvedCopies) {
    QTemporaryDir folder;
    writeShape(folder.path(), QStringLiteral("Checks"), 256, [](int x, int y) { return (x + y) % 2 == 0 ? 255 : 0; });
    const BrushResourceLibrary library(folder.path());
    RebuiltStroke::setResources(&library);
    const QPointF middle(160.5, 120.5);
    const TiledImage blended = shapedPencil(QStringLiteral("Checks"), [](BrushSettings&) {}, {middle});
    const TiledImage fine = shapedPencil(QStringLiteral("Checks"), [](BrushSettings& s) { s.shapeHighQuality = true; }, {middle});
    RebuiltStroke::setResources(nullptr);
    for (const TiledImage* image : {&blended, &fine})
        for (int y = 110; y <= 130; ++y)
            for (int x = 150; x <= 170; ++x)
                EXPECT_NEAR(alphaShare(*image, x, y), 0.5, 3.0 / 255.0) << x << ", " << y;
}

// The jitters are random but the same on every replay of a stroke: each stamp turned, sized and moved at random.
TEST(BrushShapes, ItsJittersReplayTheSame) {
    QTemporaryDir folder;
    writeShape(folder.path(), QStringLiteral("Bar"), 64, [](int x, int) { return x >= 30 && x < 34 ? 255 : 0; });
    const BrushResourceLibrary library(folder.path());
    RebuiltStroke::setResources(&library);
    const auto jittered = [](BrushSettings& s) {
        s.shapeAngleJitter = 100;
        s.shapeSizeJitter = 25;
        s.shapeScattering = 15;
    };
    const TiledImage first = shapedPencil(QStringLiteral("Bar"), jittered, levelLine());
    const TiledImage again = shapedPencil(QStringLiteral("Bar"), jittered, levelLine());
    const TiledImage plain = shapedPencil(QStringLiteral("Bar"), [](BrushSettings&) {}, levelLine());
    RebuiltStroke::setResources(nullptr);
    int same = 0, moved = 0;
    for (int y = 60; y < 180; ++y)
        for (int x = 0; x < 320; ++x) {
            same += first.pixel(x, y) == again.pixel(x, y) ? 1 : 0;
            moved += first.pixel(x, y) != plain.pixel(x, y) ? 1 : 0;
        }
    EXPECT_EQ(same, 120 * 320);
    EXPECT_GT(moved, 1000);
}

// A hair is a run from where it was at the stamp before to where it is, so it stays a line however far apart the stamps go.
TEST(Bristles, AHairRunsOnFromItsLastPlace) {
    Stamp stamp;
    stamp.hairRadius = 2.0f;
    auto dots = std::make_shared<std::vector<Stamp::HairDot>>();
    dots->push_back({0.0f, 0.0f, -10.0f, 0.0f});
    stamp.hairs = dots;
    EXPECT_FLOAT_EQ(hairCoverage(stamp, -5.0f, 0.0f), 1.0f) << "half way along its run";
    EXPECT_FLOAT_EQ(hairCoverage(stamp, -5.0f, 3.0f), 0.0f) << "past its edge";
    EXPECT_FLOAT_EQ(hairCoverage(stamp, -5.0f, 2.0f), 0.5f) << "on its edge, half";
}

namespace {

using TilePixels = std::map<std::pair<int, int>, std::vector<Channel>>;

TilePixels tilePixels(const TiledImage& image) {
    TilePixels tiles;
    for (const auto& [coord, tile] : image.tiles())
        tiles[{coord.x, coord.y}] = std::vector<Channel>(tile->px.begin(), tile->px.end());
    return tiles;
}

// A bristle stroke of `tool` over paint: a plain Pencil line laid first, then the bristle stroke wandering across it and partly off the
// canvas from a place `seed` picks, its pressure coming and going so its stamps and hairs change size. With the transparent colour, it
// takes the paint away. Its layer's tiles.
TilePixels wanderingBristleStroke(ToolType tool, const QString& map, double sizePx, int hair, bool clearColour, std::uint32_t seed) {
    constexpr QSize kCanvas(480, 360);
    constexpr int kSamples = 40;
    constexpr double kLongestStep = 14.0, kMostTurn = 0.6, kLeastPressure = 0.05;  // px, radians, of 1
    Document doc(kCanvas, Qt::white);
    {
        BrushSettings line = defaultSettings(ToolType::Pencil);
        line.size = 600;  // tenths of a pixel
        StrokeController under(&doc);
        EXPECT_TRUE(under.begin(pen(20.0, 180.0, 1.0), Qt::darkRed, line));
        for (double x = 30.0; x <= 460.0; x += 10.0)
            under.add(pen(x, 180.0 + 60.0 * std::sin(x / 50.0), 1.0));
        under.finish();
    }
    BrushSettings settings = defaultSettings(tool);
    settings.size = static_cast<int>(std::lround(sizePx * 10.0));
    settings.form = map;
    settings.bristleSize = hair;
    std::mt19937 random(seed);
    std::uniform_real_distribution<double> place(-40.0, 520.0), step(0.5, kLongestStep), turn(-kMostTurn, kMostTurn),
        pressure(kLeastPressure, 1.0);
    QPointF at(place(random), place(random) * kCanvas.height() / kCanvas.width());
    double heading = turn(random) * 5.0;
    StrokeController stroke(&doc);
    EXPECT_TRUE(
        stroke.begin(pen(at.x(), at.y(), pressure(random)), clearColour ? QColor(Qt::transparent) : QColor(Qt::darkBlue), settings));
    for (int i = 1; i < kSamples; ++i) {
        heading += turn(random);
        const double length = step(random);
        at += QPointF(length * std::cos(heading), length * std::sin(heading));
        stroke.add(pen(at.x(), at.y(), pressure(random)));
    }
    stroke.finish();
    return tilePixels(doc.currentLayer()->pixels);
}

struct BristleTip {
    double sizePx;
    int hair;
};
// A stamp a few pixels across with the widest hairs, a middle size with the thinnest, and 150 px, the size the pen lagged at, at the
// starting Hair.
constexpr std::array<BristleTip, 3> kRowBristleTips = {{{9.5, 100}, {60.0, 1}, {150.0, kHairStart}}};

}

// A bristle map's dab laid a row at a time, each pixel with only the stamps whose hairs cover it, gives every channel of
// every tile the same bits as laid a pixel at a time with every stamp: on the Brush, Water Color and the Marker's transparent colour,
// which lays through the same rows, with each map, thin and wide stamps, thin and thick hairs, over paint and off the canvas's edges.
TEST(Bristles, RowsMatchSingleHairs) {
    static QTemporaryDir folder;
    static const BrushResourceLibrary library(folder.path());
    RebuiltStroke::setResources(&library);
    std::uint32_t seed = 1;
    for (const auto& [tool, clear] : {std::pair{ToolType::Brush, false}, {ToolType::WaterColor, false}, {ToolType::Marker, true}})
        for (const QString& map : {QStringLiteral("Round Bristle"), QStringLiteral("Sparse Bristle"), QStringLiteral("Flat Bristle")})
            for (const BristleTip& tip : kRowBristleTips) {
                ++seed;
                setHairsOnePixelAtATime(true);
                const TilePixels oneAtATime = wanderingBristleStroke(tool, map, tip.sizePx, tip.hair, clear, seed);
                setHairsOnePixelAtATime(false);
                const TilePixels byRows = wanderingBristleStroke(tool, map, tip.sizePx, tip.hair, clear, seed);
                SCOPED_TRACE(testing::Message() << qPrintable(toolTypeKey(tool)) << ", " << qPrintable(map) << ", " << tip.sizePx
                                                << " px, Hair " << tip.hair << ", seed " << seed);
                ASSERT_FALSE(oneAtATime.empty());
                EXPECT_TRUE(byRows == oneAtATime);
            }
    RebuiltStroke::setResources(nullptr);
}

// The Marker's own colour, laid a pen event at a time (layEvent), takes the same rows of hairs' coverage, each pixel asking only the
// stamps whose hairs cover it: every channel of every tile has the same bits as with each stamp asking hairCoverage at every pixel it
// reaches. With the event's eight pixels at once and a pixel at a time (setGridOnePixelAtATime), each map, thin and wide stamps, thin
// and thick hairs, over paint and off the canvas's edges.
TEST(Bristles, MarkerRowsMatchSingle) {
    static QTemporaryDir folder;
    static const BrushResourceLibrary library(folder.path());
    RebuiltStroke::setResources(&library);
    std::uint32_t seed = 1;
    for (const QString& map : {QStringLiteral("Round Bristle"), QStringLiteral("Sparse Bristle"), QStringLiteral("Flat Bristle")})
        for (const BristleTip& tip : kRowBristleTips)
            for (const bool eightAtOnce : {true, false}) {
                ++seed;
                setGridOnePixelAtATime(!eightAtOnce);
                setHairsOnePixelAtATime(true);
                const TilePixels oneAtATime = wanderingBristleStroke(ToolType::Marker, map, tip.sizePx, tip.hair, false, seed);
                setHairsOnePixelAtATime(false);
                const TilePixels byRows = wanderingBristleStroke(ToolType::Marker, map, tip.sizePx, tip.hair, false, seed);
                setGridOnePixelAtATime(false);
                SCOPED_TRACE(testing::Message() << qPrintable(map) << ", " << tip.sizePx << " px, Hair " << tip.hair
                                                << (eightAtOnce ? ", eight at once" : ", a pixel at a time") << ", seed " << seed);
                ASSERT_FALSE(oneAtATime.empty());
                EXPECT_TRUE(byRows == oneAtATime);
            }
    RebuiltStroke::setResources(nullptr);
}

namespace {

// Blot maps of a painter's own, made here: small and sharp, random greys in blocks with white, black and the greys next to them, laid
// unsoftened (Sharpen); and larger and soft, smooth waves that run past white and black and are held there.
QImage sharpBlotMap() {
    constexpr QSize kSize(37, 23);
    constexpr std::array<int, 6> kEnds{0, 1, 2, 253, 254, 255};
    constexpr int kBlock = 3;  // px of the map each random grey fills
    std::mt19937 random(37);
    std::uniform_int_distribution<int> grey(0, 255);
    QImage map(kSize, QImage::Format_Grayscale8);
    for (int y = 0; y < kSize.height(); y += kBlock)
        for (int x = 0; x < kSize.width(); x += kBlock) {
            const int level = grey(random) < 128 ? grey(random) : kEnds[static_cast<std::size_t>(grey(random)) % kEnds.size()];
            for (int v = y; v < std::min(y + kBlock, kSize.height()); ++v)
                for (int u = x; u < std::min(x + kBlock, kSize.width()); ++u)
                    map.setPixel(u, v, qRgb(level, level, level));
        }
    return map;
}

QImage softBlotMap() {
    constexpr QSize kSize(96, 80);
    constexpr double kWaves = 1.6;  // how far past white and black the waves run, in their own height: held at both
    QImage map(kSize, QImage::Format_Grayscale8);
    for (int y = 0; y < kSize.height(); ++y)
        for (int x = 0; x < kSize.width(); ++x) {
            const double wave =
                std::sin(x * 2.0 * std::numbers::pi / kSize.width()) * std::cos(y * 4.0 * std::numbers::pi / kSize.height());
            const int level = std::clamp(static_cast<int>(std::lround(127.5 + 127.5 * kWaves * wave)), 0, 255);
            map.setPixel(x, y, qRgb(level, level, level));
        }
    return map;
}

const QString kSharpBlots = QStringLiteral("Test Sharp Blots");
const QString kSoftBlots = QStringLiteral("Test Soft Blots");

struct BlotMarker {
    QString map;
    double sizePx;
    int edge;  // the Shape, 0 the softest
    bool overPaint;
    int samples = 10;  // pen events
};

// The Marker with a blot map, wandering partly off a canvas a little larger than itself with its pressure coming and going, Blending
// following it, on an empty layer or over lines of paint: its layer's tiles.
TilePixels wanderingBlotMarker(const BlotMarker& marker, std::uint32_t seed) {
    constexpr double kCanvasPerSize = 1.3, kStepPerSize = 0.08, kLeastPressure = 0.2;  // of the tip's size, of 1
    const int side = static_cast<int>(marker.sizePx * kCanvasPerSize);
    Document doc(QSize(side, side), Qt::white);
    if (marker.overPaint) {
        BrushSettings line = defaultSettings(ToolType::Pencil);
        line.size = static_cast<int>(std::lround(marker.sizePx * 2.0));  // tenths of a pixel: a fifth of the Marker
        for (const auto& [colour, y] : {std::pair{QColor(Qt::darkRed), 0.3}, {QColor(Qt::darkGreen), 0.55}, {QColor(Qt::yellow), 0.8}}) {
            StrokeController under(&doc);
            EXPECT_TRUE(under.begin(pen(0.0, side * y, 1.0), colour, line));
            under.add(pen(side, side * (1.0 - y), 1.0));
            under.finish();
        }
    }
    BrushSettings settings = defaultSettings(ToolType::Marker);
    settings.size = static_cast<int>(std::lround(marker.sizePx * 10.0));
    settings.form = marker.map;
    settings.formStrength = 55;
    settings.formScale = 180;
    settings.formSharpen = marker.map == kSharpBlots;
    settings.edge = marker.edge;
    settings.blending = 60;
    settings.pressureBlending = true;
    settings.pressureSize = true;
    settings.minSize = 30;
    std::mt19937 random(seed);
    std::uniform_real_distribution<double> place(0.1 * side, 0.9 * side), turn(-1.0, 1.0), pressure(kLeastPressure, 1.0);
    QPointF at(place(random), place(random));
    double heading = turn(random) * 3.0;
    StrokeController stroke(&doc);
    EXPECT_TRUE(stroke.begin(pen(at.x(), at.y(), pressure(random)), QColor(Qt::darkBlue), settings));
    for (int i = 1; i < marker.samples; ++i) {
        heading += turn(random);
        at += QPointF(std::cos(heading), std::sin(heading)) * (marker.sizePx * kStepPerSize);
        stroke.add(pen(at.x(), at.y(), pressure(random)));
    }
    stroke.finish();
    return tilePixels(doc.currentLayer()->pixels);
}

}

// The Marker with a blot map reads the map once a pixel, settles sure stamps from their squared distance and lays a whole one's kept
// numbers; asking formedMark for every stamp at every pixel instead gives every channel of every tile the same bits. With maps of a
// painter's own, sharp and soft, and one of Doodlebold's own; every Shape at 200 px (the 1st and 2nd lay a stamp a dab, the 3rd and
// 4th up to 8 and 10), the 5th and the 2nd at 500 and 1000 px; on an empty layer and over paint.
TEST(FormedDabs, MarkerShortcutsMatch) {
    static QTemporaryDir folder;
    static BrushResourceLibrary library(folder.path());
    ASSERT_TRUE(
        library.add({{ResourceKind::BlotMap, kSharpBlots, sharpBlotMap()}, {ResourceKind::BlotMap, kSoftBlots, softBlotMap()}}).ok());
    RebuiltStroke::setResources(&library);
    const QString builtIn = QStringLiteral("Blots");
    constexpr int kSoft = 1, kFifth = 4;
    const int events = thread_check::rounds(BlotMarker{}.samples, 2);
    std::vector<BlotMarker> markers;
    for (const QString& map : {kSharpBlots, kSoftBlots, builtIn})
        for (int edge = 0; edge < kEdgePresets; ++edge)
            for (const bool overPaint : {false, true})
                markers.push_back({map, 200.0, edge, overPaint, events});
    markers.push_back({kSharpBlots, 500.0, kFifth, false, events});
    markers.push_back({kSoftBlots, 500.0, kSoft, true, events});
    markers.push_back({builtIn, 500.0, kFifth, true, events});
    // At 1000 px, where asking every stamp is slow, shorter strokes: the soft Shapes lay more stamps a pixel. Not in the thread check, where
    // the two take 48 s: the workers share out the dabs of every size here alike, from 200 px.
    constexpr int kShortStroke = 5, kShorterStroke = 3;  // pen events
    if (!thread_check::kRunning) {
        markers.push_back({kSharpBlots, 1000.0, kFifth, true, kShortStroke});
        markers.push_back({kSoftBlots, 1000.0, kSoft, false, kShorterStroke});
    }
    std::uint32_t seed = 1;
    for (const BlotMarker& marker : markers) {
        ++seed;
        SCOPED_TRACE(testing::Message() << qPrintable(marker.map) << ", " << marker.sizePx << " px, Shape " << marker.edge + 1
                                        << (marker.overPaint ? ", over paint" : ", on an empty layer") << ", seed " << seed);
        ASSERT_TRUE(library.form(marker.map));
        DabPainter::setMarkerShortcutsForTesting(false);
        const TilePixels everyStamp = wanderingBlotMarker(marker, seed);
        DabPainter::setMarkerShortcutsForTesting(true);
        const TilePixels shortcuts = wanderingBlotMarker(marker, seed);
        ASSERT_FALSE(everyStamp.empty());
        EXPECT_TRUE(shortcuts == everyStamp);
        if (marker.sizePx == 200.0 && !marker.overPaint) {  // the map is the one asked for: the stroke isn't the round Marker's
            BlotMarker round = marker;
            round.map = BrushResourceLibrary::kSimpleCircle;
            EXPECT_FALSE(wanderingBlotMarker(round, seed) == shortcuts);
        }
    }
    RebuiltStroke::setResources(nullptr);
}

namespace {

const QString kFlatBlots = QStringLiteral("Test Flat Blots");

// A blot map that is black everywhere: it eats nothing, so each stamp's blot is its cone through the window alone.
QImage flatBlotMap() {
    constexpr int kSide = 16;  // px
    QImage map(kSide, kSide, QImage::Format_Grayscale8);
    map.fill(Qt::black);
    return map;
}

// A level line of `settings` at full pressure across `layer`'s middle, from a tenth of its width to nine tenths, on an empty layer or
// over `ground`: the layer it leaves.
TiledImage stroked(const BrushSettings& settings, const QSize& layer, const QColor& ground = QColor()) {
    constexpr double kFrom = 0.1, kAcross = 0.8;  // of the layer's width
    constexpr int kEvents = 20;  // pen events after the first
    Document doc(layer, Qt::white);
    if (ground.isValid())
        EXPECT_TRUE(doc.fillLayer(doc.currentLayerId(), ground));
    StrokeController stroke(&doc);
    const double middle = layer.height() / 2.0 + 0.5;  // a pixel's centre
    EXPECT_TRUE(stroke.begin(pen(layer.width() * kFrom, middle, 1.0), QColor(Qt::blue), settings));
    for (int i = 1; i <= kEvents; ++i)
        stroke.add(pen(layer.width() * (kFrom + kAcross * i / kEvents), middle, 1.0));
    stroke.finish();
    return doc.currentLayer()->pixels;
}

// How far from the line's middle row its stroke lays anything, at most, over the middle fifth of its length.
int reachAcross(const TiledImage& layer) {
    const QRect r = layer.rect();
    const int middle = r.height() / 2;
    int reach = 0;
    for (int x = r.width() * 2 / 5; x < r.width() * 3 / 5; ++x)
        for (int y = 0; y < r.height(); ++y)
            if (layer.pixel(x, y)[3] > 0)
                reach = std::max(reach, std::abs(y - middle));
    return reach;
}

class BlotLibrary {
public:
    BlotLibrary() : m_library(m_folder.path()) {
        EXPECT_TRUE(m_library.add({{ResourceKind::BlotMap, kFlatBlots, flatBlotMap()}}).ok());
        RebuiltStroke::setResources(&m_library);
    }
    ~BlotLibrary() { RebuiltStroke::setResources(nullptr); }

private:
    QTemporaryDir m_folder;
    BrushResourceLibrary m_library;
};

}

// The Marker with a blot map isn't held inside its round stamp on the soft Shapes: with a form that stamp is a hard disc of the
// nominal radius, and the blot's cone reaches half as far again past it. A map that eats nothing leaves the cone, whose Marker window
// (from 0.05 of it) lays to 0.95 of its reach, 1.5 nominal radii. The Brush keeps its hold: with the map it lays no farther than its
// round stamp does without one.
TEST(FormedDabs, MarkerMapReachesPast) {
    const BlotLibrary library;
    constexpr int kSecondShape = 1;
    constexpr double kNominal = 50.0;  // px: the tip's radius
    constexpr double kConeReach = 1.5, kWindowFoot = 0.05;  // nominal radii; of the cone (StampForm.cpp's kBlotConeReach, kMixingBlotFoot)
    const QSize layer(600, 240);
    BrushSettings marker = defaultSettings(ToolType::Marker);
    marker.size = static_cast<int>(std::lround(kNominal * 2.0 * 10.0));  // tenths of a pixel across
    marker.edge = kSecondShape;
    marker.form = kFlatBlots;
    const int markerReach = reachAcross(stroked(marker, layer));
    EXPECT_GT(markerReach, kNominal * (1.0 + kConeReach) / 2.0) << "well past the disc";
    constexpr double kRounding = 1.0;  // px: the line's middle a pixel's centre, its reach counted in whole rows
    EXPECT_LE(markerReach, kNominal * kConeReach * (1.0 - kWindowFoot) + kRounding) << "no farther than the cone through the window";
    // the Brush's map strength at which the picture starts to reach into the body (kBrushBlotBodyFrom): below it, only the outline
    constexpr int kBodyFromStrength = 25;
    BrushSettings brush = defaultSettings(ToolType::Brush);
    brush.size = marker.size;
    brush.edge = kSecondShape;
    brush.formStrength = kBodyFromStrength;
    brush.form = kFlatBlots;
    BrushSettings roundBrush = brush;
    roundBrush.form = BrushResourceLibrary::kSimpleCircle;
    const int brushReach = reachAcross(stroked(brush, layer));
    EXPECT_GT(brushReach, 0);
    EXPECT_LE(brushReach, reachAcross(stroked(roundBrush, layer))) << "the Brush's map is held inside its round stamp";
}

// Over opaque paint the Marker with a blot map shows what's under a pixel it covers in part, tinted toward its colour as far as it
// covers it: as far as the same stroke's alpha on an empty layer goes toward its body's. At full pressure a pixel it covers wholly
// takes its colour, and on an empty layer every pixel it lays is its colour straight, as before. At Blending 0 and full pressure it
// carries its own blue over the paint and the empty layer alike.
TEST(FormedDabs, MarkerMapShowsUnder) {
    const BlotLibrary library;
    constexpr int kSecondShape = 1;
    constexpr double kNominal = 50.0;  // px: the tip's radius
    // How far a partly covered pixel's channel may be from the ground's share toward the blue, of a channel's range: the body's
    // opacity climbs toward its top without quite reaching it, so its alpha on the empty layer stands for the top a little short.
    constexpr double kShareTolerance = 0.004;
    constexpr double kPartlyFrom = 0.05, kPartlyTo = 0.95;  // of the body's alpha: the pixels counted as covered in part
    constexpr int kLeastPartly = 1000;  // pixels: enough of the rim to have been looked at
    const QSize layer(600, 240);
    BrushSettings settings = defaultSettings(ToolType::Marker);
    settings.size = static_cast<int>(std::lround(kNominal * 2.0 * 10.0));  // tenths of a pixel across
    settings.edge = kSecondShape;
    settings.blending = 0;
    settings.pressureBlending = false;
    settings.form = kFlatBlots;
    const QColor red(200, 30, 30);
    const TiledImage empty = stroked(settings, layer), over = stroked(settings, layer, red);
    const std::array<double, 3> ground{red.redF(), red.greenF(), red.blueF()}, blue{0.0, 0.0, 1.0};
    int body = 0;
    for (int y = 0; y < layer.height(); ++y)
        body = std::max<int>(body, empty.pixel(layer.width() / 2, y)[3]);
    ASSERT_GT(body, 0);
    int partly = 0, whole = 0;
    double worst = 0.0;
    for (int y = 0; y < layer.height(); ++y)
        for (int x = layer.width() * 2 / 5; x < layer.width() * 3 / 5; ++x) {
            const std::array<Channel, 4> e = empty.pixel(x, y), o = over.pixel(x, y);
            if (e[3] == 0)
                continue;
            EXPECT_TRUE(e[0] == 0 && e[1] == 0 && e[2] == e[3]) << "on the empty layer its blue, straight, at " << x << ", " << y;
            const double share = static_cast<double>(e[3]) / body;
            if (e[3] == body) {
                ++whole;
                EXPECT_TRUE(o[0] == 0 && o[1] == 0 && o[2] == kChannelOne) << "covered wholly, its blue, at " << x << ", " << y;
            } else if (share > kPartlyFrom && share < kPartlyTo) {
                ++partly;
                for (std::size_t c = 0; c < 3; ++c)
                    worst = std::max(worst, std::abs(o[c] / double(kChannelOne) - (ground[c] + (blue[c] - ground[c]) * share)));
            }
        }
    EXPECT_GT(whole, 0);
    EXPECT_GT(partly, kLeastPartly);
    EXPECT_LE(worst, kShareTolerance) << "over the paint, the ground toward its blue as far as it covers";
}

// The Marker with Blending pressure keeps the colour it carries into a falling end, as the reference's does at the lift: over black
// it picks up dark, and its last, light dabs don't lay its own brighter colour. Its colour's share follows a falling ceiling over
// kMarkerShareLag stamps; read at once, the lift came out brighter than the stroke before it.
TEST(MarkerLift, AFallingEndKeepsTheColourItCarries) {
    constexpr int kEvents = 30;  // pen events at full pressure, along a level line
    constexpr double kStep = 40.0;  // px between them
    constexpr std::array<double, 3> kFalling{0.6, 0.3, 0.0};  // the last moves' pressures, as a recorded pen lift's
    constexpr int kLiftBack = 200;  // px: the colour this far back along the line, against the lift's
    // Levels in 255: how much brighter the lift may be, for rounding. Here it's as bright as the line before it; before the lift
    // was fixed, 4 brighter.
    constexpr int kMostBrighter = 2;
    const QSize layer(1600, 400);
    BrushSettings settings = defaultSettings(ToolType::Marker);  // with Blending pressure
    settings.size = 3000;  // 300 px, in tenths
    settings.blending = 75;  // above 50, where the Marker's colour is mostly what it picks up
    Document doc(layer, Qt::white);
    ASSERT_TRUE(doc.fillLayer(doc.currentLayerId(), Qt::black));
    StrokeController stroke(&doc);
    const double y = layer.height() / 2.0 + 0.5;
    double x = 100.0;
    ASSERT_TRUE(stroke.begin(pen(x, y, 1.0), QColor(0, 0, 255), settings));
    for (int i = 1; i < kEvents; ++i)
        stroke.add(pen(x += kStep, y, 1.0));
    for (const double p : kFalling)
        stroke.add(pen(x += kStep, y, p));
    stroke.finish();
    const QImage picture = doc.currentLayer()->pixels.toImage();
    const auto brightness = [&](int px) {
        return std::max({qRed(picture.pixel(px, int(y))), qGreen(picture.pixel(px, int(y))), qBlue(picture.pixel(px, int(y)))});
    };
    const int before = brightness(int(x) - kLiftBack);
    ASSERT_GT(before, 0) << "the stroke lays its colour";
    EXPECT_LE(brightness(int(x)), before + kMostBrighter) << "at the lift, no brighter than " << kLiftBack << " px before it";
}

// A level Marker line in blue at one pressure over black, Blending pressure on or off: its blue at the line's middle, which is all the
// Marker's own colour, as black has none. Blending sensitivity and Density pressure as the Marker starts unless given.
constexpr int kStartingSensitivity = 100;  // %
int markerBlueOverBlack(double pressure, bool blendingPressure, int blending, int blendingSensitivity = kStartingSensitivity,
                        bool densityPressure = true) {
    constexpr int kEvents = 40;  // pen events along a level line
    constexpr double kStep = 20.0;  // px between them
    const QSize layer(1200, 400);
    BrushSettings settings = defaultSettings(ToolType::Marker);
    settings.size = 3000;  // 300 px, in tenths
    settings.blending = blending;
    settings.pressureBlending = blendingPressure;
    settings.sensitivityBlending = blendingSensitivity;
    settings.pressureDensity = densityPressure;
    Document doc(layer, Qt::white);
    EXPECT_TRUE(doc.fillLayer(doc.currentLayerId(), Qt::black));
    StrokeController stroke(&doc);
    const double y = layer.height() / 2.0 + 0.5;
    double x = 100.0;
    EXPECT_TRUE(stroke.begin(pen(x, y, pressure), QColor(0, 0, 255), settings));
    for (int i = 1; i < kEvents; ++i)
        stroke.add(pen(x += kStep, y, pressure));
    stroke.finish();
    return qBlue(doc.currentLayer()->pixels.toImage().pixel(int(100.0 + kStep * kEvents / 2), int(y)));
}

// With Blending pressure the Marker's light touch keeps more of what's under it, as the reference's does: a lighter touch counts as a
// higher Blending. Its Blending once followed pressure, so a light line carried more of its own colour than a full one.
TEST(MarkerPressure, LightLineCarriesLess) {
    constexpr double kLight = 0.3;
    constexpr int kBlending = 75;  // above 50, where the old way turned over: a light line carried more of its own colour than a full one
    // Levels in 255: the light line's blue at least this much under the full one's: 12 against 38, and 15 against 11 when the
    // Marker's Blending followed pressure.
    constexpr int kLeastLess = 16;
    const int full = markerBlueOverBlack(1.0, true, kBlending), light = markerBlueOverBlack(kLight, true, kBlending);
    ASSERT_GT(full, 0) << "the line lays its colour";
    EXPECT_LE(light, full - kLeastLess) << "light " << light << " against full " << full;
}

// Blending sensitivity sets how light the Marker's touch counts, for its colour alone, as the reference's: a light line carries far more
// of its own colour at 200 than at 0, and a full line hardly changes.
TEST(MarkerPressure, SensitivityMovesColour) {
    constexpr double kLight = 0.3;
    constexpr int kBlending = 75;
    constexpr int kLeast = 0, kMost = 200;  // %: Blending sensitivity's ends
    const int lightLeast = markerBlueOverBlack(kLight, true, kBlending, kLeast);
    const int lightMost = markerBlueOverBlack(kLight, true, kBlending, kMost);
    const int fullLeast = markerBlueOverBlack(1.0, true, kBlending, kLeast), fullMost = markerBlueOverBlack(1.0, true, kBlending, kMost);
    // Levels in 255: the light line's blue at least this much more at 200 than at 0: 24 against 0 here (the reference's, on its own
    // lines, 40 against 2); none when the colour followed the dabs' ceiling, which reads no Blending sensitivity.
    constexpr int kLeastMore = 15;
    // And the full line's at most this far apart: 38 and 38 here (the reference's within 2).
    constexpr int kMostApart = 4;
    EXPECT_GE(lightMost - lightLeast, kLeastMore) << "light " << lightLeast << " at 0 against " << lightMost << " at 200";
    EXPECT_LE(std::abs(fullMost - fullLeast), kMostApart) << "full " << fullLeast << " at 0 against " << fullMost << " at 200";
}

// With Density pressure off the light Marker still keeps more of what's under it, as the reference's does: its colour follows the
// pressure, not the dabs' ceiling, which Density pressure off makes whole.
TEST(MarkerPressure, LightLineKeepsUnderneath) {
    constexpr double kLight = 0.3;
    constexpr int kBlending = 75;
    const int full = markerBlueOverBlack(1.0, true, kBlending, kStartingSensitivity, false);
    const int light = markerBlueOverBlack(kLight, true, kBlending, kStartingSensitivity, false);
    // Levels in 255: the light line's blue at least this much under the full one's: 13 against 38 here (the reference's, on its own
    // lines, 25 against 58); the same when the colour followed the ceiling, whole without Density pressure.
    constexpr int kLeastLess = 16;
    ASSERT_GT(full, 0) << "the line lays its colour";
    EXPECT_LE(light, full - kLeastLess) << "light " << light << " against full " << full;
}

// Without Blending pressure, pressure leaves the Marker's colour alone, as the reference's: a light line ends as the full one does.
TEST(MarkerPressure, ColourIgnoresPressure) {
    constexpr double kLight = 0.3;
    constexpr int kBlending = 75;  // where the share once followed the ceiling without Blending pressure too
    // Levels in 255: the reference's light and full lines end within 1; here 40 against 38, and 1 against 11 when the Marker's
    // share followed the ceiling without Blending pressure too.
    constexpr int kMostApart = 4;
    const int full = markerBlueOverBlack(1.0, false, kBlending), light = markerBlueOverBlack(kLight, false, kBlending);
    ASSERT_GT(full, 0) << "the line lays its colour";
    EXPECT_LE(std::abs(light - full), kMostApart) << "light " << light << " against full " << full;
}

// A level Marker line painting the transparent colour at one pressure over opaque grey, Blending 50: the alpha it leaves at `along` px
// into the line, at its middle row.
int markerTransparentAlpha(double pressure, int along) {
    constexpr int kEvents = 60;  // pen events along a level line
    constexpr double kStep = 20.0;  // px between them
    constexpr int kBlending = 50;
    constexpr double kStartX = 100.0;  // px
    const QSize layer(1400, 400);
    BrushSettings settings = defaultSettings(ToolType::Marker);
    settings.size = 3000;  // 300 px, in tenths
    settings.blending = kBlending;
    Document doc(layer, Qt::white);
    EXPECT_TRUE(doc.fillLayer(doc.currentLayerId(), QColor(128, 128, 128)));
    StrokeController stroke(&doc);
    const double y = layer.height() / 2.0 + 0.5;
    double x = kStartX;
    EXPECT_TRUE(stroke.begin(pen(x, y, pressure), QColor(0, 0, 0, 0), settings));
    for (int i = 1; i < kEvents; ++i)
        stroke.add(pen(x += kStep, y, pressure));
    stroke.finish();
    return qAlpha(doc.currentLayer()->pixels.toImage().pixel(int(kStartX) + along, int(y)));
}

// The Marker painting the transparent colour clears more as the stroke goes on, as its colour builds up, and a light touch clears far
// less, as the reference's does. It once cleared one amount from its first dab, and a light touch more.
TEST(MarkerPressure, ClearColourTracksPressure) {
    constexpr int kEarly = 150, kLate = 1000;  // px into the line
    constexpr double kLight = 0.3;
    const int early = markerTransparentAlpha(1.0, kEarly), late = markerTransparentAlpha(1.0, kLate);
    const int light = markerTransparentAlpha(kLight, kLate);
    // Levels of alpha in 255: the line at least this much clearer late than early: 131 against 169 here (the reference's full line at
    // Blending 50, 75 at x 5000 against 175 at x 1000); none when it took what it picked up as opaque, which settled at once.
    constexpr int kLeastClearer = 20;
    // And the light line at least this much less clear than the full one, late: 216 against 131 here (the reference's 219 against 75).
    constexpr int kLeastLessClear = 40;
    EXPECT_LE(late, early - kLeastClearer) << "late " << late << " against early " << early;
    EXPECT_GE(light, late + kLeastLessClear) << "light " << light << " against full " << late;
}

// At its starting Blending the Marker keeps more of what's under it than the shared curve gives, as the reference's does: its own
// curve's power, held from Blending 0 to 60, is fitted on the reference's lines there (kMarkerBlendingCurve).
TEST(MarkerPressure, FullLineKeepsSomeUnder) {
    // Levels in 255: the full line's blue with the Marker's own curve, at its starting Persistence 80, whose carry builds the brush
    // colour slowly as the reference's does (kMarkerLetGo; 120 when Persistence counted as a plain power, 96 before the curve was
    // refitted on top of it). Through the shared curve (kBlendingCurve) it was 144, and the lines it was fitted on were 8 to 16 levels
    // brighter than the reference's.
    constexpr int kFitted = 102;
    constexpr int kMostOff = 12;  // half the way to the shared curve's, either way
    const BrushSettings start = defaultSettings(ToolType::Marker);
    const int full = markerBlueOverBlack(1.0, start.pressureBlending, start.blending);
    EXPECT_NEAR(full, kFitted, kMostOff);
}

// The stroke's workers make the tiles of its own copy of the layer writable several at once; the layer's list of tiles is shared
// with copies of it (an undo step's, a kept one) until something writes it. A stroke over paint through each of the ways the workers
// write, in the background and not, leaves a copy made before it as it was, and its undo brings the layer back to it.
TEST(Background, AStrokeLeavesACopyOfItsLayerAsItWas) {
    BrushSettings brush = defaultSettings(ToolType::Brush);
    brush.size = 60;
    BrushSettings waterColor = defaultSettings(ToolType::WaterColor);
    waterColor.size = 60;
    const std::vector<std::pair<const char*, BrushSettings>> tools = {
        {"Pencil", pencil(60)}, {"Marker", marker(60)}, {"Brush", brush}, {"Water Color", waterColor}};
    for (const bool inBackground : {false, true}) {
        for (const auto& [name, settings] : tools) {
            Document doc(QSize(400, 200), Qt::white);
            doc.paintTarget(doc.currentLayerId()).value()->fill(QRect(0, 0, 400, 120), QColor(40, 120, 200));
            LayerProps renamed = doc.currentLayer()->props;
            renamed.name = QStringLiteral("renamed");  // an undo step holding the layer, as any edit that isn't a stroke makes
            ASSERT_TRUE(doc.setLayerProps(doc.currentLayerId(), renamed));
            const TiledImage kept = doc.currentLayer()->pixels;
            const QImage before = kept.toImage();
            StrokeController stroke(&doc);
            if (inBackground)
                stroke.paintInBackground({}, {});
            ASSERT_TRUE(stroke.begin(pen(20, 60.5, 1.0), Qt::black, settings));
            for (int x = 30; x <= 380; x += 10)
                stroke.add(pen(x, 60.5 + (x % 40) - 20, 1.0));
            stroke.finish();
            EXPECT_NE(doc.currentLayer()->pixels.toImage(), before) << name << (inBackground ? " in the background" : "");
            EXPECT_EQ(kept.toImage(), before) << name << (inBackground ? " in the background" : "");
            ASSERT_TRUE(doc.undo());
            EXPECT_EQ(doc.currentLayer()->pixels.toImage(), before) << name << (inBackground ? " in the background" : "");
        }
    }
}

// A filled layer's tiles are one tile shared; a stroke over part of it, through each of the ways the workers write, in the
// background and not, changes only the tiles it paints, and its undo gives the fill back.
TEST(Background, StrokeChangesOnlyItsTiles) {
    BrushSettings brush = defaultSettings(ToolType::Brush);
    brush.size = 30;
    const std::vector<std::pair<const char*, BrushSettings>> tools = {{"Pencil", pencil(30)}, {"Marker", marker(30)}, {"Brush", brush}};
    const QRect reach(0, 0, 160, 128);  // the stroke below, its tip's reach round it
    for (const bool inBackground : {false, true}) {
        for (const auto& [name, settings] : tools) {
            const std::string what = std::string(name) + (inBackground ? " in the background" : "");
            Document doc(QSize(400, 256), Qt::white);
            ASSERT_TRUE(doc.fillLayer(doc.currentLayerId(), QColor(40, 120, 200)));
            const TilePtr shared = doc.currentLayer()->pixels.tileShared(5, 3);
            const QImage filled = doc.currentLayer()->pixels.toImage();
            StrokeController stroke(&doc);
            if (inBackground)
                stroke.paintInBackground({}, {});
            ASSERT_TRUE(stroke.begin(pen(20, 60.5, 1.0), Qt::black, settings));
            for (int x = 30; x <= 120; x += 10)
                stroke.add(pen(x, 60.5 + (x % 40) - 20, 1.0));
            stroke.finish();
            const TiledImage& layer = doc.currentLayer()->pixels;
            EXPECT_NE(layer.toImage(), filled) << what;
            for (int ty = 0; ty < layer.tilesY(); ++ty)
                for (int tx = 0; tx < layer.tilesX(); ++tx)
                    if (layer.rect().contains(TiledImage::tileRect(tx, ty)) && !reach.intersects(TiledImage::tileRect(tx, ty)))
                        EXPECT_EQ(layer.tileShared(tx, ty), shared) << what << " " << tx << "," << ty;
            EXPECT_EQ(layer.toImage(QRect(160, 0, 240, 256)), filled.copy(160, 0, 240, 256)) << what;
            EXPECT_EQ(shared->px, doc.currentLayer()->pixels.tileShared(5, 3)->px) << what;
            ASSERT_TRUE(doc.undo());
            EXPECT_EQ(doc.currentLayer()->pixels.toImage(), filled) << what;
        }
    }
}
