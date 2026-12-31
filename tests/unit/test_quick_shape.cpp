#include "core/brush/BrushResources.h"
#include "core/document/Document.h"
#include "core/layers/Compositor.h"
#include "core/layers/StylePlanes.h"
#include "core/paint/QuickShape.h"
#include "core/paint/StrokeController.h"
#include "core/stroke/RebuiltStroke.h"
#include "core/timelapse/TimelapseReplay.h"

#include <QTemporaryDir>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <numbers>
#include <string>
#include <utility>

using namespace doodlebold;
using Kind = QuickShapeKind;

namespace {

constexpr double kPi = std::numbers::pi;
const QSize kCanvas(320, 320);

// The hand: a slow, small wander across the line.
QPointF trembled(const QPointF& p, double t, double amount) {
    return p + QPointF(amount * (std::sin(t * 23.0) + 0.5 * std::sin(t * 61.0 + 1.0)),
                       amount * (std::sin(t * 29.0 + 2.0) + 0.5 * std::sin(t * 53.0)));
}

std::vector<QPointF> ovalStroke(QPointF centre, double a, double b, double angleDeg = 0.0, double amount = 0.8, double sweep = 2.0 * kPi,
                                double direction = 1.0, double startAngle = -1.2) {
    const double angle = angleDeg * kPi / 180.0;
    std::vector<QPointF> out;
    constexpr int kCount = 140;
    for (int i = 0; i <= kCount; ++i) {
        const double t = double(i) / kCount;
        const double u = startAngle + direction * t * sweep;
        const QPointF flat(a * std::cos(u), b * std::sin(u));
        const QPointF p(flat.x() * std::cos(angle) - flat.y() * std::sin(angle), flat.x() * std::sin(angle) + flat.y() * std::cos(angle));
        out.push_back(trembled(centre + p, t, amount));
    }
    return out;
}

std::vector<QPointF> cornerStroke(const std::vector<QPointF>& corners, double amount = 0.7, double gap = 0.0) {
    std::vector<QPointF> out;
    constexpr int kPerSide = 30;
    const std::size_t n = corners.size();
    double t = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        const QPointF a = corners[i], b = corners[(i + 1) % n];
        for (int s = 0; s < kPerSide; ++s, t += 1.0 / double(kPerSide * n))
            out.push_back(trembled(a + (b - a) * (double(s) / kPerSide), t, amount));
    }
    if (gap == 0.0)
        out.push_back(corners[0]);
    else
        out.resize(out.size() - std::size_t(gap * double(out.size())));
    return out;
}

std::vector<QPointF> regularCorners(int count, QPointF centre, double radius, double turnDeg = 0.0) {
    std::vector<QPointF> out;
    for (int i = 0; i < count; ++i) {
        const double a = (turnDeg - 90.0) * kPi / 180.0 + i * 2.0 * kPi / count;
        out.push_back(centre + QPointF(radius * std::cos(a), radius * std::sin(a)));
    }
    return out;
}

std::vector<QPointF> turnedBox(QPointF centre, double w, double h, double angleDeg) {
    const double a = angleDeg * kPi / 180.0;
    std::vector<QPointF> out;
    for (const auto& [x, y] : {std::pair{-w / 2, -h / 2}, {w / 2, -h / 2}, {w / 2, h / 2}, {-w / 2, h / 2}})
        out.push_back(centre + QPointF(x * std::cos(a) - y * std::sin(a), x * std::sin(a) + y * std::cos(a)));
    return out;
}

Kind kindOf(const std::vector<QPointF>& stroke) {
    const auto shape = recognizeShape(stroke);
    EXPECT_TRUE(shape.has_value());
    return shape ? shape->kind : Kind::Oval;
}

}

TEST(QuickShapeRecognition, ARoundStrokeIsACircle) {
    const auto shape = recognizeShape(ovalStroke({160, 160}, 80, 78));
    ASSERT_TRUE(shape);
    EXPECT_EQ(shape->kind, Kind::Circle);
    EXPECT_NEAR(shape->width, 158, 6);
    EXPECT_EQ(shape->width, shape->height);
    EXPECT_NEAR(shape->centre.x(), 160, 3);
    EXPECT_NEAR(shape->centre.y(), 160, 3);
}

TEST(QuickShapeRecognition, RoundStrokeIsAnOval) {
    const auto shape = recognizeShape(ovalStroke({160, 160}, 110, 60, 5));
    ASSERT_TRUE(shape);
    EXPECT_EQ(shape->kind, Kind::Oval);
    EXPECT_NEAR(shape->width, 220, 8);
    EXPECT_NEAR(shape->height, 120, 8);
    EXPECT_EQ(shape->angle, 0.0);
}

TEST(QuickShapeRecognition, TallOvalKeepsSides) {
    const auto shape = recognizeShape(ovalStroke({160, 160}, 60, 110));
    ASSERT_TRUE(shape);
    EXPECT_EQ(shape->kind, Kind::Oval);
    EXPECT_NEAR(shape->width, 120, 8);
    EXPECT_NEAR(shape->height, 220, 8);
}

TEST(QuickShapeRecognition, ATurnedOvalKeepsItsTurn) {
    const auto shape = recognizeShape(ovalStroke({160, 160}, 110, 60, 30));
    ASSERT_TRUE(shape);
    EXPECT_EQ(shape->kind, Kind::Oval);
    EXPECT_NEAR(shape->angle * 180.0 / kPi, 30, 6);
}

TEST(QuickShapeRecognition, ThreeCornersAreATriangle) {
    const std::vector<QPointF> corners{{160, 40}, {280, 260}, {50, 240}};
    const auto shape = recognizeShape(cornerStroke(corners));
    ASSERT_TRUE(shape);
    EXPECT_EQ(shape->kind, Kind::Triangle);
    ASSERT_EQ(shape->corners.size(), 3u);
    for (const QPointF& wanted : corners) {
        double best = 1e9;
        for (const QPointF& unit : shape->corners)
            best = std::min(best, QLineF(shape->toDocument(unit), wanted).length());
        EXPECT_LT(best, 6.0);
    }
}

TEST(QuickShapeRecognition, EqualSidesAreASquare) {
    EXPECT_EQ(kindOf(cornerStroke(turnedBox({160, 160}, 180, 174, 0))), Kind::Square);
}

TEST(QuickShapeRecognition, UnequalSidesAreARectangle) {
    const auto shape = recognizeShape(cornerStroke(turnedBox({160, 160}, 220, 110, 25)));
    ASSERT_TRUE(shape);
    EXPECT_EQ(shape->kind, Kind::Rectangle);
    EXPECT_NEAR(std::abs(shape->angle) * 180.0 / kPi, 25, 6);
    EXPECT_NEAR(std::max(shape->width, shape->height), 220, 8);
    EXPECT_NEAR(std::min(shape->width, shape->height), 110, 8);
}

TEST(QuickShapeRecognition, ManyCornersAreAPolygon) {
    for (const int count : {5, 6, 7, 8}) {
        const auto shape = recognizeShape(cornerStroke(regularCorners(count, {160, 160}, 120), 0.5));
        ASSERT_TRUE(shape) << count;
        EXPECT_EQ(shape->kind, Kind::Polygon) << count;
        EXPECT_EQ(shape->corners.size(), std::size_t(count));
    }
}

TEST(QuickShapeRecognition, SkewedQuadIsAPolygon) {
    const auto shape = recognizeShape(cornerStroke({{110, 60}, {210, 60}, {290, 250}, {30, 250}}));
    ASSERT_TRUE(shape);
    EXPECT_EQ(shape->kind, Kind::Polygon);
    EXPECT_EQ(shape->corners.size(), 4u);
}

TEST(QuickShapeRecognition, AnOvershootOrASmallGapStillCloses) {
    EXPECT_EQ(kindOf(ovalStroke({160, 160}, 90, 88, 0, 0.8, 2.0 * kPi * 1.08)), Kind::Circle);
    EXPECT_EQ(kindOf(ovalStroke({160, 160}, 90, 88, 0, 0.8, 2.0 * kPi * 0.94)), Kind::Circle);
    EXPECT_EQ(kindOf(cornerStroke(turnedBox({160, 160}, 220, 110, 0), 0.7, 0.03)), Kind::Rectangle);
}

TEST(QuickShapeRecognition, StartAndDirectionIgnored) {
    for (const double start : {0.0, 1.0, 2.5, 4.0})
        for (const double direction : {1.0, -1.0})
            EXPECT_EQ(kindOf(ovalStroke({160, 160}, 110, 60, 0, 0.8, 2.0 * kPi, direction, start)), Kind::Oval);
    std::vector<QPointF> corners = turnedBox({160, 160}, 220, 110, 0);
    std::ranges::reverse(corners);
    EXPECT_EQ(kindOf(cornerStroke(corners)), Kind::Rectangle);
}

TEST(QuickShapeRecognition, ShapesOfAnySizeAreSeen) {
    EXPECT_EQ(kindOf(ovalStroke({30, 30}, 14, 14, 0, 0.15)), Kind::Circle);
    EXPECT_EQ(kindOf(ovalStroke({1500, 1500}, 1400, 900, 0, 6.0)), Kind::Oval);
    EXPECT_EQ(kindOf(cornerStroke(turnedBox({900, 900}, 1600, 800, 0), 4.0)), Kind::Rectangle);
}

TEST(QuickShapeRecognition, WhatIsNoShapeStaysUnrecognized) {
    std::vector<QPointF> line, scribble, backAndForth, wave, spiral;
    for (int i = 0; i <= 100; ++i) {
        const double t = i / 100.0;
        line.emplace_back(20 + t * 280, 40 + t * 200);
        scribble.emplace_back(40 + t * 240 + 22 * std::sin(t * 31), 165 + 60 * std::sin(t * 13) + 34 * std::sin(t * 29));
        backAndForth.emplace_back(160 + 120 * std::sin(t * 2.0 * kPi), 160 + 0.5 * std::sin(t * 40));
        wave.emplace_back(20 + t * 280, 160 + 80 * std::sin(t * 4.0 * kPi));
        spiral.emplace_back(160 + (40 + t * 100) * std::cos(t * 6.0 * kPi), 160 + (40 + t * 100) * std::sin(t * 6.0 * kPi));
    }
    EXPECT_FALSE(recognizeShape(line));
    EXPECT_FALSE(recognizeShape(scribble));
    EXPECT_FALSE(recognizeShape(backAndForth));
    EXPECT_FALSE(recognizeShape(wave));
    EXPECT_FALSE(recognizeShape(spiral));
    EXPECT_FALSE(recognizeShape(ovalStroke({160, 160}, 100, 80, 0, 0.8, kPi)));  // half an oval
    EXPECT_FALSE(recognizeShape({{10, 10}, {11, 10}}));
    EXPECT_FALSE(recognizeShape(ovalStroke({30, 30}, 3, 3, 0, 0.05)));  // a dot's worth of movement
}

TEST(QuickShapeOutline, IsClosedAndStartsWhereTheStrokeDid) {
    const std::vector<QPointF> stroke = ovalStroke({160, 160}, 110, 60);
    const auto oval = recognizeShape(stroke);
    ASSERT_TRUE(oval);
    const std::vector<QPointF> line = shapeOutline(*oval);
    ASSERT_GT(line.size(), 16u);
    EXPECT_LT(QLineF(line.front(), line.back()).length(), 0.01);
    EXPECT_LT(QLineF(line.front(), stroke.front()).length(), 25.0);

    const std::vector<QPointF> corners = turnedBox({160, 160}, 220, 110, 0);
    const auto box = recognizeShape(cornerStroke({corners[2], corners[3], corners[0], corners[1]}));
    ASSERT_TRUE(box);
    const std::vector<QPointF> boxLine = shapeOutline(*box);
    EXPECT_LT(QLineF(boxLine.front(), corners[2]).length(), 8.0);
    EXPECT_LT(QLineF(boxLine.front(), boxLine.back()).length(), 0.01);
}

TEST(QuickShapeOutline, RunsTheWayTheStrokeRan) {
    for (const double direction : {1.0, -1.0}) {
        const std::vector<QPointF> stroke = ovalStroke({160, 160}, 110, 60, 0, 0.8, 2.0 * kPi, direction);
        const auto shape = recognizeShape(stroke);
        ASSERT_TRUE(shape);
        const std::vector<QPointF> line = shapeOutline(*shape);
        const QPointF a = line[0] - QPointF(160, 160), b = line[line.size() / 8] - QPointF(160, 160);
        const double drawnWay = a.x() * b.y() - a.y() * b.x();
        EXPECT_EQ(drawnWay > 0.0, direction > 0.0);
    }
    std::vector<QPointF> corners = regularCorners(3, {160, 160}, 120);
    std::ranges::reverse(corners);
    const auto triangle = recognizeShape(cornerStroke(corners));
    ASSERT_TRUE(triangle);
    const std::vector<QPointF> line = shapeOutline(*triangle);
    EXPECT_LT(QLineF(line.front(), corners[0]).length(), 10.0);
    EXPECT_LT(QLineF(line[line.size() / 3], corners[1]).length(), 12.0);
}

TEST(QuickShapeSamples, CarryTheStrokesPressure) {
    std::vector<InputSample> stroke;
    const std::vector<QPointF> line = ovalStroke({160, 160}, 110, 60);
    for (std::size_t i = 0; i < line.size(); ++i) {
        InputSample s;
        s.pos = line[i];
        s.pressure = 0.2 + 0.7 * double(i) / double(line.size() - 1);
        s.kind = PointerKind::Pen;
        s.tiltX = 30.0;
        stroke.push_back(s);
    }
    std::vector<QPointF> points;
    points.reserve(stroke.size());
    for (const InputSample& s : stroke)
        points.push_back(s.pos);
    const auto shape = recognizeShape(points);
    ASSERT_TRUE(shape);
    const std::vector<InputSample> samples = shapeSamples(*shape, stroke);
    ASSERT_GT(samples.size(), 16u);
    EXPECT_NEAR(samples.front().pressure, 0.2, 0.02);
    EXPECT_NEAR(samples.back().pressure, 0.9, 0.02);
    EXPECT_NEAR(samples[samples.size() / 2].pressure, 0.55, 0.05);
    EXPECT_EQ(samples.front().kind, PointerKind::Pen);
    EXPECT_NEAR(samples[10].tiltX, 30.0, 0.01);
    for (std::size_t i = 1; i < samples.size(); ++i)
        EXPECT_GE(samples[i].pressure, samples[i - 1].pressure - 1e-9);
}

TEST(QuickShapeSamples, StillStrokeGivesALine) {
    std::vector<InputSample> stroke(5);
    for (InputSample& s : stroke)
        s.pos = QPointF(10, 10);
    QuickShape shape;
    shape.centre = {100, 100};
    shape.width = shape.height = 60;
    EXPECT_GT(shapeSamples(shape, stroke).size(), 16u);
}

namespace {

QuickShape box(Kind kind, double w = 100, double h = 60) {
    QuickShape shape;
    shape.centre = {160, 160};
    shape.width = w;
    shape.height = h;
    return convertShape(shape, kind, 5);
}

constexpr double kOnePixel = 1.0;

}

TEST(QuickShapeEdit, ChangingKindKeepsTheBox) {
    QuickShapeEdit edit(box(Kind::Rectangle));
    edit.setKind(Kind::Oval);
    EXPECT_EQ(edit.shape().width, 100);
    EXPECT_EQ(edit.shape().height, 60);
    edit.setKind(Kind::Triangle);
    EXPECT_EQ(edit.shape().corners.size(), 3u);
    edit.setKind(Kind::Polygon);
    EXPECT_EQ(edit.cornerCount(), 5);
    edit.setCornerCount(8);
    EXPECT_EQ(edit.cornerCount(), 8);
    edit.setCornerCount(QuickShapeEdit::kMaximumCorners + 1);
    EXPECT_EQ(edit.cornerCount(), 8);
    edit.setCornerCount(QuickShapeEdit::kMinimumCorners - 1);
    EXPECT_EQ(edit.cornerCount(), 8);
    edit.setKind(Kind::Circle);
    EXPECT_EQ(edit.shape().width, edit.shape().height);
    edit.setKind(Kind::Square);
    EXPECT_EQ(edit.shape().width, edit.shape().height);
}

TEST(QuickShapeEdit, HitTestFindsHandles) {
    using Grip = QuickShapeEdit::Grip;
    const QuickShapeEdit edit(box(Kind::Rectangle));
    EXPECT_EQ(edit.hitTest({110, 130}, kOnePixel).grip, Grip::BoxCorner);
    EXPECT_EQ(edit.hitTest({110, 130}, kOnePixel).index, 0);
    EXPECT_EQ(edit.hitTest({210, 190}, kOnePixel).index, 2);
    EXPECT_EQ(edit.hitTest({210, 160}, kOnePixel).grip, Grip::BoxEdge);
    EXPECT_EQ(edit.hitTest({210, 160}, kOnePixel).index, 1);
    EXPECT_EQ(edit.hitTest({160, 160}, kOnePixel).grip, Grip::Inside);
    EXPECT_EQ(edit.hitTest({230, 150}, kOnePixel).grip, Grip::Turn);
    EXPECT_EQ(edit.hitTest({260, 150}, kOnePixel).grip, Grip::None);
    // The handles and the ring are screen pixels: at 400 % the same place is further away.
    EXPECT_EQ(edit.hitTest({230, 150}, 0.25).grip, Grip::None);
}

TEST(QuickShapeEdit, InsideMovesOutsideTurns) {
    QuickShapeEdit edit(box(Kind::Rectangle));
    edit.beginDrag({QuickShapeEdit::Grip::Inside, 0}, {160, 160});
    edit.dragTo({180, 150}, false);
    EXPECT_EQ(edit.shape().centre, QPointF(180, 150));
    edit.endDrag();
    EXPECT_FALSE(edit.isDragging());

    QuickShapeEdit turn(box(Kind::Rectangle));
    turn.beginDrag({QuickShapeEdit::Grip::Turn, 0}, {230, 160});
    turn.dragTo({160, 230}, false);
    EXPECT_NEAR(turn.shape().angle, kPi / 2.0, 1e-9);
    EXPECT_EQ(turn.shape().width, 100);
}

TEST(QuickShapeEdit, ACornerResizesAboutTheOppositeOne) {
    QuickShapeEdit edit(box(Kind::Rectangle));
    const QPointF anchor = edit.boxHandle(QuickShapeEdit::Grip::BoxCorner, 0);
    edit.beginDrag({QuickShapeEdit::Grip::BoxCorner, 2}, {210, 190});
    edit.dragTo({260, 200}, false);
    EXPECT_NEAR(edit.shape().width, 150, 1e-9);
    EXPECT_NEAR(edit.shape().height, 70, 1e-9);
    EXPECT_LT(QLineF(edit.boxHandle(QuickShapeEdit::Grip::BoxCorner, 0), anchor).length(), 1e-9);
}

TEST(QuickShapeEdit, EdgeStretchesOneWay) {
    QuickShapeEdit edit(box(Kind::Rectangle));
    edit.beginDrag({QuickShapeEdit::Grip::BoxEdge, 1}, {210, 160});
    edit.dragTo({240, 170}, false);
    EXPECT_NEAR(edit.shape().width, 130, 1e-9);
    EXPECT_NEAR(edit.shape().height, 60, 1e-9);

    QuickShape turnedShape = box(Kind::Rectangle);
    turnedShape.angle = kPi / 2.0;
    QuickShapeEdit turned(turnedShape);
    const QPointF anchor = turned.boxHandle(QuickShapeEdit::Grip::BoxCorner, 0);
    const QPointF handle = turned.boxHandle(QuickShapeEdit::Grip::BoxCorner, 2);
    turned.beginDrag({QuickShapeEdit::Grip::BoxCorner, 2}, handle);
    turned.dragTo(handle + QPointF(0, 40), false);
    EXPECT_NEAR(turned.shape().width, 140, 1e-9);
    EXPECT_NEAR(turned.shape().height, 60, 1e-9);
    EXPECT_LT(QLineF(turned.boxHandle(QuickShapeEdit::Grip::BoxCorner, 0), anchor).length(), 1e-9);
}

TEST(QuickShapeEdit, ShiftKeepsTheRatio) {
    for (const Kind kind : {Kind::Square, Kind::Circle}) {
        QuickShapeEdit edit(box(kind, 80, 80));
        edit.beginDrag({QuickShapeEdit::Grip::BoxCorner, 2}, edit.boxHandle(QuickShapeEdit::Grip::BoxCorner, 2));
        edit.dragTo({260, 210}, false);
        EXPECT_NEAR(edit.shape().width, edit.shape().height, 1e-9);
        edit.endDrag();
        edit.beginDrag({QuickShapeEdit::Grip::BoxEdge, 1}, edit.boxHandle(QuickShapeEdit::Grip::BoxEdge, 1));
        edit.dragTo(edit.boxHandle(QuickShapeEdit::Grip::BoxEdge, 1) + QPointF(20, 0), false);
        EXPECT_NEAR(edit.shape().width, edit.shape().height, 1e-9);
    }
    QuickShapeEdit edit(box(Kind::Rectangle));
    edit.beginDrag({QuickShapeEdit::Grip::BoxCorner, 2}, {210, 190});
    edit.dragTo({310, 190}, true);
    EXPECT_NEAR(edit.shape().width / edit.shape().height, 100.0 / 60.0, 1e-9);
}

TEST(QuickShapeEdit, ACornerDotMovesOnlyThatCorner) {
    QuickShapeEdit edit(box(Kind::Triangle));
    const std::vector<QPointF> units = edit.shape().corners;
    const QPointF other1 = edit.shape().toDocument(units[1]), other2 = edit.shape().toDocument(units[2]);
    const QPointF top = edit.shape().toDocument(units[0]);
    EXPECT_EQ(edit.hitTest(top, kOnePixel).grip, QuickShapeEdit::Grip::ShapeCorner);
    edit.beginDrag(edit.hitTest(top, kOnePixel), top);
    edit.dragTo(top + QPointF(90, -40), false);
    const QuickShape& s = edit.shape();
    EXPECT_LT(QLineF(s.toDocument(s.corners[0]), top + QPointF(90, -40)).length(), 1e-6);
    EXPECT_LT(QLineF(s.toDocument(s.corners[1]), other1).length(), 1e-6);
    EXPECT_LT(QLineF(s.toDocument(s.corners[2]), other2).length(), 1e-6);
}

TEST(QuickShapeEdit, HoldResizesAboutCentre) {
    QuickShapeEdit edit(box(Kind::Rectangle));
    edit.beginHold({210, 160});
    edit.holdTo({160, 260});
    EXPECT_NEAR(edit.shape().width, 200, 1e-9);
    EXPECT_NEAR(edit.shape().height, 120, 1e-9);
    EXPECT_NEAR(edit.shape().angle, kPi / 2.0, 1e-9);
    EXPECT_EQ(edit.shape().centre, QPointF(160, 160));
    edit.holdTo({160, 160});  // on the centre: nothing to measure by
    EXPECT_NEAR(edit.shape().width, 200, 1e-9);

    QuickShapeEdit circle(box(Kind::Circle, 80, 80));
    circle.beginHold({200, 160});
    circle.holdTo({160, 240});
    EXPECT_EQ(circle.shape().angle, 0.0);
    EXPECT_NEAR(circle.shape().width, 160, 1e-9);
}

// Repainting through StrokeController.

namespace {

InputSample sampleAt(const QPointF& at, double pressure = 1.0, PointerKind kind = PointerKind::Mouse) {
    InputSample s;
    s.pos = at;
    s.pressure = pressure;
    s.kind = kind;
    return s;
}

const QColor kInk(200, 30, 60);

BrushSettings brushOf(ToolType tool) {
    BrushSettings s = defaultSettings(tool);
    s.size = 120;
    return s;
}

std::vector<InputSample> samplesOf(const std::vector<QPointF>& points) {
    std::vector<InputSample> out;
    out.reserve(points.size());
    for (const QPointF& p : points)
        out.push_back(sampleAt(p));
    return out;
}

void drawnStroke(StrokeController& stroke, const std::vector<InputSample>& samples, const BrushSettings& settings) {
    ASSERT_TRUE(stroke.begin(samples.front(), kInk, settings));
    for (std::size_t i = 1; i < samples.size(); ++i)
        stroke.add(samples[i]);
}

QImage picture(const Document& doc) {
    return doc.currentLayer()->pixels.toImage(doc.rect());
}

const std::vector<QPointF> kCircle = ovalStroke({160, 160}, 90, 88);

}

class QuickShapeRepaint : public ::testing::TestWithParam<ToolType> {};

TEST_P(QuickShapeRepaint, ShapeIsTheSameBrush) {
    const std::vector<InputSample> drawn = samplesOf(kCircle);
    const auto shape = recognizeShape(kCircle);
    ASSERT_TRUE(shape);
    const std::vector<InputSample> path = shapeSamples(*shape, drawn);

    Document direct(kCanvas, Qt::white);
    {
        BrushSettings straight = brushOf(GetParam());
        straight.stabilizer = StabilizerLevel{0};
        StrokeController stroke(&direct);
        ASSERT_TRUE(stroke.begin(path.front(), kInk, straight));
        for (std::size_t i = 1; i < path.size(); ++i)
            stroke.add(path[i]);
        stroke.finish();
    }

    Document snapped(kCanvas, Qt::white);
    StrokeController stroke(&snapped);
    drawnStroke(stroke, drawn, brushOf(GetParam()));
    stroke.repaintAlong(path);
    stroke.repaintAlong(path);  // a repaint leaves nothing of the last one behind
    stroke.finish();
    EXPECT_EQ(picture(snapped), picture(direct));
    EXPECT_EQ(snapped.undoStack()->count(), 1);
}

TEST_P(QuickShapeRepaint, CancelRestoresTheStroke) {
    const std::vector<InputSample> drawn = samplesOf(kCircle);
    Document plain(kCanvas, Qt::white);
    {
        StrokeController stroke(&plain);
        drawnStroke(stroke, drawn, brushOf(GetParam()));
        stroke.finish();
    }
    Document snapped(kCanvas, Qt::white);
    const QImage empty = picture(snapped);
    StrokeController stroke(&snapped);
    drawnStroke(stroke, drawn, brushOf(GetParam()));
    QuickShape big = *recognizeShape(kCircle);
    big.width = big.height = 280;  // reaches tiles the stroke did not
    stroke.repaintAlong(shapeSamples(big, drawn));
    EXPECT_NE(picture(snapped), picture(plain));
    stroke.finishAsDrawn();
    EXPECT_FALSE(stroke.isActive());
    EXPECT_FALSE(snapped.isPainting());
    EXPECT_EQ(picture(snapped), picture(plain));
    EXPECT_EQ(snapped.undoStack()->count(), 1);
    snapped.undoStack()->undo();
    EXPECT_EQ(picture(snapped), empty);
}

INSTANTIATE_TEST_SUITE_P(LineTools, QuickShapeRepaint,
                         ::testing::Values(ToolType::Pencil, ToolType::Brush, ToolType::WaterColor, ToolType::Marker,
                                           ToolType::PixelArtPen),
                         [](const auto& test) { return toolTypeKey(test.param).toStdString(); });

TEST(QuickShapeStroke, TheWholeResultIsOneUndoStep) {
    const std::vector<InputSample> drawn = samplesOf(kCircle);
    Document doc(kCanvas, Qt::white);
    const QImage empty = picture(doc);
    StrokeController stroke(&doc);
    drawnStroke(stroke, drawn, brushOf(ToolType::Pencil));
    QuickShape shape = *recognizeShape(kCircle);
    stroke.repaintAlong(shapeSamples(shape, drawn));
    shape.width = shape.height = 300;
    stroke.repaintAlong(shapeSamples(shape, drawn));
    shape.width = shape.height = 100;
    stroke.repaintAlong(shapeSamples(shape, drawn));
    EXPECT_TRUE(doc.isPainting());
    stroke.finish();
    const QImage done = picture(doc);
    EXPECT_NE(done, empty);
    EXPECT_EQ(doc.undoStack()->count(), 1);
    doc.undoStack()->undo();
    EXPECT_EQ(picture(doc), empty);  // also on the tiles only the 300 px repaint reached
    doc.undoStack()->redo();
    EXPECT_EQ(picture(doc), done);
}

TEST(QuickShapeStroke, AbandonedLeavesNothing) {
    Document doc(kCanvas, Qt::white);
    const QImage empty = picture(doc);
    const std::vector<InputSample> drawn = samplesOf(kCircle);
    StrokeController stroke(&doc);
    drawnStroke(stroke, drawn, brushOf(ToolType::Pencil));
    stroke.repaintAlong(shapeSamples(*recognizeShape(kCircle), drawn));
    stroke.cancel();
    EXPECT_EQ(picture(doc), empty);
    EXPECT_EQ(doc.undoStack()->count(), 0);
}

TEST(QuickShapeStroke, RepaintsDoNotPileUp) {
    const std::vector<InputSample> drawn = samplesOf(kCircle);
    const std::vector<InputSample> path = shapeSamples(*recognizeShape(kCircle), drawn);
    BrushSettings straight = brushOf(ToolType::Brush);
    straight.stabilizer = StabilizerLevel{0};

    const auto paintBase = [](Document& d) {
        d.paintTarget(d.currentLayerId()).value()->fill(QRect(60, 60, 200, 200), QColor(30, 120, 200));
    };
    Document direct(kCanvas, Qt::white);
    paintBase(direct);
    {
        StrokeController stroke(&direct);
        ASSERT_TRUE(stroke.begin(path.front(), kInk, straight));
        for (std::size_t i = 1; i < path.size(); ++i)
            stroke.add(path[i]);
        stroke.finish();
    }
    Document snapped(kCanvas, Qt::white);
    paintBase(snapped);
    StrokeController stroke(&snapped);
    drawnStroke(stroke, drawn, brushOf(ToolType::Brush));
    for (int i = 0; i < 3; ++i)
        stroke.repaintAlong(path);
    stroke.finish();
    EXPECT_EQ(picture(snapped), picture(direct));
}

TEST(QuickShapeStroke, TheEraserAndAMaskRepaintToo) {
    const std::vector<InputSample> drawn = samplesOf(kCircle);
    const std::vector<InputSample> path = shapeSamples(*recognizeShape(kCircle), drawn);

    Document erased(kCanvas, Qt::white);
    erased.paintTarget(erased.currentLayerId()).value()->fill(erased.rect(), QColor(10, 10, 10));
    const QImage full = picture(erased);
    StrokeController eraser(&erased);
    drawnStroke(eraser, drawn, brushOf(ToolType::Eraser));
    eraser.repaintAlong(path);
    eraser.finish();
    EXPECT_NE(picture(erased), full);
    erased.undoStack()->undo();
    EXPECT_EQ(picture(erased), full);

    Document masked(kCanvas, Qt::white);
    const LayerId id = masked.currentLayerId();
    ASSERT_TRUE(masked.addLayerMask(id));
    masked.setMaskTarget(true);
    const SelectionMask before = *masked.layer(id)->mask;
    StrokeController stroke(&masked);
    ASSERT_TRUE(stroke.begin(drawn.front(), QColor(0, 0, 0), brushOf(ToolType::Pencil)));
    for (std::size_t i = 1; i < drawn.size(); ++i)
        stroke.add(drawn[i]);
    QuickShape big = *recognizeShape(kCircle);
    big.width = big.height = 280;
    stroke.repaintAlong(shapeSamples(big, drawn));
    stroke.repaintAlong(path);
    stroke.finish();
    const SelectionMask after = *masked.layer(id)->mask;
    EXPECT_FALSE(after == before);
    // Nothing of the larger repaint stays on the mask.
    EXPECT_EQ(after.at(160 + 138, 160), before.at(160 + 138, 160));
    masked.undoStack()->undo();
    EXPECT_TRUE(*masked.layer(id)->mask == before);
}

TEST(QuickShapeStroke, MaskFinishRestoresStroke) {
    const std::vector<InputSample> drawn = samplesOf(kCircle);
    const auto paint = [&](Document& doc, bool repaint) {
        const LayerId id = doc.currentLayerId();
        ASSERT_TRUE(doc.addLayerMask(id));
        doc.setMaskTarget(true);
        StrokeController stroke(&doc);
        ASSERT_TRUE(stroke.begin(drawn.front(), QColor(0, 0, 0), brushOf(ToolType::Pencil)));
        for (std::size_t i = 1; i < drawn.size(); ++i)
            stroke.add(drawn[i]);
        if (repaint) {
            QuickShape big = *recognizeShape(kCircle);
            big.width = big.height = 280;
            stroke.repaintAlong(shapeSamples(big, drawn));
            stroke.finishAsDrawn();
        } else {
            stroke.finish();
        }
    };
    Document plain(kCanvas, Qt::white), snapped(kCanvas, Qt::white);
    paint(plain, false);
    paint(snapped, true);
    EXPECT_TRUE(*snapped.layer(snapped.currentLayerId())->mask == *plain.layer(plain.currentLayerId())->mask);
}

// What the canvas shows of a shape, zoomed out.

namespace {

// Takes a stroke's frames as a canvas zoomed out by 2^level does, also while a repaint is waited for.
struct ZoomedOutCanvas {
    Document doc{QSize(1600, 1600), Qt::white};
    StrokeController stroke{&doc};
    int level = 0;

    explicit ZoomedOutCanvas(int viewLevel) : level(viewLevel) {
        stroke.paintInBackground([] {},
                                 [this] {
                                     if (stroke.hasUnshownPaint())
                                         shown();
                                 });
    }

    const QImage& shown() {
        stroke.setViewLevel(level);
        stroke.showPaint();
        return level > 0 ? doc.reducedDisplayImage(level) : doc.projection();
    }

    void draw(const std::vector<InputSample>& samples, const BrushSettings& settings) {
        ASSERT_TRUE(stroke.begin(samples.front(), kInk, settings));
        for (std::size_t i = 1; i < samples.size(); ++i) {
            stroke.add(samples[i]);
            stroke.waitUntilCaughtUp();
            shown();
        }
    }

    // The pixels that differ from the layers composited afresh.
    int wrongPixels() {
        const QImage& canvas = shown();
        QImage right(canvas.size(), QImage::Format_RGBA8888_Premultiplied);
        std::vector<QPoint> tiles;
        for (int y = 0; y * Tile::kSize < doc.size().height(); ++y)
            for (int x = 0; x * Tile::kSize < doc.size().width(); ++x)
                tiles.emplace_back(x, y);
        if (level > 0)
            Compositor::renderDisplayTilesReduced(doc.layers(), tiles, doc.background(), level, &right);
        else
            Compositor::renderDisplayTiles(doc.layers(), tiles, doc.background(), &right);
        int wrong = 0;
        for (int y = 0; y < right.height(); ++y)
            for (int x = 0; x < right.width(); ++x)
                wrong += canvas.pixel(x, y) != right.pixel(x, y);
        return wrong;
    }
};

const std::vector<QPointF> kWideOval = ovalStroke({700, 760}, 320, 200, 0, 8);

// The oval grown by `grow` and moved down with it, so it leaves tiles the last one crossed.
std::vector<InputSample> grownOval(double grow) {
    QuickShape shape = *recognizeShape(kWideOval);
    shape.width *= grow;
    shape.height *= grow;
    shape.centre += QPointF(0, (grow - 1.0) * 200);
    return shapeSamples(shape, samplesOf(kWideOval));
}

}

class QuickShapeZoomedOut : public ::testing::TestWithParam<int> {
protected:
    const std::vector<InputSample> m_drawn = samplesOf(kWideOval);
    const BrushSettings m_pencil = brushOf(ToolType::Pencil);
};

// Pieces of the drawn line and of every shape before the last stayed on a zoomed-out canvas, where a stroke shows as blocks
// standing over its layer's tiles: the paint was taken off the layer, and the blocks were left.
TEST_P(QuickShapeZoomedOut, OldLinesAreGone) {
    ZoomedOutCanvas canvas(GetParam());
    canvas.draw(m_drawn, m_pencil);
    for (const double grow : {1.0, 1.3, 1.6}) {
        canvas.stroke.repaintAlong(grownOval(grow));
        EXPECT_EQ(canvas.wrongPixels(), 0) << "adjusting, grown by " << grow;
    }
    canvas.stroke.clearPainted();
    EXPECT_EQ(canvas.wrongPixels(), 0) << "taken off for the plain line";
    canvas.stroke.repaintAlong(grownOval(1.2));
    EXPECT_EQ(canvas.wrongPixels(), 0) << "painted again";
    canvas.stroke.finish();
    EXPECT_EQ(canvas.wrongPixels(), 0) << "kept";
    ASSERT_TRUE(canvas.doc.undo().ok());
    EXPECT_EQ(canvas.wrongPixels(), 0) << "undone";
}

TEST_P(QuickShapeZoomedOut, CancelLeavesNoShape) {
    ZoomedOutCanvas canvas(GetParam());
    canvas.draw(m_drawn, m_pencil);
    canvas.stroke.repaintAlong(grownOval(1.6));
    canvas.shown();
    canvas.stroke.finishAsDrawn();
    EXPECT_EQ(canvas.wrongPixels(), 0);
}

// As OldLinesAreGone, for the stroke's own look, which goes on the layer's tiles too: from the snap, and after a rest.
TEST_P(QuickShapeZoomedOut, MovedPointsLeaveNoOldLines) {
    ZoomedOutCanvas canvas(GetParam());
    canvas.draw(m_drawn, m_pencil);
    const auto drag = [&](const char* from) {
        for (const double grow : {1.6, 1.2}) {
            const QImage last = canvas.shown().copy();
            canvas.stroke.showAlong(grownOval(grow), canvas.level);
            EXPECT_EQ(canvas.wrongPixels(), 0) << from << ", grown by " << grow;
            EXPECT_NE(canvas.shown(), last) << from << ", grown by " << grow;
        }
    };
    drag("as drawn");
    canvas.stroke.repaintAlong(grownOval(1.4));
    EXPECT_EQ(canvas.wrongPixels(), 0) << "painted at rest";
    drag("after a rest");
    canvas.stroke.repaintAlong(grownOval(1.4));
    canvas.stroke.finish();
    EXPECT_EQ(canvas.wrongPixels(), 0) << "kept";
    ASSERT_TRUE(canvas.doc.undo().ok());
    EXPECT_EQ(canvas.wrongPixels(), 0) << "undone";
}

// The frame timer runs through a change, and what shows then isn't paint.
TEST_P(QuickShapeZoomedOut, TimelapseHasNoMovedPoints) {
    ZoomedOutCanvas canvas(GetParam());
    canvas.doc.startRecording();
    canvas.draw(m_drawn, m_pencil);
    const auto framesAfterOneMore = [&] {
        canvas.shown();
        canvas.doc.captureStrokeFrame();
        return TimelapseReplay(*canvas.doc.timelapse()).stepCount();
    };
    canvas.stroke.repaintAlong(grownOval(1.0));
    const int frames = framesAfterOneMore();
    canvas.stroke.showAlong(grownOval(1.6), canvas.level);
    EXPECT_EQ(framesAfterOneMore(), frames);
    canvas.stroke.repaintAlong(grownOval(1.6));
    EXPECT_EQ(framesAfterOneMore(), frames + 1) << "painted, it's recorded again";
    TimelapseReplay replay(*canvas.doc.timelapse());
    EXPECT_EQ(replay.seek(frames).convertToFormat(QImage::Format_RGBA8888_Premultiplied), canvas.doc.projection());
}

// The recorder keeps the tiles it's told changed, so a piece of an old line in a frame stayed in the recording.
TEST_P(QuickShapeZoomedOut, TimelapseHasNoOldLines) {
    ZoomedOutCanvas canvas(GetParam());
    canvas.doc.startRecording();
    canvas.draw(m_drawn, m_pencil);
    canvas.doc.captureStrokeFrame();
    const auto lastFrame = [&] {
        const auto recording = canvas.doc.timelapse();
        TimelapseReplay replay(*recording);
        return replay.seek(replay.stepCount() - 1).convertToFormat(QImage::Format_RGBA8888_Premultiplied);
    };
    for (const double grow : {1.6, 1.2}) {
        canvas.stroke.repaintAlong(grownOval(grow));
        canvas.shown();
        canvas.doc.captureStrokeFrame();
        EXPECT_EQ(lastFrame(), canvas.doc.projection()) << "adjusting, grown by " << grow;
    }
    canvas.stroke.finish();
    EXPECT_EQ(lastFrame(), canvas.doc.projection()) << "kept";
}

// Zoomed in past half size in the middle of a stroke and out again, the canvas showed the stroke as it was before the zoom.
TEST_P(QuickShapeZoomedOut, ZoomMidStrokeIsUpToDate) {
    ZoomedOutCanvas canvas(GetParam());
    const std::size_t half = m_drawn.size() / 2;
    canvas.draw({m_drawn.begin(), m_drawn.begin() + std::ptrdiff_t(half)}, m_pencil);
    const int zoomedOut = std::exchange(canvas.level, 0);
    for (std::size_t i = half; i > half / 2; --i) {  // back beside the line, through the same tiles
        canvas.stroke.add(sampleAt(m_drawn[i].pos + QPointF(20, 20)));
        canvas.stroke.waitUntilCaughtUp();
        canvas.shown();
    }
    canvas.level = zoomedOut;
    canvas.shown();
    canvas.stroke.finish();
    EXPECT_EQ(canvas.wrongPixels(), 0);
}

INSTANTIATE_TEST_SUITE_P(Levels, QuickShapeZoomedOut, ::testing::Values(0, 1, 2, 3),
                         [](const auto& test) { return "Level" + std::to_string(test.param); });

// A layer's styles reach past the tiles its stroke is in. A canvas with styles is reduced to half size at most.
TEST(QuickShapeStroke, StylesLeaveNoOldLines) {
    ZoomedOutCanvas canvas(styles::kMostReducedLevel);
    LayerProps props = canvas.doc.currentLayer()->props;
    LayerStyles styles;
    styles.dropShadow.on = styles.outerGlow.on = styles.stroke.on = true;
    props.styles = styles;
    ASSERT_TRUE(canvas.doc.setLayerProps(canvas.doc.currentLayerId(), props).ok());
    canvas.draw(samplesOf(kWideOval), brushOf(ToolType::Pencil));
    canvas.stroke.repaintAlong(grownOval(1.6));
    EXPECT_EQ(canvas.wrongPixels(), 0) << "adjusting";
    canvas.stroke.repaintAlong(grownOval(1.2));
    canvas.stroke.finish();
    EXPECT_EQ(canvas.wrongPixels(), 0) << "kept";
}

// A shape shown by its stroke's own look while it changes (StrokeController::showAlong).

class QuickShapeLook : public ::testing::TestWithParam<ToolType> {
protected:
    static std::vector<InputSample> circleOf(double width) {
        QuickShape shape = *recognizeShape(kCircle);
        shape.width = shape.height = width;
        return shapeSamples(shape, samplesOf(kCircle));
    }
    // A layer with paint for the Eraser to erase and the mixing tools to pick up.
    static std::unique_ptr<Document> paintedCanvas() {
        auto doc = std::make_unique<Document>(kCanvas, Qt::white);
        doc->paintTarget(doc->currentLayerId()).value()->fill(QRect(40, 40, 160, 200), QColor(230, 180, 40));
        return doc;
    }
    // The canvas after `change`, which ends the stroke.
    static QImage after(const std::function<void(StrokeController&)>& change) {
        const auto doc = paintedCanvas();
        StrokeController stroke(doc.get());
        drawnStroke(stroke, samplesOf(kCircle), brushOf(GetParam()));
        change(stroke);
        EXPECT_FALSE(stroke.isActive());
        EXPECT_LE(doc->undoStack()->count(), 1);
        return picture(*doc);
    }
};

TEST_P(QuickShapeLook, PaintedAtRestAsEver) {
    const QImage direct = after([](StrokeController& s) {
        s.repaintAlong(circleOf(200));
        s.finish();
    });
    EXPECT_EQ(after([](StrokeController& s) {
                  s.showAlong(circleOf(300), 0);
                  s.repaintAlong(circleOf(180));
                  s.showAlong(circleOf(300), 2);
                  s.showAlong(circleOf(120), 0);
                  s.repaintAlong(circleOf(200));
                  s.finish();
              }),
              direct);
}

// The layer's own tiles, which the undo step and the file are made of: which there are, and all 16 bits of each.
TEST_P(QuickShapeLook, TilesAreTheSameToTheBit) {
    const auto tilesAfter = [](bool shown, bool undone) {
        const auto doc = paintedCanvas();
        StrokeController stroke(doc.get());
        drawnStroke(stroke, samplesOf(kCircle), brushOf(GetParam()));
        if (shown) {
            stroke.showAlong(circleOf(310), 0);  // into tiles the shape ends up nowhere near
            stroke.repaintAlong(circleOf(250));
            stroke.showAlong(circleOf(310), 2);
        }
        stroke.repaintAlong(circleOf(100));
        stroke.finish();
        if (undone) {
            EXPECT_TRUE(doc->undo().ok());
        }
        return doc->currentLayer()->pixels.tiles();
    };
    for (const bool undone : {false, true}) {
        const TileMap plain = tilesAfter(false, undone), after = tilesAfter(true, undone);
        ASSERT_EQ(after.size(), plain.size()) << (undone ? "undone" : "kept");
        for (const auto& [coord, tile] : plain) {
            const auto found = after.find(coord);
            ASSERT_NE(found, after.end()) << coord.x << "," << coord.y;
            EXPECT_TRUE(std::ranges::equal(tile->px, found->second->px)) << coord.x << "," << coord.y << (undone ? " undone" : " kept");
        }
    }
}

TEST_P(QuickShapeLook, CancelTakesItOff) {
    const QImage drawn = after([](StrokeController& s) { s.finish(); });
    const QImage empty = after([](StrokeController& s) { s.cancel(); });
    for (const bool painted : {false, true}) {
        const auto shown = [painted](StrokeController& s) {
            if (painted)
                s.repaintAlong(circleOf(180));
            s.showAlong(circleOf(300), 0);
        };
        EXPECT_EQ(after([&](StrokeController& s) {
                      shown(s);
                      s.finishAsDrawn();
                  }),
                  drawn);
        EXPECT_EQ(after([&](StrokeController& s) {
                      shown(s);
                      s.cancel();
                  }),
                  empty);
    }
}

// Nothing jumps as a change starts: along the path it was painted, the look is the paint, but for the edge's rounding.
TEST_P(QuickShapeLook, StartsAsPainted) {
    const auto doc = paintedCanvas();
    StrokeController stroke(doc.get());
    drawnStroke(stroke, samplesOf(kCircle), brushOf(GetParam()));
    stroke.repaintAlong(circleOf(200));
    const QImage painted = picture(*doc);
    stroke.showAlong(circleOf(200), 0);
    const QImage shown = picture(*doc);
    double apart = 0.0;
    int touched = 0;
    for (int y = 0; y < painted.height(); ++y)
        for (int x = 0; x < painted.width(); ++x) {
            const QRgb a = painted.pixel(x, y), b = shown.pixel(x, y);
            const int d = std::max({std::abs(qRed(a) - qRed(b)), std::abs(qGreen(a) - qGreen(b)), std::abs(qBlue(a) - qBlue(b)),
                                    std::abs(qAlpha(a) - qAlpha(b))});
            touched += d > 0;
            apart += d;
        }
    const double line = 200 * kPi * brushOf(GetParam()).sizePx();  // px it covers
    // Levels of 255 a px of the line: only its edge's, which is much of so thin a line. The Pixel Pen shows what it paints.
    if (GetParam() == ToolType::PixelArtPen)
        EXPECT_EQ(touched, 0);
    else
        EXPECT_LT(apart / line, 12.0) << touched << " px differ";
    stroke.cancel();
}

INSTANTIATE_TEST_SUITE_P(LineTools, QuickShapeLook,
                         ::testing::Values(ToolType::Pencil, ToolType::Brush, ToolType::WaterColor, ToolType::Marker, ToolType::Eraser,
                                           ToolType::PixelArtPen),
                         [](const auto& test) { return toolTypeKey(test.param).toStdString(); });

// The Pixel Pen's picture while a shape changes is the one its rest leaves, to the bit: pixel art shows every pixel that's off.
TEST(QuickShape, PixelPenShowsWhatItPaints) {
    std::vector<InputSample> drawn;
    drawn.reserve(kCircle.size());
    for (std::size_t i = 0; i < kCircle.size(); ++i)
        drawn.push_back(sampleAt(kCircle[i], 0.15 + 0.8 * std::abs(std::sin(double(i) * 0.05)), PointerKind::Pen));
    QuickShape circle = *recognizeShape(kCircle);
    circle.width = 251.3;
    circle.height = 163.7;
    const std::vector<InputSample> path = shapeSamples(circle, drawn);
    for (const int px : {1, 2, 3, 8})
        for (const bool pressure : {false, true}) {
            BrushSettings pen = defaultSettings(ToolType::PixelArtPen);
            pen.size = px * 10;
            pen.pressureSize = pressure;
            pen.minSize = 0;
            const auto after = [&](const std::function<void(StrokeController&)>& change) {
                Document doc(kCanvas, Qt::white);
                StrokeController stroke(&doc);
                drawnStroke(stroke, drawn, pen);
                change(stroke);
                const QImage out = picture(doc);
                stroke.cancel();
                return out;
            };
            const QImage shown = after([&](StrokeController& s) {
                s.showAlong(drawn, 0);
                s.showAlong(path, 0);
                EXPECT_TRUE(s.isShownAlong());
            });
            const QImage painted = after([&](StrokeController& s) { s.repaintAlong(path); });
            int apart = 0;
            for (int y = 0; y < painted.height(); ++y)
                for (int x = 0; x < painted.width(); ++x)
                    apart += painted.pixel(x, y) != shown.pixel(x, y);
            EXPECT_EQ(apart, 0) << px << " px, size pressure " << (pressure ? "on" : "off");
        }
}

// Paper and blot maps lie on the canvas: moved, the stroke shows them where the brush will, and doesn't carry their picture along.
TEST(QuickShape, PaperStaysOnTheCanvas) {
    const QTemporaryDir empty;
    BrushResourceLibrary library(empty.path());
    RebuiltStroke::setResources(&library);
    QuickShape larger = *recognizeShape(kCircle);
    larger.width = larger.height = 250;
    const std::vector<InputSample> path = shapeSamples(larger, samplesOf(kCircle));
    for (const bool blots : {false, true}) {
        BrushSettings brush = brushOf(ToolType::Pencil);
        brush.size = 400;
        if (blots)
            brush.form = QStringLiteral("Blots");
        else
            brush.texture = QStringLiteral("Rough");
        const auto pictureAfter = [&](const std::function<void(StrokeController&)>& change) {
            Document doc(kCanvas, Qt::white);
            StrokeController stroke(&doc);
            drawnStroke(stroke, samplesOf(kCircle), brush);
            change(stroke);
            const QImage out = picture(doc);
            stroke.cancel();
            return out;
        };
        const QImage shown = pictureAfter([&](StrokeController& s) { s.showAlong(path, 0); });
        const QImage painted = pictureAfter([&](StrokeController& s) { s.repaintAlong(path); });
        int touched = 0, apart = 0;
        for (int y = 0; y < painted.height(); ++y)
            for (int x = 0; x < painted.width(); ++x) {
                const int a = qAlpha(painted.pixel(x, y)), b = qAlpha(shown.pixel(x, y));
                touched += a > 0 || b > 0;
                apart += std::abs(a - b) > 128;
            }
        ASSERT_GT(touched, 1000);
        // Carried along with the stroke, 16 % of them differ so with paper, and 35 % with blots.
        EXPECT_LT(apart, touched / 10) << (blots ? "blots" : "paper") << " of " << touched;
    }
    RebuiltStroke::setResources(nullptr);
}

// The Stabilizer's line trails the pen, and what it hasn't painted yet mustn't show as a gap once the stroke's look is moved: here onto the
// circle that the stroke, nine tenths of one, snaps to.
TEST(QuickShape, StabilizedStrokeHasNoGap) {
    const std::vector<InputSample> drawn = samplesOf(ovalStroke({160, 160}, 90, 88, 0.0, 0.8, 1.8 * kPi));
    const QuickShape circle = *recognizeShape(kCircle);
    for (const int level : {0, 5, StabilizerLevel::kLastAveraged, StabilizerLevel::kMax}) {
        Document doc(kCanvas, Qt::white);
        StrokeController stroke(&doc);
        ASSERT_TRUE(stroke.begin(drawn.front(), kInk, brushOf(ToolType::Pencil), level));
        for (std::size_t i = 1; i < drawn.size(); ++i)
            stroke.add(drawn[i]);
        const std::vector<InputSample> path = shapeSamples(circle, drawn);
        stroke.showAlong(path, 0);
        const QImage shown = picture(doc);
        const auto gaps = std::ranges::count_if(path, [&](const InputSample& s) { return qAlpha(shown.pixel(s.pos.toPoint())) < 128; });
        EXPECT_EQ(gaps, 0) << "Stabilizer " << level << ", of " << path.size();
        stroke.cancel();
    }
}

// A corner dragged onto the one across from it leaves a shape of no size.
TEST(QuickShape, ShapeOfNoSizeIsShown) {
    Document doc(kCanvas, Qt::white);
    StrokeController stroke(&doc);
    drawnStroke(stroke, samplesOf(kCircle), brushOf(ToolType::Pencil));
    std::vector<InputSample> path = samplesOf(kCircle);
    for (InputSample& sample : path)
        sample.pos = QPointF(160, 160);
    stroke.showAlong(path, 0);
    stroke.showAlong(samplesOf(kCircle), 0);
    EXPECT_NE(qAlpha(picture(doc).pixel(kCircle[70].toPoint())), 0);
    stroke.cancel();
}

// Such a side cuts the rows of pixels further off than an int holds, which kept the canvas busy for minutes.
TEST(QuickShape, NearlyUprightSideIsShown) {
    Document doc(kCanvas, Qt::white);
    StrokeController stroke(&doc);
    drawnStroke(stroke, samplesOf(kCircle), brushOf(ToolType::Pencil));
    std::vector<InputSample> path = samplesOf(kCircle);
    for (std::size_t i = 0; i < path.size(); ++i)
        path[i].pos = QPointF(160.0 + 1e-11 * double(i), 60.0 + 200.0 * double(i) / double(path.size()));
    stroke.showAlong(path, 0);
    EXPECT_TRUE(stroke.isShownAlong());
    EXPECT_NE(picture(doc).pixel(160, 160), qRgba(0, 0, 0, 0));
    stroke.cancel();
}

TEST(QuickShape, GlideGoesFromPathToShape) {
    const std::vector<InputSample> from = samplesOf(ovalStroke({100, 100}, 40, 40, 0, 0)),
                                   to = samplesOf(ovalStroke({200, 100}, 80, 80, 0, 0));
    const std::vector<InputSample> start = glideSamples(from, to, 0.0), half = glideSamples(from, to, 0.5),
                                   end = glideSamples(from, to, 1.0);
    ASSERT_EQ(start.size(), to.size());
    for (std::size_t i = 0; i < to.size(); ++i) {
        EXPECT_NEAR(QLineF(start[i].pos, {100, 100}).length(), 40, 0.5);
        EXPECT_LT(QLineF(half[i].pos, (start[i].pos + to[i].pos) / 2.0).length(), 1e-6);
        EXPECT_LT(QLineF(end[i].pos, to[i].pos).length(), 1e-6);
        EXPECT_EQ(start[i].pressure, to[i].pressure);
    }
}
