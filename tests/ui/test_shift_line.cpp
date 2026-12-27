#include "ScreenshotSupport.h"
#include "core/document/Document.h"
#include "core/input/TabletStats.h"
#include "core/paint/QuickShape.h"
#include "core/paint/StrokeController.h"
#include "core/tools/ToolBox.h"
#include "core/transform/Resample.h"
#include "core/view/ViewNavigator.h"
#include "ui/CanvasView.h"
#include "ui/tools/QuickShapeTool.h"
#include "ui/tools/ShiftLine.h"

#include <QApplication>
#include <QFocusEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPointingDevice>
#include <QTabletEvent>

#include <gtest/gtest.h>

#include <array>
#include <functional>
#include <numbers>
#include <optional>
#include <utility>
#include <vector>

using namespace doodlebold;

namespace {

const QSize kDoc(400, 400);  // square, so a quarter turn keeps its size
const QPointF kStart(60, 60), kEnd(120, 80);  // of the rig's plain stroke
const QPointF kFar(300, 200), kCorner(200, 340);
constexpr double kLight = 0.1;  // a pen barely pressed

constexpr std::array kPaintingTools{ToolType::Pencil, ToolType::Brush,  ToolType::WaterColor,  ToolType::Marker, ToolType::Eraser,
                                    ToolType::Blur,   ToolType::Smudge, ToolType::PixelArtPen, ToolType::Clone};

struct Rig {
    TabletStats stats;
    Document doc;
    ToolBox tools;
    CanvasView canvas;

    explicit Rig(ToolType tool = ToolType::Pencil, int size = 200) : doc(kDoc, Qt::white), canvas(&doc, &stats) {
        test::applyTheme();
        canvas.setToolBox(&tools);
        canvas.resize(800, 600);
        canvas.show();
        QCoreApplication::processEvents();
        canvas.resetView();
        canvas.setAttribute(Qt::WA_UnderMouse);
        use(tool, size);
    }

    // The tool, its size in tenths of a pixel.
    void use(ToolType tool, int size = 200) {
        tools.selectOrCreateToolOfType(tool);
        BrushSettings settings = tools.settings();
        settings.size = size;
        tools.setSettings(settings);
        tools.setColor(QColor(200, 30, 30));
        if (tool == ToolType::Clone) {
            mouse(QEvent::MouseButtonPress, QPointF(80, 300), Qt::AltModifier);
            mouse(QEvent::MouseButtonRelease, QPointF(80, 300), Qt::AltModifier);
        }
    }

    QPointF widget(const QPointF& at) { return ViewNavigator(doc.view(), QSizeF(canvas.size()), QSizeF(doc.size())).docToWidget().map(at); }

    void mouse(QEvent::Type type, const QPointF& at, Qt::KeyboardModifiers mods = {}) {
        const bool up = type == QEvent::MouseButtonRelease;
        const QPointF w = widget(at);
        QMouseEvent e(type, w, w, type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton, up ? Qt::NoButton : Qt::LeftButton, mods);
        QCoreApplication::sendEvent(&canvas, &e);
    }
    void hover(const QPointF& at, Qt::KeyboardModifiers mods = {}) {
        const QPointF w = widget(at);
        QMouseEvent e(QEvent::MouseMove, w, w, Qt::NoButton, Qt::NoButton, mods);
        QCoreApplication::sendEvent(&canvas, &e);
    }
    // A pen event says nothing of the keyboard's keys, as on some systems.
    void pen(QEvent::Type type, const QPointF& at, double pressure) {
        static const QPointingDevice device(QStringLiteral("test pen"), 77, QInputDevice::DeviceType::Stylus,
                                            QPointingDevice::PointerType::Pen, QInputDevice::Capability::Pressure, 1, 3);
        const QPointF w = widget(at);
        QTabletEvent e(type, &device, w, w, pressure, 20.0f, 10.0f, 0.0f, 0.0, 0.0f, Qt::NoModifier, Qt::LeftButton,
                       type == QEvent::TabletRelease ? Qt::NoButton : Qt::LeftButton);
        QCoreApplication::sendEvent(&canvas, &e);
    }
    void key(QEvent::Type type, int k, Qt::KeyboardModifiers mods = {}) {
        QKeyEvent e(type, k, mods);
        QCoreApplication::sendEvent(&canvas, &e);
    }
    void holdShift() { key(QEvent::KeyPress, Qt::Key_Shift); }
    void letGoOfShift() { key(QEvent::KeyRelease, Qt::Key_Shift, Qt::ShiftModifier); }

    void stroke(const QPointF& from = kStart, const QPointF& to = kEnd) {
        constexpr int kMoves = 10;
        mouse(QEvent::MouseButtonPress, from);
        for (int i = 1; i <= kMoves; ++i)
            mouse(QEvent::MouseMove, from + (to - from) * (double(i) / kMoves));
        mouse(QEvent::MouseButtonRelease, to);
    }
    void click(const QPointF& at, Qt::KeyboardModifiers mods = Qt::ShiftModifier) {
        mouse(QEvent::MouseButtonPress, at, mods);
        mouse(QEvent::MouseButtonRelease, at, mods);
    }
    void tap(const QPointF& at, double pressure = kLight) {
        pen(QEvent::TabletPress, at, pressure);
        pen(QEvent::TabletRelease, at, 0.0);
    }

    QImage picture() {
        canvas.settleStroke();
        return doc.projection().copy();
    }
    int steps() {
        canvas.settleStroke();
        return doc.undoStack()->count();
    }
    bool inkAt(const QPointF& at) { return QColor(picture().pixel(at.toPoint())) != QColor(Qt::white); }
    // Where the line shown starts, on the canvas; none while there's no line.
    std::optional<QPointF> lineStart() {
        const std::optional<QLineF> line = canvas.shiftLine();
        if (!line)
            return std::nullopt;
        return ViewNavigator(doc.view(), QSizeF(canvas.size()), QSizeF(doc.size())).widgetToDoc().map(line->p1());
    }
    bool startsAt(const QPointF& at) {
        const std::optional<QPointF> start = lineStart();
        return start && QLineF(*start, at).length() < 1e-6;
    }
};

QPointF middleOf(const QPointF& a, const QPointF& b) {
    return (a + b) / 2.0;
}

}

TEST(ShiftLine, ShowsAndHidesWithTheKey) {
    Rig r;
    r.stroke();
    r.hover(kFar);
    const QImage before = r.picture();
    EXPECT_FALSE(r.canvas.shiftLine());
    r.holdShift();
    ASSERT_TRUE(r.startsAt(kEnd)) << "at once, without a move";
    EXPECT_EQ(r.canvas.shiftLine()->p2(), r.widget(kFar));
    r.hover(kCorner, Qt::ShiftModifier);
    ASSERT_TRUE(r.canvas.shiftLine());
    EXPECT_EQ(r.canvas.shiftLine()->p2(), r.widget(kCorner));
    EXPECT_EQ(r.picture(), before) << "nothing is painted";
    r.letGoOfShift();
    EXPECT_FALSE(r.canvas.shiftLine());
}

TEST(ShiftLine, PenAndMousePaintTheSame) {
    for (const ToolType tool : kPaintingTools) {
        SCOPED_TRACE(toolTypeKey(tool).toStdString());
        Rig mouse(tool), pen(tool), dragged(tool);
        for (Rig* r : {&mouse, &pen, &dragged}) {
            // Something for Blur, Smudge, Eraser and Clone to work on.
            r->use(ToolType::Pencil, 600);
            r->stroke(QPointF(60, 300), QPointF(330, 300));
            r->stroke(QPointF(220, 60), QPointF(220, 360));
            r->use(tool);
        }
        mouse.stroke();
        pen.stroke();
        dragged.stroke();
        const QImage before = mouse.picture();
        ASSERT_EQ(pen.picture(), before);
        const int steps = mouse.steps();

        mouse.click(kFar);
        pen.holdShift();
        pen.tap(kFar);
        const QImage painted = mouse.picture();
        EXPECT_NE(painted, before);
        EXPECT_EQ(pen.picture(), painted) << "whatever the pen's pressure and tilt";
        EXPECT_EQ(mouse.steps(), steps + 1);
        EXPECT_EQ(pen.steps(), steps + 1);

        // What a mouse paints along the same samples without the stabilizer.
        dragged.canvas.settleStroke();
        StrokeController plain(&dragged.doc);
        if (tool == ToolType::Clone)
            plain.cloneStamp() = dragged.canvas.cloneStamp();
        const std::vector<InputSample> samples = shiftLineSamples(kEnd, kFar);
        ASSERT_TRUE(plain.begin(samples.front(), dragged.tools.paintColor(), dragged.tools.settings()).ok());
        for (std::size_t i = 1; i < samples.size(); ++i)
            plain.add(samples[i]);
        plain.finish();
        EXPECT_EQ(dragged.doc.projection(), painted);
    }
}

TEST(ShiftLine, IsStraightAndFullWidth) {
    Rig r;
    r.stroke();
    r.click(kFar);
    const QPointF along = (kFar - kEnd) / QLineF(kEnd, kFar).length();
    const QPointF across(-along.y(), along.x());
    constexpr double kInside = 7.0, kOutside = 13.0;  // px from the middle of a 20 px line
    for (const double part : {0.0, 0.25, 0.5, 0.75, 1.0}) {
        const QPointF at = kEnd + (kFar - kEnd) * part;
        for (const double side : {-1.0, 1.0}) {
            EXPECT_TRUE(r.inkAt(at + across * side * kInside)) << part;
            if (part > 0.0) {
                EXPECT_FALSE(r.inkAt(at + across * side * kOutside)) << part;
            }
        }
    }
}

TEST(ShiftLine, MovesAfterThePressChangeNothing) {
    Rig still, moved;
    still.stroke();
    moved.stroke();
    still.click(kFar);
    moved.mouse(QEvent::MouseButtonPress, kFar, Qt::ShiftModifier);
    moved.canvas.settleStroke();
    EXPECT_EQ(moved.doc.projection(), still.picture()) << "painted on the press";
    moved.mouse(QEvent::MouseMove, kCorner, Qt::ShiftModifier);
    moved.mouse(QEvent::MouseButtonRelease, kCorner, Qt::ShiftModifier);
    EXPECT_EQ(moved.picture(), still.picture());
    moved.holdShift();
    EXPECT_TRUE(moved.startsAt(kFar));
}

TEST(ShiftLine, TapsGoFromCornerToCorner) {
    Rig r;
    r.stroke();
    const int steps = r.steps();
    r.holdShift();
    r.tap(kFar);
    EXPECT_TRUE(r.startsAt(kFar));
    r.tap(kCorner);
    r.tap(kStart);
    EXPECT_TRUE(r.startsAt(kStart));
    EXPECT_EQ(r.steps(), steps + 3);
    for (const QPointF& at : {middleOf(kEnd, kFar), kFar, middleOf(kFar, kCorner), kCorner, middleOf(kCorner, kStart)})
        EXPECT_TRUE(r.inkAt(at)) << at.x() << ", " << at.y();
}

// Taps while a stroke is still painting wait their turn, each from where the one before ends. Only a canvas with OpenGL paints on
// another thread: offscreen each tap finds the last one done.
TEST(ShiftLine, QuickTapsKeepTheirOrderOnGl) {
    constexpr int kBig = 1500;  // 150 px
    Rig waited(ToolType::Marker, kBig), rushed(ToolType::Marker, kBig);
    const std::array<QColor, 3> colours{Qt::blue, Qt::green, Qt::black};
    const std::array<QPointF, 3> ends{kFar, kCorner, kStart};
    bool busy = false;
    for (Rig* r : {&waited, &rushed}) {
        r->stroke();
        for (std::size_t i = 0; i < ends.size(); ++i) {
            if (r == &waited)
                r->canvas.settleStroke();
            else
                busy = busy || r->canvas.isStrokeFinishing();
            r->tools.setColor(colours[i]);
            r->click(ends[i]);
        }
    }
    if (rushed.canvas.isValid()) {
        EXPECT_TRUE(busy) << "or the taps never waited";
    }
    rushed.holdShift();
    EXPECT_TRUE(rushed.startsAt(kStart)) << "the last one's end, painted or not";
    EXPECT_EQ(rushed.steps(), waited.steps());
    EXPECT_EQ(rushed.steps(), 4);
    EXPECT_EQ(rushed.picture(), waited.picture());
}

TEST(ShiftLine, NoStrokeYetNoLine) {
    Rig shift, plain;
    shift.hover(kFar);
    shift.holdShift();
    EXPECT_FALSE(shift.canvas.shiftLine());
    shift.click(kFar);
    plain.click(kFar, Qt::NoModifier);
    EXPECT_EQ(shift.picture(), plain.picture()) << "a click as without Shift";
    EXPECT_TRUE(shift.startsAt(kFar)) << "which leaves a point";
}

TEST(ShiftLine, EachCanvasHasItsOwnPoint) {
    Rig first, second;
    first.stroke();
    second.hover(kFar);
    second.holdShift();
    EXPECT_FALSE(second.canvas.shiftLine());
    second.letGoOfShift();
    second.stroke(kFar, kCorner);
    second.holdShift();
    EXPECT_TRUE(second.startsAt(kCorner));
    first.hover(kFar);
    first.holdShift();
    EXPECT_TRUE(first.startsAt(kEnd));
}

TEST(ShiftLine, StartsWhereATrailingPenEnds) {
    Rig r;
    BrushOptions options = r.tools.options();
    options.stabilizer = StabilizerLevel{StabilizerLevel::kMax};
    r.tools.setOptions(options);
    r.pen(QEvent::TabletPress, kStart, 0.8);
    for (int i = 1; i <= 10; ++i)
        r.pen(QEvent::TabletMove, kStart + (kFar - kStart) * (i / 10.0), 0.8);
    r.pen(QEvent::TabletRelease, kFar, 0.0);
    r.holdShift();
    EXPECT_TRUE(r.startsAt(kFar)) << "the pen's last place";
    const QPointF back = (kStart - kFar) / QLineF(kFar, kStart).length();
    EXPECT_TRUE(r.inkAt(kFar + back * 3.0)) << "which the paint reached";
}

TEST(ShiftLine, StaysThroughToolLayerAndUndo) {
    Rig r;
    r.stroke();
    r.canvas.settleStroke();
    r.hover(kFar);
    r.holdShift();
    r.use(ToolType::Brush);
    EXPECT_TRUE(r.startsAt(kEnd));
    ASSERT_TRUE(r.doc.addLayer().ok());
    EXPECT_TRUE(r.startsAt(kEnd));
    ASSERT_TRUE(r.doc.addFrames(1).ok());
    EXPECT_TRUE(r.startsAt(kEnd));
    while (r.doc.undoStack()->canUndo())
        r.doc.undoStack()->undo();
    EXPECT_TRUE(r.startsAt(kEnd));
}

TEST(ShiftLine, OneUndoTakesTheLineAway) {
    Rig r;
    r.stroke();
    const QImage before = r.picture();
    r.click(kFar);
    EXPECT_NE(r.picture(), before);
    r.doc.undoStack()->undo();
    EXPECT_EQ(r.picture(), before);
}

TEST(ShiftLine, TurningTheCanvasForgetsThePoint) {
    const std::array<std::pair<const char*, std::function<bool(Document&)>>, 6> changes{{
        {"flip across", [](Document& d) { return d.reverseCanvas(true).ok(); }},
        {"flip down", [](Document& d) { return d.reverseCanvas(false).ok(); }},
        {"turn a square", [](Document& d) { return d.rotateCanvas(true).ok(); }},
        {"turn it back", [](Document& d) { return d.rotateCanvas(false).ok(); }},
        {"canvas size", [](Document& d) { return d.resizeCanvas(QSize(500, 450), Qt::AlignCenter).ok(); }},
        {"image size", [](Document& d) { return d.scaleImage(QSize(200, 200), transform::ScaleFilter::Bilinear).ok(); }},
    }};
    for (const auto& [name, change] : changes) {
        SCOPED_TRACE(name);
        Rig r;
        const auto strokeLeavesAPoint = [&] {
            r.letGoOfShift();
            r.stroke();
            r.canvas.settleStroke();
            r.holdShift();
            return r.canvas.shiftLine().has_value();
        };
        ASSERT_TRUE(strokeLeavesAPoint());
        ASSERT_TRUE(change(r.doc));
        EXPECT_FALSE(r.canvas.shiftLine());
        r.doc.undoStack()->undo();
        r.doc.undoStack()->redo();
        ASSERT_TRUE(strokeLeavesAPoint());
        r.doc.undoStack()->undo();
        EXPECT_TRUE(r.canvas.shiftLine()) << "the stroke's undo keeps it";
        r.doc.undoStack()->undo();
        EXPECT_FALSE(r.canvas.shiftLine()) << "the change's undo moves the picture back";
    }
}

TEST(ShiftLine, EveryPaintingToolShowsIt) {
    for (const ToolType tool : kPaintingTools) {
        SCOPED_TRACE(toolTypeKey(tool).toStdString());
        Rig r(tool);
        r.stroke();
        r.hover(kFar);
        r.holdShift();
        EXPECT_TRUE(r.startsAt(kEnd));
    }
}

TEST(ShiftLine, OtherToolsKeepTheirShift) {
    Rig r;
    r.stroke();
    r.canvas.settleStroke();
    r.hover(kFar);
    r.holdShift();
    ASSERT_TRUE(r.canvas.shiftLine());
    for (const ToolType tool : {ToolType::Bucket, ToolType::SelectionPen, ToolType::SelectionEraser}) {
        r.tools.selectOrCreateToolOfType(tool);
        EXPECT_FALSE(r.canvas.shiftLine()) << toolTypeKey(tool).toStdString();
    }
    for (const FixedTool tool : kFixedTools) {
        r.tools.setFixedTool(tool);
        EXPECT_FALSE(r.canvas.shiftLine()) << fixedToolName(tool).toStdString();
    }
    r.tools.selectToolOfType(ToolType::Pencil);
    EXPECT_TRUE(r.canvas.shiftLine());
    ASSERT_TRUE(r.canvas.beginTransform());
    EXPECT_FALSE(r.canvas.shiftLine()) << "Transform";
    r.canvas.cancelTransform();
    EXPECT_TRUE(r.canvas.shiftLine());
}

// An open quick shape keeps Shift, for the box's ratio, and a press outside it starts a stroke of its own. The shape leaves its end.
TEST(ShiftLine, AnOpenShapeKeepsItsShift) {
    const QPointF centre(200, 200), top(200, 100);
    for (const bool accepted : {true, false}) {
        Rig r;
        r.stroke();
        r.canvas.settleStroke();
        constexpr int kCount = 90;
        for (int i = 0; i <= kCount; ++i) {
            const double a = 2.0 * std::numbers::pi * i / kCount;
            const QPointF at = centre + QPointF(100.0 * std::sin(a), -100.0 * std::cos(a));
            r.mouse(i == 0 ? QEvent::MouseButtonPress : QEvent::MouseMove, at);
        }
        ASSERT_TRUE(r.canvas.snapHeldStroke());
        r.mouse(QEvent::MouseButtonRelease, top);
        r.holdShift();
        EXPECT_FALSE(r.canvas.shiftLine());
        if (accepted)
            r.canvas.acceptShape();
        else
            r.canvas.cancelShape();
        const std::optional<QPointF> start = r.lineStart();
        ASSERT_TRUE(start);
        EXPECT_LT(QLineF(*start, top).length(), 3.0) << "where the circle closes";
    }
}

TEST(ShiftLine, HeldKeysComeFirst) {
    Rig r;
    r.stroke();
    r.canvas.settleStroke();
    r.hover(kFar);
    r.holdShift();
    ASSERT_TRUE(r.canvas.shiftLine());
    const int steps = r.steps();

    HeldKeys picks;
    picks.pick = Qt::ShiftModifier;
    r.canvas.setHeldKeys(picks, true, true);
    EXPECT_FALSE(r.canvas.shiftLine()) << "Shift picks";
    r.click(QPointF(350, 350));
    EXPECT_EQ(r.steps(), steps);
    EXPECT_EQ(r.tools.color(), QColor(Qt::white));
    r.canvas.setHeldKeys(picks, false, true);
    EXPECT_TRUE(r.canvas.shiftLine()) << "picking is switched off";

    HeldKeys moves;
    moves.move = Qt::ShiftModifier;
    r.canvas.setHeldKeys(moves, true, true);
    EXPECT_FALSE(r.canvas.shiftLine()) << "Shift moves";
    r.canvas.setHeldKeys(moves, true, false);
    EXPECT_TRUE(r.canvas.shiftLine()) << "moving is switched off";

    HeldKeys zooms;
    zooms.zoom = Qt::ShiftModifier;
    r.canvas.setHeldKeys(zooms, true, true);
    EXPECT_TRUE(r.canvas.shiftLine());
    r.key(QEvent::KeyPress, Qt::Key_Space, Qt::ShiftModifier);
    EXPECT_FALSE(r.canvas.shiftLine()) << "Shift with the pan key zooms";
    r.key(QEvent::KeyRelease, Qt::Key_Space, Qt::ShiftModifier);
    EXPECT_TRUE(r.canvas.shiftLine());
}

TEST(ShiftLine, OtherKeysWithShiftAreNotIt) {
    Rig r;
    r.stroke();
    r.canvas.settleStroke();
    r.hover(kFar);
    for (const int other : {Qt::Key_Control, Qt::Key_Alt}) {
        r.holdShift();
        ASSERT_TRUE(r.canvas.shiftLine());
        r.key(QEvent::KeyPress, other, Qt::ShiftModifier);
        EXPECT_FALSE(r.canvas.shiftLine());
        r.pen(QEvent::TabletMove, kCorner, 0.0);
        EXPECT_FALSE(r.canvas.shiftLine()) << "nor under the pen, which knows of neither key";
        r.key(QEvent::KeyRelease, other, Qt::ShiftModifier | (other == Qt::Key_Control ? Qt::ControlModifier : Qt::AltModifier));
        EXPECT_TRUE(r.canvas.shiftLine());
        r.letGoOfShift();
    }
}

TEST(ShiftLine, GoesWithFocusAndPointer) {
    Rig r;
    r.stroke();
    r.pen(QEvent::TabletMove, kFar, 0.0);
    r.holdShift();
    r.pen(QEvent::TabletMove, kCorner, 0.0);
    ASSERT_TRUE(r.canvas.shiftLine());
    QFocusEvent out(QEvent::FocusOut, Qt::ActiveWindowFocusReason);
    QCoreApplication::sendEvent(&r.canvas, &out);
    EXPECT_FALSE(r.canvas.shiftLine());
    r.pen(QEvent::TabletMove, kFar, 0.0);
    EXPECT_FALSE(r.canvas.shiftLine()) << "nor back with the pen's next move";

    r.holdShift();
    ASSERT_TRUE(r.canvas.shiftLine());
    r.canvas.setAttribute(Qt::WA_UnderMouse, false);
    QEvent leave(QEvent::Leave);
    QCoreApplication::sendEvent(&r.canvas, &leave);
    EXPECT_FALSE(r.canvas.shiftLine());
}

TEST(ShiftLine, RefusedLineKeepsThePoint) {
    for (const bool locked : {true, false}) {
        SCOPED_TRACE(locked ? "locked" : "hidden");
        Rig r;
        r.stroke();
        const QImage before = r.picture();
        const LayerId layer = r.doc.currentLayerId();
        LayerProps props = r.doc.layer(layer)->props;
        (locked ? props.locked : props.visible) = locked;
        ASSERT_TRUE(r.doc.setLayerProps(layer, props).ok());
        std::vector<EditError> refused;
        QObject::connect(&r.canvas, &CanvasView::paintRefused, &r.canvas, [&](EditError e) { refused.push_back(e); });
        const QImage shown = r.picture();
        const int steps = r.steps();
        r.click(kFar);
        ASSERT_EQ(refused.size(), 1u);
        EXPECT_EQ(refused.front(), locked ? EditError::LayerLocked : EditError::LayerHidden);
        EXPECT_EQ(r.picture(), shown);
        EXPECT_EQ(r.steps(), steps);
        r.holdShift();
        EXPECT_TRUE(r.startsAt(kEnd));
    }
}

TEST(ShiftLine, OnThePointOrFarOffIsSafe) {
    Rig r;
    r.stroke();
    const int steps = r.steps();
    r.click(kEnd);
    EXPECT_EQ(r.steps(), steps + 1) << "a dot";
    r.click(QPointF(1e5, -4e4));  // about as far as a big screen reaches at the least zoom
    EXPECT_EQ(r.steps(), steps + 2);
    r.click(kFar);
    EXPECT_EQ(r.steps(), steps + 3) << "and back";
    EXPECT_TRUE(r.inkAt(kFar));
}

TEST(ShiftLine, PlainStrokesStayAsTheyWere) {
    Rig r;
    r.stroke(kStart, kFar);
    r.canvas.settleStroke();
    Document doc(kDoc, Qt::white);
    StrokeController plain(&doc);
    const auto sample = [](const QPointF& at) {
        InputSample s;
        s.pos = at;
        s.kind = PointerKind::Mouse;
        return s;
    };
    ASSERT_TRUE(plain.begin(sample(kStart), r.tools.paintColor(), r.tools.settings(), r.tools.stabilizerLevel()).ok());
    for (int i = 1; i <= 10; ++i)
        plain.add(sample(kStart + (kFar - kStart) * (i / 10.0)));
    plain.finish();
    EXPECT_EQ(r.doc.projection(), doc.projection());
}

// On a grey picture: the edges a ring's radius either side, the middle, and nothing inside the ring.
TEST(ShiftLinePreview, EdgesMeetTheRing) {
    const QColor ground(128, 128, 128);
    QImage image(300, 100, QImage::Format_ARGB32_Premultiplied);
    image.fill(ground);
    constexpr double kRadius = 20.0;
    const QLineF line(QPointF(50, 50), QPointF(250, 50));
    {
        QPainter painter(&image);
        paintShiftLinePreview(painter, line, kRadius);
    }
    const auto at = [&](int x, int y) { return qGray(image.pixel(x, y)); };
    const int plain = ground.red();
    for (const int x : {60, 150, 240}) {
        EXPECT_LT(at(x, 29), plain) << "dark outside the brush";
        EXPECT_GT(at(x, 30), plain) << "light inside it";
        EXPECT_GT(at(x, 69), plain);
        EXPECT_LT(at(x, 70), plain);
        EXPECT_EQ(at(x, 40), plain);
    }
    EXPECT_LT(at(150, 50), at(150, 29)) << "the middle is the darkest";
    EXPECT_GT(at(150, 49), plain) << "with a light line beside it";
    EXPECT_EQ(at(240, 50), plain) << "it stops at the ring";
    EXPECT_EQ(at(45, 50), plain);
    EXPECT_EQ(at(255, 29), plain);
}

TEST(ShiftLinePreview, NothingOnThePointItself) {
    QImage image(60, 60, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::white);
    const QImage before = image.copy();
    QPainter painter(&image);
    paintShiftLinePreview(painter, QLineF(QPointF(30, 30), QPointF(30, 30)), 10.0);
    painter.end();
    EXPECT_EQ(image, before);
}
