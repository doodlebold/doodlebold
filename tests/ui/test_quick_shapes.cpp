#include "CanvasFrames.h"
#include "ScreenshotSupport.h"
#include "core/document/Document.h"
#include "core/input/TabletStats.h"
#include "core/paint/QuickShape.h"
#include "core/tools/ToolBox.h"
#include "core/tools/ToolBoxStore.h"
#include "ui/CanvasView.h"
#include "ui/DocumentTabs.h"
#include "ui/MainWindow.h"
#include "ui/QuickBar.h"
#include "ui/panels/NavigatorPanel.h"
#include "ui/tools/QuickShapePill.h"
#include "ui/tools/QuickShapeTool.h"
#include "../SignalCounter.h"

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QKeyEvent>
#include <QMenu>
#include <QMenuBar>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QPointingDevice>
#include <QResizeEvent>
#include <QSettings>
#include <QShortcutEvent>
#include <QStandardPaths>
#include <QTabletEvent>
#include <QTemporaryDir>
#include <QWheelEvent>

#include <gtest/gtest.h>

#include <cmath>
#include <memory>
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
    const QImage start = r.picture();
    r.canvas.holdGlideAt(Theme::kMotionBase / 4);
    QElapsedTimer timer;
    timer.start();
    while (r.picture() == start && timer.elapsed() < 5000)
        wait(5);
    const QImage onTheWay = r.picture();
    ASSERT_GT(apart(onTheWay, start), 24.0) << "it moved";
    r.pill()->shapeButton(Kind::Triangle)->click();
    EXPECT_LT(apart(r.picture(), onTheWay), 1.0) << "it goes on from where it was";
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
TEST(QuickShapesRest, EveryFrameHasTheWholeLineOnGl) {
    DOODLEBOLD_NEEDS_SHOWN_FRAMES();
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
    test::ShownFrames frames(r.canvas);
    frames.onFrame = [&](const QImage& frame) {
        int count = 0;
        for (int y = 0; y < frame.height(); ++y)
            for (int x = 0; x < frame.width(); ++x)
                count += qGreen(frame.pixel(x, y)) < 128;
        inked.push_back(count);
    };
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

// Moving the view while a Quick Shape is adjusted.
namespace {

// The Pixel Pen paints its own preview, the others show their stroke's look (StrokeController::showAlong).
constexpr ToolType kPreviewKinds[] = {ToolType::Pencil, ToolType::PixelArtPen};

void expectSameShape(const QuickShape& now, const QuickShape& before, const std::string& what) {
    constexpr double kApart = 1e-6;  // px and radians: only what mapping to the screen and back rounds
    EXPECT_NEAR(now.centre.x(), before.centre.x(), kApart) << what;
    EXPECT_NEAR(now.centre.y(), before.centre.y(), kApart) << what;
    EXPECT_NEAR(now.width, before.width, kApart) << what;
    EXPECT_NEAR(now.height, before.height, kApart) << what;
    EXPECT_NEAR(now.angle, before.angle, kApart) << what;
}

// Every way the canvas can move its view, about places away from the pointer.
struct ViewMove {
    const char* name;
    void (*run)(CanvasView&);
};
constexpr ViewMove kViewMoves[] = {
    {"zoom in", [](CanvasView& c) { c.setZoom(4.0, c.viewCentre()); }},
    {"zoom out", [](CanvasView& c) { c.setZoom(0.2, c.viewCentre()); }},
    {"fit", [](CanvasView& c) { c.fitToWindow(); }},
    {"pan", [](CanvasView& c) { c.scrollBy({250, 130}); }},
    {"rotate", [](CanvasView& c) { c.setRotation(90); }},
    {"flip", [](CanvasView& c) { c.toggleFlip(); }},
};

void send(QWidget* to, QEvent::Type type, const QPointF& at, Qt::KeyboardModifiers mods = {}) {
    QMouseEvent e(type, at, to->mapToGlobal(at), type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                  type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton, mods);
    QCoreApplication::sendEvent(to, &e);
}

// Draws a circle in the middle of the view, `radius` px of the screen, snaps it and lifts the pen, so its handles show.
void openCircleOn(CanvasView& canvas, double radius) {
    const QPointF centre = canvas.viewCentre(), end = centre - QPointF(0, radius);
    constexpr int kCount = 90;
    send(&canvas, QEvent::MouseButtonPress, end);
    for (int i = 1; i <= kCount; ++i) {
        const double a = -kPi / 2.0 + 2.0 * kPi * i / kCount;
        send(&canvas, QEvent::MouseMove, centre + QPointF(radius * std::cos(a), radius * std::sin(a)));
    }
    ASSERT_TRUE(canvas.snapHeldStroke());
    send(&canvas, QEvent::MouseButtonRelease, end);
    ASSERT_TRUE(test::waitUntil([&] { return !canvas.isPreviewingShape(); }));
}

// The main window with a circle on its canvas, snapped and its handles showing.
class QuickShapesView : public testing::Test {
protected:
    void SetUp() override {
        QStandardPaths::setTestModeEnabled(true);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir.path());
        test::applyTheme();
        QFile::remove(ToolBoxStore::defaultPath());
        window = std::make_unique<MainWindow>();
        window->resize(1500, 950);
        window->newDocument();
        window->show();
        wait(20);
        canvas = window->tabs()->currentCanvas();
        doc = window->tabs()->currentDocument();
        startSteps = doc->undoStack()->count();
    }
    // The window saves the tools chosen here, which the next test's window would start with.
    void TearDown() override {
        window.reset();
        QFile::remove(ToolBoxStore::defaultPath());
    }

    void openShape() {
        window->tools()->selectOrCreateToolOfType(ToolType::Pencil);
        canvas->setZoom(1.0, canvas->viewCentre());
        openCircleOn(*canvas, 100.0);
        ASSERT_NE(canvas->shapeTool(), nullptr);
        shape = canvas->shapeTool()->edit().shape();
        picture = pixels();
    }

    static void click(QWidget* on, const QPointF& at) {
        send(on, QEvent::MouseButtonPress, at);
        send(on, QEvent::MouseButtonRelease, at);
    }
    static void click(QWidget* on) { click(on, QRectF(on->rect()).center()); }
    void key(QEvent::Type type, int k, Qt::KeyboardModifiers mods = {}) {
        QKeyEvent e(type, k, mods);
        QCoreApplication::sendEvent(canvas, &e);
    }
    void wheel(int notches, Qt::KeyboardModifiers mods) {
        const QPointF at = canvas->viewCentre() + QPointF(70, 40);
        constexpr int kNotch = 120;  // Qt's angle for one
        QWheelEvent e(at, canvas->mapToGlobal(at), {}, {0, notches * kNotch}, Qt::NoButton, mods, Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(canvas, &e);
    }
    QAction* command(const char* id) const { return window->command(QString::fromLatin1(id)); }
    // As Qt sends it once the key is pressed in the window.
    void shortcut(const char* id) {
        QAction* action = command(id);
        ASSERT_NE(action, nullptr) << id;
        QShortcutEvent e(action->shortcut());
        QCoreApplication::sendEvent(action, &e);
    }
    QMenu* menu(const char* name) const {
        for (QAction* top : window->menuBar()->actions())
            if (top->objectName() == QLatin1String(name))
                return top->menu();
        return nullptr;
    }
    void openMenu(const char* name) {
        QMenuBar* bar = window->menuBar();
        send(bar, QEvent::MouseButtonPress, bar->actionGeometry(menu(name)->menuAction()).center());
        ASSERT_TRUE(menu(name)->isVisible()) << name;
    }

    QImage pixels() const { return doc->currentLayer()->pixels.toImage(doc->rect()); }
    int steps() const { return doc->undoStack()->count() - startSteps; }

    // Still there as it was, with its handles answering where they show.
    void expectKept(const std::string& what) {
        ASSERT_NE(canvas->shapeTool(), nullptr) << what;
        EXPECT_TRUE(canvas->shapeTool()->adjusting()) << what;
        EXPECT_TRUE(canvas->shapePillShown()) << what;
        EXPECT_EQ(steps(), 0) << what;
        EXPECT_EQ(pixels(), picture) << what;
        const QPointF handle = canvas->shapeTool()->edit().boxHandle(QuickShapeEdit::Grip::BoxCorner, 2);
        const QPointF at = test::widgetToDocument(*canvas).inverted().map(handle);
        send(canvas, QEvent::MouseButtonPress, at);
        ASSERT_NE(canvas->shapeTool(), nullptr) << what << ": the press missed the handle";
        EXPECT_TRUE(canvas->shapeTool()->isActive()) << what;
        send(canvas, QEvent::MouseButtonRelease, at);
        expectSameShape(canvas->shapeTool()->edit().shape(), shape, what);
    }
    void expectAccepted(const std::string& what) {
        EXPECT_EQ(canvas->shapeTool(), nullptr) << what;
        EXPECT_EQ(steps(), 1) << what;
        EXPECT_EQ(pixels(), picture) << what;
    }

    QTemporaryDir settingsDir;
    std::unique_ptr<MainWindow> window;
    CanvasView* canvas = nullptr;
    Document* doc = nullptr;
    int startSteps = 0;
    QuickShape shape;
    QImage picture;
};

}

TEST_F(QuickShapesView, ViewKeysKeepTheShape) {
    openShape();
    for (const char* id : {"view.zoomInAtCursor", "view.zoomOutAtCursor", "view.zoomIn", "view.zoomOut", "view.fit", "view.scale100",
                           "view.rotateCW", "view.rotateCCW", "view.resetAngle", "view.flip", "view.flip", "view.resetPosition"}) {
        shortcut(id);
        expectKept(id);
        if (HasFatalFailure())
            return;
    }
}

TEST_F(QuickShapesView, NavigatorKeepsTheShape) {
    openShape();
    auto* navigator = window->findChild<NavigatorPanel*>();
    for (const char* name : {"zoomBar", "zoomInButton", "zoomOutButton", "actualPixelsButton", "angleBar", "rotateCwButton",
                             "rotateCcwButton", "resetAngleButton", "flipButton", "flipButton", "navigatorPreview"}) {
        auto* control = navigator->findChild<QWidget*>(QString::fromLatin1(name));
        ASSERT_NE(control, nullptr) << name;
        click(control);
        // The bars' middles can leave the shape out of view, where no press reaches its handles.
        canvas->centreOn(shape.centre);
        expectKept(name);
        if (HasFatalFailure())
            return;
    }
}

TEST_F(QuickShapesView, QuickBarKeepsTheShape) {
    openShape();
    QuickBar* bar = window->quickBar();
    for (const char* id : {"view.zoomOut", "view.zoomIn", "view.rotateCCW", "view.rotateCW", "view.resetAngle", "view.flip", "view.flip",
                           "view.resetPosition"}) {
        click(bar->widgetForAction(command(id)));
        expectKept(id);
        if (HasFatalFailure())
            return;
    }
    for (const char* name : {"zoomCombo", "angleCombo"}) {
        auto* combo = bar->findChild<QComboBox*>(QString::fromLatin1(name));
        send(combo, QEvent::MouseButtonPress, QRectF(combo->rect()).center());
        combo->hidePopup();
        expectKept(name);
    }
}

TEST_F(QuickShapesView, ViewMenuKeepsTheShape) {
    openShape();
    openMenu("View");
    click(menu("View"), menu("View")->actionGeometry(command("view.zoomIn")).center());
    EXPECT_NEAR(canvas->zoom(), 1.5, 1e-9);
    expectKept("View menu");
    // Its list of canvases works on more than the view.
    openMenu("View");
    QMenu* view = menu("View");
    click(view, view->actionGeometry(view->actions().last()).center());
    expectAccepted("list of views");
}

// Before the question whether to save, which goes by the undo steps there are.
TEST(QuickShapesClose, ClosingAcceptsTheShape) {
    class Tabs : public DocumentTabs {
    public:
        using DocumentTabs::DocumentTabs;
        int asked = 0;

    protected:
        UnsavedChoice askUnsaved(const Document*) override {
            ++asked;
            return UnsavedChoice::Cancel;
        }
    };
    TabletStats stats;
    ToolBox tools;
    Tabs tabs(&stats);
    tabs.resize(800, 600);
    tools.selectToolOfType(ToolType::Pencil);
    auto* doc = new Document(kDoc, Qt::white);
    CanvasView* canvas = tabs.addDocument(doc);
    canvas->setToolBox(&tools);
    canvas->resetView();
    openCircleOn(*canvas, 60.0);
    ASSERT_NE(canvas->shapeTool(), nullptr);
    EXPECT_FALSE(tabs.requestCloseTab(0));
    EXPECT_EQ(tabs.asked, 1);
    EXPECT_EQ(canvas->shapeTool(), nullptr);
    EXPECT_EQ(doc->undoStack()->count(), 1);
}

TEST_F(QuickShapesView, OtherMenusAcceptTheShape) {
    openShape();
    openMenu("Edit");
    expectAccepted("Edit menu");
    menu("Edit")->close();
}

TEST_F(QuickShapesView, OtherCommandsAcceptTheShape) {
    for (const char* id : {"tool.brush", "tool.zoom", "view.next", "selection.show"}) {
        openShape();
        shortcut(id);
        expectAccepted(id);
        ASSERT_TRUE(doc->undo().ok());
    }
}

TEST_F(QuickShapesView, WheelAndHeldKeysKeepTheShape) {
    openShape();
    for (const Qt::KeyboardModifiers mods : {Qt::KeyboardModifiers(), Qt::KeyboardModifiers(Qt::ControlModifier)})
        for (const int notches : {2, -3}) {
            wheel(notches, mods);
            expectKept("wheel");
        }
    for (const auto& [name, held, mods] : {std::tuple{"pan", 0, Qt::KeyboardModifiers()},
                                           std::tuple{"zoom", int(Qt::Key_Control), Qt::KeyboardModifiers(Qt::ControlModifier)},
                                           std::tuple{"rotate", int(Qt::Key_Alt), Qt::KeyboardModifiers(Qt::AltModifier)}}) {
        if (held)
            key(QEvent::KeyPress, held, mods);
        key(QEvent::KeyPress, Qt::Key_Space, mods);
        const QPointF from = canvas->viewCentre() + QPointF(80, 0), to = from + QPointF(30, 20);
        send(canvas, QEvent::MouseButtonPress, from, mods);
        send(canvas, QEvent::MouseMove, to, mods);
        send(canvas, QEvent::MouseButtonRelease, to, mods);
        key(QEvent::KeyRelease, Qt::Key_Space, mods);
        if (held)
            key(QEvent::KeyRelease, held);
        expectKept(name);
    }
    key(QEvent::KeyPress, Qt::Key_Left);
    expectKept("arrow key");
    const QPointF from = canvas->viewCentre(), to = from + QPointF(30, 20);
    for (const auto& [type, at] : {std::pair{QEvent::MouseButtonPress, from}, std::pair{QEvent::MouseMove, to},
                                   std::pair{QEvent::MouseButtonRelease, to}}) {
        QMouseEvent e(type, at, canvas->mapToGlobal(at), type == QEvent::MouseMove ? Qt::NoButton : Qt::MiddleButton,
                      type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::MiddleButton, Qt::NoModifier);
        QCoreApplication::sendEvent(canvas, &e);
    }
    expectKept("middle button");
}

// A handle or the pen held down stays with the shape when the view moves under it: the shape doesn't jump to where the pointer now is.
TEST(QuickShapesHeld, ViewMovesLeaveTheShape) {
    for (const ViewMove& view : kViewMoves) {
        for (const bool snapped : {true, false}) {
            Rig r;
            QPointF at;  // on the screen
            if (snapped) {
                r.snapCircle();
                r.move({200, 60});
                at = QPointF(200, 60) + r.offset;
            } else {
                r.adjustCircle();
                const QPointF corner = r.canvas.shapeTool()->edit().boxHandle(QuickShapeEdit::Grip::BoxCorner, 2);
                r.press(corner);
                r.move(corner + QPointF(20, 20));
                at = corner + QPointF(20, 20) + r.offset;
            }
            const std::string what = std::string(view.name) + (snapped ? ", pen down" : ", handle held");
            const QuickShape before = r.shape();
            view.run(r.canvas);
            r.send(QEvent::MouseMove, at - r.offset);
            expectSameShape(r.shape(), before, what);
            r.send(QEvent::MouseMove, at - r.offset + QPointF(0, 12));
            EXPECT_NE(r.shape().width, before.width) << what << ": it still follows the pointer";
            EXPECT_GT(r.shape().width, before.width / 2) << what;
            r.send(QEvent::MouseButtonRelease, at - r.offset + QPointF(0, 12), false);
            EXPECT_NE(r.canvas.shapeTool(), nullptr) << what;
        }
    }
}

namespace {

// What a shape leaves on the layer, resized by a handle and changed to a square, with or without the view moving at every turn: after
// the snap, on the way of a glide, and while the handle is held. `frame` shows the canvas once.
struct Painted {
    QImage preview, kept, undone, cancelled;
    int steps = 0;
};

Painted paintedWhileMoving(ToolType type, bool moves, const std::function<void(Rig&)>& frame) {
    Painted out;
    for (const bool keep : {true, false}) {
        Rig r;
        r.tools.selectOrCreateToolOfType(type);
        r.canvas.setShapeLiveRepaintLimit(-1);  // as with a shape too big to repaint in a frame
        frame(r);
        r.canvas.resetView();
        const auto look = [&](double zoom) {
            if (moves)
                r.canvas.setZoom(zoom, r.canvas.viewCentre());
            frame(r);
        };
        r.drawCircle();
        EXPECT_TRUE(r.canvas.snapHeldStroke());
        look(0.2);
        r.arrive();
        look(1.0);
        r.release(r.circleEnd());
        r.pill()->shapeButton(Kind::Square)->click();
        look(0.4);
        EXPECT_TRUE(r.canvas.isShapeGliding());
        r.arrive();
        look(1.0);
        const QPointF corner = r.canvas.shapeTool()->edit().boxHandle(QuickShapeEdit::Grip::BoxCorner, 2);
        r.press(corner);
        r.move(corner + QPointF(40, 40));
        look(0.2);
        look(3.0);
        look(1.0);
        r.move(corner + QPointF(40, 40));
        wait(40);  // it shows at the next frame, and rests later than this
        if (keep)
            out.preview = r.picture();
        r.release(corner + QPointF(40, 40));
        look(0.25);
        if (!keep) {
            r.canvas.cancelShape();
            out.cancelled = r.picture();
            continue;
        }
        r.canvas.acceptShape();
        frame(r);
        out.kept = r.picture();
        out.steps = r.steps();
        for (const int level : {1, 2})
            EXPECT_EQ(r.doc.reducedDisplayImage(level), test::reducedLayersOf(r.doc, level)) << "shown zoomed out by 2^" << level;
        EXPECT_TRUE(r.doc.undo().ok());
        out.undone = r.picture();
    }
    return out;
}

void expectPaintedAsUnmoved(const std::function<void(Rig&)>& frame) {
    for (const ToolType type : kPreviewKinds) {
        const std::string what = type == ToolType::Pencil ? "Pencil" : "Pixel Pen";
        const Painted moved = paintedWhileMoving(type, true, frame), still = paintedWhileMoving(type, false, frame);
        EXPECT_EQ(moved.kept, still.kept) << what;
        EXPECT_EQ(moved.steps, 1) << what;
        EXPECT_EQ(moved.undone, still.undone) << what;
        EXPECT_EQ(moved.cancelled, still.cancelled) << what << ": the stroke as drawn";
        if (type == ToolType::PixelArtPen)
            EXPECT_EQ(moved.preview, moved.kept) << what << ": it previews what it paints";
        else
            EXPECT_LT(apart(moved.preview, moved.kept), 24.0) << what << ": what showed is what's painted, but for its edge";
    }
}

}

TEST(QuickShapesZoomed, PaintsAsIfNotZoomed) {
    expectPaintedAsUnmoved([](Rig&) {});
}

// With frames shown the stroke paints on its own thread, at the scale the view shows.
TEST(QuickShapesZoomed, PaintsAsIfNotZoomedOnGl) {
    DOODLEBOLD_NEEDS_SHOWN_FRAMES();
    expectPaintedAsUnmoved([](Rig& r) {
        r.canvas.show();
        ASSERT_TRUE(test::waitUntil([&] { return r.canvas.isValid(); }));
        test::ShownFrames frames(r.canvas);
        r.canvas.update();
        EXPECT_TRUE(frames.next());
    });
}
