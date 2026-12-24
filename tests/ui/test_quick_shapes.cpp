#include "ScreenshotSupport.h"
#include "core/document/Document.h"
#include "core/input/TabletStats.h"
#include "core/paint/QuickShape.h"
#include "core/tools/ToolBox.h"
#include "ui/CanvasView.h"
#include "ui/tools/QuickShapePill.h"
#include "ui/tools/QuickShapeTool.h"
#include "../SignalCounter.h"

#include <QAbstractButton>
#include <QApplication>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QPainter>
#include <QPushButton>
#include <QPointingDevice>
#include <QResizeEvent>
#include <QTabletEvent>

#include <gtest/gtest.h>

#include <cmath>
#include <numbers>

using namespace doodlebold;
using Kind = QuickShapeKind;

namespace {

constexpr double kPi = std::numbers::pi;
const QSize kDoc(400, 400);
const QSize kView(800, 600);

void wait(int ms) {
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < ms)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
}

struct Rig {
    explicit Rig(const QSize& size = kDoc) : doc(size, Qt::white), canvas(&doc, &stats) {
        canvas.setToolBox(&tools);
        canvas.resize(kView);
        canvas.resetView();
        BrushOptions o = tools.options();
        o.stabilizer = StabilizerLevel{0};
        tools.setOptions(o);
        tools.selectToolOfType(ToolType::Pencil);
    }

    void send(QEvent::Type type, const QPointF& at, bool down = true, Qt::KeyboardModifiers mods = {}) {
        const QPointF widget = at + offset;
        QMouseEvent e(type, widget, widget, Qt::LeftButton, down ? Qt::LeftButton : Qt::NoButton, mods);
        QCoreApplication::sendEvent(&canvas, &e);
    }
    void press(const QPointF& at) { send(QEvent::MouseButtonPress, at); }
    void move(const QPointF& at, Qt::KeyboardModifiers mods = {}) { send(QEvent::MouseMove, at, true, mods); }
    void release(const QPointF& at) { send(QEvent::MouseButtonRelease, at, false); }
    void key(int k, Qt::KeyboardModifiers mods = {}) {
        QKeyEvent e(QEvent::KeyPress, k, mods);
        QCoreApplication::sendEvent(&canvas, &e);
    }

    // A wobbly circle, without the pen-up.
    void drawCircle(const QPointF& centre = {200, 200}, double radius = 100) {
        constexpr int kCount = 90;
        for (int i = 0; i <= kCount; ++i) {
            const double t = double(i) / kCount;
            const double a = -kPi / 2.0 + t * 2.0 * kPi;
            const double r = radius * (1.0 + 0.008 * std::sin(t * 23.0));
            const QPointF at = centre + QPointF(r * std::cos(a), r * std::sin(a));
            if (i == 0)
                press(at);
            else
                move(at);
        }
    }
    QPointF circleEnd() const { return QPointF(200, 100); }

    // Until a glide is over and the brush has painted the shape.
    void arrive() {
        QElapsedTimer timer;
        timer.start();
        while (canvas.isPreviewingShape() && timer.elapsed() < 5000)
            wait(5);
        ASSERT_FALSE(canvas.isPreviewingShape());
        ASSERT_FALSE(canvas.isShapeGliding());
    }
    void snapCircle() {
        drawCircle();
        ASSERT_TRUE(canvas.snapHeldStroke());
        arrive();
    }
    void adjustCircle() {
        snapCircle();
        release(circleEnd());
    }

    QImage picture() const { return doc.currentLayer()->pixels.toImage(doc.rect()); }
    const QuickShape& shape() const { return canvas.shapeTool()->edit().shape(); }
    int steps() { return doc.undoStack()->count(); }
    QuickShapePill* pill() const { return canvas.shapePill(); }

    TabletStats stats;
    Document doc;
    ToolBox tools;
    CanvasView canvas;
    const QPointF offset = QRectF(QPointF(), kView).center() - QRectF(doc.rect()).center();  // at 100 % in the middle of the canvas
};

QImage plainCirclePicture() {
    Rig plain;
    plain.drawCircle();
    plain.release(plain.circleEnd());
    return plain.picture();
}

}

TEST(QuickShapesHold, HoldingStillSnaps) {
    Rig r;
    r.drawCircle();
    const QImage drawn = r.picture();
    wait(CanvasView::kShapeHoldMs - 500);
    EXPECT_EQ(r.canvas.shapeTool(), nullptr);
    wait(700);
    ASSERT_NE(r.canvas.shapeTool(), nullptr);
    EXPECT_EQ(r.shape().kind, Kind::Circle);
    EXPECT_NE(r.picture(), drawn);
    EXPECT_TRUE(r.canvas.isPainting());
    // No handles and no pill yet, while the button is down.
    EXPECT_FALSE(r.canvas.shapeTool()->adjusting());
    EXPECT_TRUE(!r.pill() || !r.pill()->isVisibleTo(&r.canvas));
    r.release(r.circleEnd());
    EXPECT_TRUE(r.canvas.shapeTool()->adjusting());
    EXPECT_TRUE(r.canvas.isPainting());
    ASSERT_NE(r.pill(), nullptr);
    EXPECT_TRUE(r.pill()->isVisibleTo(&r.canvas));
    EXPECT_TRUE(r.pill()->shapeButton(Kind::Circle)->isChecked());
    EXPECT_EQ(r.steps(), 0);
}

TEST(QuickShapesHold, MovingRestartsTheHold) {
    Rig r;
    r.drawCircle();
    wait(CanvasView::kShapeHoldMs - 300);
    r.move(r.circleEnd() + QPointF(10, 0));
    r.move(r.circleEnd());
    wait(CanvasView::kShapeHoldMs - 400);
    EXPECT_EQ(r.canvas.shapeTool(), nullptr);  // long enough but for the move

    Rig tremble;
    tremble.drawCircle();
    wait(CanvasView::kShapeHoldMs - 300);
    tremble.move(tremble.circleEnd() + QPointF(CanvasView::kShapeStillPx - 1, 0));
    tremble.move(tremble.circleEnd() - QPointF(0, CanvasView::kShapeStillPx - 1));
    wait(500);
    EXPECT_NE(tremble.canvas.shapeTool(), nullptr);
}

TEST(QuickShapesHold, EarlyReleaseIsPlain) {
    Rig r;
    r.drawCircle();
    r.release(r.circleEnd());
    EXPECT_FALSE(r.canvas.isPainting());
    wait(50);
    EXPECT_FALSE(r.canvas.snapHeldStroke());
    EXPECT_EQ(r.steps(), 1);
}

TEST(QuickShapesSnap, AStrokeThatIsNoShapeGoesOnAsDrawn) {
    Rig r;
    r.press({60, 60});
    for (int i = 1; i <= 40; ++i)
        r.move(QPointF(60 + i * 6, 60 + 40 * std::sin(i * 0.9)));
    EXPECT_FALSE(r.canvas.snapHeldStroke());
    EXPECT_EQ(r.canvas.shapeTool(), nullptr);
    EXPECT_TRUE(r.canvas.isPainting());
    const QImage before = r.picture();
    r.move({320, 300});
    EXPECT_NE(r.picture(), before);
    r.release({320, 300});
    EXPECT_FALSE(r.canvas.isPainting());
    EXPECT_EQ(r.steps(), 1);
}

TEST(QuickShapesSnap, ToolsThatDrawNoLinesDoNotSnap) {
    for (const ToolType type : {ToolType::Blur, ToolType::Smudge}) {
        Rig r;
        ASSERT_TRUE(r.tools.selectToolOfType(type));
        r.drawCircle();
        EXPECT_FALSE(r.canvas.snapHeldStroke());
        EXPECT_EQ(r.canvas.shapeTool(), nullptr);
        r.release(r.circleEnd());
    }
    Rig r;
    r.tools.selectOrCreateToolOfType(ToolType::SelectionPen);
    r.drawCircle();
    EXPECT_FALSE(r.canvas.snapHeldStroke());
    r.release(r.circleEnd());
}

TEST(QuickShapesSnap, LineToolsSnapWithTheirOwnBrush) {
    for (const ToolType type : {ToolType::Brush, ToolType::Marker, ToolType::Eraser}) {
        Rig r;
        ASSERT_TRUE(r.tools.selectToolOfType(type));
        r.doc.paintTarget(r.doc.currentLayerId()).value()->fill(r.doc.rect(), QColor(10, 10, 10));  // for the Eraser to erase
        r.drawCircle();
        EXPECT_TRUE(r.canvas.snapHeldStroke());
        r.release(r.circleEnd());
        r.canvas.acceptShape();
        EXPECT_FALSE(r.canvas.isPainting());
        EXPECT_EQ(r.steps(), 1);
    }
}

TEST(QuickShapesSnap, MovingResizesAndTurns) {
    Rig r;
    r.snapCircle();
    const double width = r.shape().width;
    const QImage smallPicture = r.picture();
    r.move(QPointF(200, 100) + QPointF(0, -1));  // trembling, within the still pixels
    EXPECT_EQ(r.shape().width, width);
    r.move({200, 40});
    EXPECT_NEAR(r.shape().width, width * 1.6, width * 0.03);
    r.release({200, 40});
    EXPECT_NE(r.picture(), smallPicture);
    EXPECT_TRUE(r.canvas.shapeTool()->adjusting());
}

TEST(QuickShapesAdjust, ThePillChangesTheShapeAndThePicture) {
    Rig r;
    r.adjustCircle();
    const QImage circle = r.picture();
    r.pill()->shapeButton(Kind::Square)->click();
    EXPECT_EQ(r.shape().kind, Kind::Square);
    EXPECT_TRUE(r.pill()->shapeButton(Kind::Square)->isChecked());
    EXPECT_FALSE(r.pill()->shapeButton(Kind::Circle)->isChecked());
    EXPECT_NE(r.picture(), circle);
    r.pill()->shapeButton(Kind::Triangle)->click();
    EXPECT_EQ(r.shape().corners.size(), 3u);

    r.pill()->shapeButton(Kind::Polygon)->click();
    EXPECT_EQ(r.canvas.shapeTool()->edit().cornerCount(), 5);
    EXPECT_FALSE(r.pill()->fewerButton()->isEnabled());
    const QImage five = r.picture();
    r.pill()->moreButton()->click();
    EXPECT_EQ(r.canvas.shapeTool()->edit().cornerCount(), 6);
    EXPECT_NE(r.picture(), five);
    EXPECT_TRUE(r.pill()->fewerButton()->isEnabled());
    EXPECT_EQ(r.steps(), 0);
    r.pill()->doneButton()->click();
    EXPECT_EQ(r.canvas.shapeTool(), nullptr);
    EXPECT_FALSE(r.pill()->isVisibleTo(&r.canvas));
    EXPECT_EQ(r.steps(), 1);
}

TEST(QuickShapesAdjust, HandlesResizeMoveAndTurn) {
    Rig r;
    r.adjustCircle();
    const QuickShape start = r.shape();
    const QPointF corner = r.canvas.shapeTool()->edit().boxHandle(QuickShapeEdit::Grip::BoxCorner, 2);
    const QImage before = r.picture();
    r.press(corner);
    r.move(corner + QPointF(40, 40));
    r.release(corner + QPointF(40, 40));
    EXPECT_NEAR(r.shape().width, start.width + 40, 1.0);
    wait(40);  // the repaint waits for the next frame
    EXPECT_NE(r.picture(), before);

    r.press(r.shape().centre);
    r.move(r.shape().centre + QPointF(-15, 5));
    const QPointF moved = start.centre + QPointF(20 - 15, 20 + 5);
    r.release(moved);
    EXPECT_NEAR(r.shape().centre.x(), moved.x(), 1.0);
    EXPECT_NEAR(r.shape().centre.y(), moved.y(), 1.0);
    EXPECT_EQ(r.steps(), 0);
    EXPECT_TRUE(r.canvas.isPainting());
    EXPECT_EQ(r.canvas.shapeTool()->adjusting(), true);
}

TEST(QuickShapesAdjust, EscapeGivesBackTheStrokeAsDrawn) {
    const QImage plain = plainCirclePicture();
    Rig r;
    r.adjustCircle();
    r.pill()->shapeButton(Kind::Square)->click();
    EXPECT_NE(r.picture(), plain);
    r.key(Qt::Key_Escape);
    EXPECT_EQ(r.canvas.shapeTool(), nullptr);
    EXPECT_FALSE(r.canvas.isPainting());
    EXPECT_EQ(r.picture(), plain);
    EXPECT_EQ(r.steps(), 1);
}

TEST(QuickShapesAdjust, CrossAndUndoGoBack) {
    const QImage plain = plainCirclePicture();
    Rig cross;
    cross.adjustCircle();
    cross.pill()->cancelButton()->click();
    EXPECT_EQ(cross.picture(), plain);

    Rig undo;
    undo.adjustCircle();
    undo.key(Qt::Key_Z, Qt::ControlModifier);
    EXPECT_EQ(undo.canvas.shapeTool(), nullptr);
    EXPECT_EQ(undo.picture(), plain);
    EXPECT_EQ(undo.steps(), 1);
}

TEST(QuickShapesAdjust, EscapeGoesBackAndEnds) {
    const QImage plain = plainCirclePicture();
    Rig r;
    r.snapCircle();
    r.key(Qt::Key_Escape);
    EXPECT_EQ(r.canvas.shapeTool(), nullptr);
    EXPECT_FALSE(r.canvas.isPainting());
    EXPECT_EQ(r.picture(), plain);
    r.move({50, 50});
    r.release({50, 50});
    EXPECT_EQ(r.picture(), plain);
    EXPECT_EQ(r.steps(), 1);
}

TEST(QuickShapesAdjust, EnterKeepsTheShapeAsOneUndoStep) {
    Rig r;
    const QImage empty = r.picture();
    r.adjustCircle();
    const QImage shape = r.picture();
    r.key(Qt::Key_Return);
    EXPECT_EQ(r.canvas.shapeTool(), nullptr);
    EXPECT_FALSE(r.canvas.isPainting());
    EXPECT_EQ(r.picture(), shape);
    EXPECT_EQ(r.steps(), 1);
    r.doc.undoStack()->undo();
    EXPECT_EQ(r.picture(), empty);
}

TEST(QuickShapesAdjust, FarPressKeepsTheShape) {
    Rig r;
    r.adjustCircle();
    const QImage shape = r.picture();
    r.press({5, 5});
    EXPECT_EQ(r.canvas.shapeTool(), nullptr);
    EXPECT_EQ(r.steps(), 1);
    EXPECT_TRUE(r.canvas.isPainting());
    r.move({40, 5});
    r.release({40, 5});
    EXPECT_EQ(r.steps(), 2);
    EXPECT_NE(r.picture(), shape);
    EXPECT_FALSE(r.pill()->isVisibleTo(&r.canvas));
}

TEST(QuickShapesAdjust, UsingAnythingElseKeepsTheShapeFirst) {
    Rig r;
    QPushButton elsewhere;
    r.adjustCircle();
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(2, 2), QPointF(2, 2), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&elsewhere, &press);
    EXPECT_EQ(r.canvas.shapeTool(), nullptr);
    EXPECT_FALSE(r.doc.isPainting());
    EXPECT_EQ(r.steps(), 1);
}

TEST(QuickShapesAdjust, ClickingThePillDoesNotEndTheShape) {
    Rig r;
    r.adjustCircle();
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(2, 20), QPointF(2, 20), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(r.pill(), &press);
    EXPECT_NE(r.canvas.shapeTool(), nullptr);
}

TEST(QuickShapesAdjust, PillSitsCentredOnTop) {
    Rig r;
    r.adjustCircle();
    // The canvas with the room it has at 100 % for the pill, which follows the UI size (the canvas's own pixels don't).
    const QSize roomy(test::px(800), test::px(600));
    if (r.canvas.size() != roomy) {
        const QSize before = r.canvas.size();
        r.canvas.resize(roomy);
        QResizeEvent grown(roomy, before);
        QCoreApplication::sendEvent(&r.canvas, &grown);
    }
    const QRect wide = r.pill()->geometry();
    EXPECT_EQ(wide.top(), test::px(12));
    EXPECT_NEAR(wide.center().x(), r.canvas.width() / 2, 1);
    const QSize wideSize = r.canvas.size();
    const QSize narrow(test::px(420), test::px(300));
    r.canvas.resize(narrow);
    QResizeEvent resized(narrow, wideSize);  // a canvas never shown gets none by itself
    QCoreApplication::sendEvent(&r.canvas, &resized);
    EXPECT_LT(r.pill()->width(), wide.width());
    EXPECT_LE(r.pill()->width(), narrow.width());
    EXPECT_NEAR(r.pill()->geometry().center().x(), narrow.width() / 2, 1);
}

TEST(QuickShapesPen, PenSnapsWithPressure) {
    Rig r;
    const auto pen = [&](QEvent::Type type, const QPointF& doc, double pressure) {
        const QPointF at = doc + r.offset;
        QTabletEvent e(type, QPointingDevice::primaryPointingDevice(), at, at, pressure, 0.0, 0.0, 0.0, 0.0, 0.0, Qt::NoModifier,
                       Qt::LeftButton, type == QEvent::TabletRelease ? Qt::NoButton : Qt::LeftButton);
        QCoreApplication::sendEvent(&r.canvas, &e);
        return e.isAccepted();
    };
    constexpr int kCount = 90;
    for (int i = 0; i <= kCount; ++i) {
        const double t = double(i) / kCount, a = -kPi / 2.0 + t * 2.0 * kPi;
        pen(i == 0 ? QEvent::TabletPress : QEvent::TabletMove, QPointF(200, 200) + QPointF(100 * std::cos(a), 100 * std::sin(a)),
            0.2 + 0.8 * t);
    }
    ASSERT_TRUE(r.canvas.snapHeldStroke());
    r.arrive();
    const QImage thinToThick = r.picture();
    pen(QEvent::TabletRelease, {200, 100}, 0.0);
    ASSERT_NE(r.pill(), nullptr);
    EXPECT_TRUE(r.pill()->isVisibleTo(&r.canvas));

    // Over the pill the canvas leaves the pen alone; Qt then gives the pill a mouse press.
    const QPointF overPill = QPointF(r.pill()->geometry().center()) - r.offset;
    EXPECT_FALSE(pen(QEvent::TabletPress, overPill, 0.5));
    EXPECT_FALSE(r.canvas.shapeTool()->isActive());
    pen(QEvent::TabletRelease, overPill, 0.0);

    // A handle answers the pen.
    const QPointF corner = r.canvas.shapeTool()->edit().boxHandle(QuickShapeEdit::Grip::BoxCorner, 2);
    const double width = r.shape().width;
    EXPECT_TRUE(pen(QEvent::TabletPress, corner, 0.5));
    EXPECT_TRUE(r.canvas.shapeTool()->isActive());
    pen(QEvent::TabletMove, corner + QPointF(30, 30), 0.5);
    pen(QEvent::TabletRelease, corner + QPointF(30, 30), 0.0);
    EXPECT_NEAR(r.shape().width, width + 30, 1.0);
    r.canvas.acceptShape();
    EXPECT_EQ(r.steps(), 1);

    // The thin start and the thick end show: the line near its start is narrower than near its end.
    const auto inked = [&](int x0, int x1, int y) {
        int n = 0;
        for (int x = x0; x < x1; ++x)
            n += thinToThick.pixelColor(x, y).alpha() > 0 && thinToThick.pixelColor(x, y).lightness() < 250;
        return n;
    };
    Rig even;
    even.drawCircle();
    ASSERT_TRUE(even.canvas.snapHeldStroke());
    even.arrive();
    EXPECT_NE(thinToThick, even.picture());
    EXPECT_LE(inked(280, 320, 170), inked(70, 120, 170));
    even.release(even.circleEnd());
}

TEST(QuickShapesAdjust, ColourAddedWhenShapeEnds) {
    Rig r;
    test::SignalCounter painted(&r.canvas, &CanvasView::strokePainted);
    r.adjustCircle();
    EXPECT_EQ(painted.count(), 0);
    r.canvas.acceptShape();
    EXPECT_EQ(painted.count(), 1);
}

TEST(QuickShapesHold, TurnedOffStaysAStroke) {
    Rig r;
    r.canvas.setQuickShapes(false, 1000);
    r.drawCircle();
    wait(CanvasView::kShapeHoldMs + 200);
    EXPECT_EQ(r.canvas.shapeTool(), nullptr);
    r.release(r.circleEnd());
    EXPECT_EQ(r.canvas.shapeTool(), nullptr);
}

TEST(QuickShapesHold, TheHoldTimeComesFromTheOption) {
    Rig r;
    r.canvas.setQuickShapes(true, 300);
    r.drawCircle();
    wait(500);
    ASSERT_NE(r.canvas.shapeTool(), nullptr);
}

// How far apart two pictures are as the mean of their pixels' alpha in levels of 255 over the pixels either has.
double apart(const QImage& a, const QImage& b) {
    double sum = 0.0;
    int touched = 0;
    for (int y = 0; y < a.height(); ++y)
        for (int x = 0; x < a.width(); ++x) {
            const int p = qAlpha(a.pixel(x, y)), q = qAlpha(b.pixel(x, y));
            sum += std::abs(p - q);
            touched += p > 0 || q > 0;
        }
    return touched > 0 ? sum / touched : 0.0;
}

TEST(QuickShapesPreview, SlowShapeShowsItsOwnLook) {
    Rig r;
    r.canvas.setShapeLiveRepaintLimit(-1);  // as with a shape too big to repaint in a frame
    r.adjustCircle();
    const QImage painted = r.picture();
    ASSERT_FALSE(painted.isNull());
    const int stepsBefore = r.steps();

    const QPointF handle = r.canvas.shapeTool()->edit().boxHandle(QuickShapeEdit::Grip::BoxCorner, 2);
    const QPointF from = handle;
    r.press(from);
    r.move(from + QPointF(40, 40));
    wait(40);  // it shows at the next frame, and rests later than this
    EXPECT_TRUE(r.canvas.isPreviewingShape());
    const QImage during = r.picture();
    EXPECT_GT(apart(during, painted), 100.0) << "it moved";
    r.canvas.grab();

    r.move(from + QPointF(60, 60));
    wait(300);
    EXPECT_FALSE(r.canvas.isPreviewingShape()) << "it rested";
    EXPECT_NE(r.picture(), painted);
    EXPECT_NE(r.picture(), during);
    r.move(from + QPointF(40, 40));
    r.canvas.acceptShape();
    EXPECT_LT(apart(r.picture(), during), 24.0) << "what showed is what the brush painted there, but for its edge";
    EXPECT_EQ(r.steps(), stepsBefore + 1);
    ASSERT_TRUE(r.doc.undo().ok());
    bool blank = true;
    const QImage undone = r.picture();
    for (int y = 0; y < undone.height() && blank; ++y)
        for (int x = 0; x < undone.width() && blank; ++x)
            blank = qAlpha(undone.pixel(x, y)) == 0;
    EXPECT_TRUE(blank) << "one step takes all of it";
}

TEST(QuickShapesPreview, CancelRestoresTheStroke) {
    Rig r;
    const QImage drawn = plainCirclePicture();
    r.canvas.setShapeLiveRepaintLimit(-1);
    r.adjustCircle();
    const QPointF handle = r.canvas.shapeTool()->edit().boxHandle(QuickShapeEdit::Grip::BoxCorner, 2);
    const QPointF from = handle;
    r.press(from);
    r.move(from + QPointF(40, 40));
    wait(40);
    ASSERT_TRUE(r.canvas.isPreviewingShape());
    r.release(from + QPointF(40, 40));
    r.canvas.cancelShape();
    EXPECT_FALSE(r.canvas.isPreviewingShape());
    EXPECT_EQ(r.picture(), drawn);
}

TEST(QuickShapesGlide, SnapGlidesFromTheStroke) {
    Rig r;
    r.drawCircle();
    const QImage drawn = r.picture();
    ASSERT_TRUE(r.canvas.snapHeldStroke());
    EXPECT_TRUE(r.canvas.isShapeGliding());
    EXPECT_LT(apart(r.picture(), drawn), 24.0) << "it starts where it was drawn";
    r.release(r.circleEnd());
    EXPECT_TRUE(r.canvas.isShapeGliding()) << "lifting the pen lets it go on";
    EXPECT_TRUE(r.canvas.shapeTool()->adjusting());
    r.arrive();
    const QImage arrived = r.picture();
    r.canvas.acceptShape();
    EXPECT_EQ(r.picture(), arrived);
    EXPECT_EQ(r.steps(), 1);

    Rig atOnce;
    atOnce.drawCircle();
    ASSERT_TRUE(atOnce.canvas.snapHeldStroke());
    atOnce.release(atOnce.circleEnd());
    atOnce.key(Qt::Key_Return);
    EXPECT_EQ(atOnce.picture(), arrived) << "kept on the way, it's the same shape";
    EXPECT_EQ(atOnce.steps(), 1);
}

TEST(QuickShapesGlide, PillChangesGlide) {
    Rig r;
    r.adjustCircle();
    const auto glides = [&](QAbstractButton* button) {
        const QImage before = r.picture();
        button->click();
        EXPECT_TRUE(r.canvas.isShapeGliding());
        EXPECT_LT(apart(r.picture(), before), 24.0) << "it starts where it was";
        r.arrive();
        EXPECT_NE(r.picture(), before);
    };
    glides(r.pill()->shapeButton(Kind::Square));
    glides(r.pill()->shapeButton(Kind::Polygon));
    glides(r.pill()->moreButton());
    glides(r.pill()->fewerButton());
    EXPECT_EQ(r.steps(), 0);
    // Another choice on the way goes on from where the line is.
    r.pill()->shapeButton(Kind::Circle)->click();
    wait(40);
    const QImage onTheWay = r.picture();
    r.pill()->shapeButton(Kind::Triangle)->click();
    EXPECT_LT(apart(r.picture(), onTheWay), 60.0);
    EXPECT_TRUE(r.canvas.isShapeGliding());
}

TEST(QuickShapesGlide, HandlesShowOnArrival) {
    Rig r;
    r.adjustCircle();
    const auto handlesShow = [&] {
        QImage overlay(kDoc, QImage::Format_ARGB32_Premultiplied);
        overlay.fill(Qt::transparent);
        QPainter painter(&overlay);
        r.canvas.shapeTool()->paintOverlay(painter, QTransform());
        painter.end();
        QImage none(kDoc, QImage::Format_ARGB32_Premultiplied);
        none.fill(Qt::transparent);
        return overlay != none;
    };
    EXPECT_TRUE(handlesShow());
    r.pill()->shapeButton(Kind::Square)->click();
    EXPECT_FALSE(handlesShow());
    r.arrive();
    EXPECT_TRUE(handlesShow());
}

TEST(QuickShapesGlide, InputEndsItAtOnce) {
    const auto gliding = [](Rig& r) {
        r.adjustCircle();
        r.pill()->shapeButton(Kind::Square)->click();
        EXPECT_TRUE(r.canvas.isShapeGliding());
    };
    Rig press;
    gliding(press);
    const QPointF corner = press.canvas.shapeTool()->edit().boxHandle(QuickShapeEdit::Grip::BoxCorner, 2);
    const double width = press.shape().width;
    press.press(corner);
    EXPECT_FALSE(press.canvas.isShapeGliding());
    press.move(corner + QPointF(30, 30));
    EXPECT_NEAR(press.shape().width, width + 30, 1.0) << "it took the finished shape's handle";
    press.release(corner + QPointF(30, 30));

    Rig key;
    gliding(key);
    key.key(Qt::Key_Shift);
    EXPECT_FALSE(key.canvas.isShapeGliding());
    EXPECT_NE(key.canvas.shapeTool(), nullptr);
    key.arrive();

    Rig cancel;
    gliding(cancel);
    cancel.canvas.cancelShape();
    EXPECT_FALSE(cancel.canvas.isShapeGliding());
    EXPECT_EQ(cancel.picture(), plainCirclePicture());
    EXPECT_EQ(cancel.steps(), 1);
}

// Painting a shape again that is there already takes long for nothing, and a scattered brush would throw its stamps anew.
TEST(QuickShapesRest, UnchangedIsNotRepainted) {
    Rig r;
    r.snapCircle();
    const QImage atRest = r.picture();
    test::SignalCounter painted(&r.doc, &Document::imageChanged);
    r.release(r.circleEnd());
    EXPECT_EQ(painted.count(), 0) << "the pen's lift";
    r.canvas.acceptShape();
    EXPECT_EQ(r.picture(), atRest);
    EXPECT_EQ(r.steps(), 1);
}

// The brush takes many frames to paint a big shape. Each of them, from the snap until the shape is kept, shows the whole line: never the
// canvas without it, nor a part of it.
TEST(QuickShapesRest, EveryFrameHasTheWholeLine) {
    if (QOpenGLContext gl; !gl.create())
        GTEST_SKIP() << "no OpenGL on this platform";
    Rig r(kView);
    r.canvas.show();
    QElapsedTimer shown;
    shown.start();
    while (!r.canvas.isValid() && shown.elapsed() < 5000)
        wait(10);
    ASSERT_TRUE(r.canvas.isValid());
    r.canvas.resetView();
    r.canvas.setZoom(1.0, r.canvas.rect().center());
    r.tools.selectToolOfType(ToolType::WaterColor);  // the slowest
    BrushSettings brush = r.tools.settings();
    brush.size = 1000;  // 100 px
    r.tools.setSettings(brush);

    const QPointF centre(400, 300);
    constexpr double kRadius = 220;
    r.drawCircle(centre, kRadius);
    ASSERT_TRUE(r.canvas.snapHeldStroke());
    // Frames count from here: one drawn within the snap can show the pen's stroke still growing, as a stroke does while its brush
    // catches up.
    std::vector<int> inked;  // px at least half covered by the line's black, in each frame
    QObject::connect(&r.canvas, &QOpenGLWidget::frameSwapped, &r.canvas, [&] {
        r.canvas.makeCurrent();
        QImage frame(r.canvas.size() * r.canvas.devicePixelRatio(), QImage::Format_RGBA8888);
        QOpenGLFunctions* gl = r.canvas.context()->functions();
        gl->glBindFramebuffer(GL_FRAMEBUFFER, r.canvas.defaultFramebufferObject());
        gl->glReadPixels(0, 0, frame.width(), frame.height(), GL_RGBA, GL_UNSIGNED_BYTE, frame.bits());
        r.canvas.doneCurrent();
        int count = 0;
        for (int y = 0; y < frame.height(); ++y)
            for (int x = 0; x < frame.width(); ++x)
                count += qGreen(frame.pixel(x, y)) < 128;
        inked.push_back(count);
    });
    const auto expectWhole = [&](const char* when) {
        wait(50);
        ASSERT_FALSE(inked.empty()) << when;
        const auto [least, most] = std::ranges::minmax(inked);
        EXPECT_GT(least, most * 3 / 4) << when << ", of " << inked.size() << " frames";
        inked.clear();
    };
    r.arrive();
    expectWhole("snapped");
    r.release(centre - QPointF(0, kRadius));
    expectWhole("lifted");
    r.pill()->shapeButton(Kind::Square)->click();
    r.arrive();
    expectWhole("changed");
    r.canvas.acceptShape();
    expectWhole("kept");
}
