// The menus while several frames are selected in the timeline (MainWindowFrames.cpp): Layer becomes Frames, its commands and
// Effects' say they change the selected frames, Selection is disabled; and Canvas's whole-canvas commands say they change all
// frames of an animation.

#include "ScreenshotSupport.h"
#include "core/document/Document.h"
#include "core/options/AppOptions.h"
#include "ui/DocumentTabs.h"
#include "ui/MainWindow.h"
#include "ui/animation/AnimationController.h"
#include "ui/animation/FrameStrip.h"
#include "ui/animation/TimelinePanel.h"

#include <QAction>
#include <QApplication>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QMenuBar>
#include <QMouseEvent>
#include <QStandardPaths>
#include <QStatusBar>

#include <gtest/gtest.h>

#include <memory>

using namespace doodlebold;

namespace {

void settle() {
    for (int i = 0; i < 5; ++i) {
        QCoreApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    }
}

void click(QWidget* w, const QPoint& pos, Qt::KeyboardModifiers mods = {}) {
    for (const QEvent::Type type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
        const Qt::MouseButtons held = type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::MouseButtons(Qt::LeftButton);
        QMouseEvent e(type, QPointF(pos), w->mapToGlobal(QPointF(pos)), Qt::LeftButton, held, mods);
        QCoreApplication::sendEvent(w, &e);
    }
}

// What a menu entry shows after its label: its keys or a note.
QString shownAfterTab(const QAction* a) {
    return a->text().section(QLatin1Char('\t'), 1);
}

class FramesMenuTest : public testing::Test {
protected:
    void SetUp() override {
        QStandardPaths::setTestModeEnabled(true);
        test::applyTheme();
        AppOptions::settings().clear();
        window = std::make_unique<MainWindow>();
        window->resize(test::px(1400), test::px(900));
        window->show();
        settle();
        window->newDocument();
        settle();
        doc = window->tabs()->currentDocument();
    }
    QAction* command(const char* id) { return window->command(QString::fromLatin1(id)); }
    FrameStrip* strip() { return window->animation()->panel()->strip(); }
    QAction* top(const char* name) {
        for (QAction* a : window->menuBar()->actions())
            if (a->objectName() == QLatin1String(name))
                return a;
        return nullptr;
    }
    void showTimeline() {
        if (!command("canvas.showTimeline")->isChecked())
            command("canvas.showTimeline")->trigger();
        settle();
    }
    void frames(int count) {
        while (doc->frameCount() < count)
            command("canvas.newFrame")->trigger();
        settle();
    }
    // Frames `first` … `last` selected with clicks in the timeline, which then was used last.
    void select(int first, int last) {
        click(strip(), strip()->cellRect(first).center());
        if (last != first)
            click(strip(), strip()->cellRect(last).center(), Qt::ShiftModifier);
        settle();
    }
    std::unique_ptr<MainWindow> window;
    Document* doc = nullptr;
};

}

// "Changes all N frames" in place of the shortcut on the seven whole-canvas commands, the real count of every track's frames;
// a picture shows no note.
TEST_F(FramesMenuTest, CanvasWideCommandsSayTheyChangeAllFramesOfAnAnimation) {
    const char* wide[] = {"canvas.size",  "canvas.imageSize", "canvas.trim",    "canvas.flipH",
                          "canvas.flipV", "canvas.rotateCCW", "canvas.rotateCW"};
    for (const char* id : wide)
        EXPECT_EQ(shownAfterTab(command(id)), QString()) << id;
    frames(3);
    ASSERT_TRUE(doc->addTrack());  // a second track of one frame
    settle();
    for (const char* id : wide)
        EXPECT_EQ(shownAfterTab(command(id)), QStringLiteral("Changes all 4 frames")) << id;
    EXPECT_EQ(command("canvas.flipH")->text().section(QLatin1Char('\t'), 0, 0), QStringLiteral("Flip Horizontal"));
    EXPECT_EQ(shownAfterTab(command("canvas.showTimeline")), QStringLiteral("Shift+T")) << "frame commands keep their keys";
}

// One frame selected: the Layer menu as ever. Several: it is named Frames, the commands that make one layer greyed, the rest
// and Effects' saying they change the selected frames, with their keys still working; Bulk Change at the bottom. The Selection
// menu is disabled, keys too, and back with one frame.
TEST_F(FramesMenuTest, SeveralSelectedFramesMakeTheLayerMenuFrames) {
    showTimeline();
    frames(5);
    select(1, 1);
    EXPECT_TRUE(strip()->framesChosen());
    EXPECT_EQ(top("Layer")->text(), QStringLiteral("Layer"));
    EXPECT_FALSE(command("layer.bulkChange")->isVisible());
    EXPECT_EQ(shownAfterTab(command("layer.erase")), QStringLiteral("Delete"));
    EXPECT_EQ(shownAfterTab(command("effects.hueSaturation")), QStringLiteral("Ctrl+U"));
    EXPECT_TRUE(command("layer.newNormal")->isEnabled());
    EXPECT_TRUE(top("Selection")->isEnabled());
    EXPECT_TRUE(command("selection.all")->isEnabled());

    select(1, 4);
    EXPECT_EQ(top("Layer")->text(), QStringLiteral("Frames"));
    EXPECT_EQ(top("Layer")->objectName(), QStringLiteral("Layer"));
    for (const char* id : {"layer.newNormal", "layer.newFolder", "layer.copy", "layer.delete", "layer.fill", "layer.rasterize",
                           "layer.transferDown", "layer.transform"})
        EXPECT_FALSE(command(id)->isEnabled()) << id;
    for (const char* id : {"layer.erase", "layer.mergeVisible", "layer.flatten", "layer.flipH", "layer.flipV", "layer.rotateCCW",
                           "layer.rotateCW", "effects.brightnessContrast", "effects.hueSaturation", "effects.invert",
                           "effects.gaussianBlur", "effects.chromaticAberration"})
        EXPECT_EQ(shownAfterTab(command(id)), QStringLiteral("Changes 4 selected frames")) << id;
    EXPECT_EQ(command("effects.hueSaturation")->shortcut(), QKeySequence(QStringLiteral("Ctrl+U"))) << "keys still work";
    EXPECT_EQ(command("layer.merge")->shortcut(), QKeySequence(QStringLiteral("Ctrl+E")));
    EXPECT_TRUE(command("layer.bulkChange")->isVisible());
    EXPECT_TRUE(command("layer.bulkChange")->isEnabled());
    EXPECT_FALSE(top("Selection")->isEnabled());
    for (const char* id : {"selection.all", "selection.deselect", "selection.invert", "selection.dilate", "selection.show"})
        EXPECT_FALSE(command(id)->isEnabled()) << id;
    EXPECT_EQ(window->findChild<QLabel*>(QStringLiteral("frameStatus"))->text(), QStringLiteral("4 frames selected"));

    // A press elsewhere, on the status bar as on the canvas: the frames are no longer what the keys act on.
    click(window->statusBar(), QPoint(10, 10));
    settle();
    EXPECT_FALSE(strip()->framesChosen());
    EXPECT_EQ(top("Layer")->text(), QStringLiteral("Layer"));
    EXPECT_TRUE(command("layer.newNormal")->isEnabled());
    EXPECT_EQ(shownAfterTab(command("layer.erase")), QStringLiteral("Delete"));
    EXPECT_EQ(shownAfterTab(command("effects.hueSaturation")), QStringLiteral("Ctrl+U"));
    EXPECT_TRUE(top("Selection")->isEnabled());
    EXPECT_TRUE(command("selection.all")->isEnabled());
    EXPECT_FALSE(command("layer.bulkChange")->isVisible());
}

// Ctrl+A in the timeline still selects every frame while Selection is disabled.
TEST_F(FramesMenuTest, CtrlAInTheTimelineStillSelectsEveryFrame) {
    showTimeline();
    frames(4);
    select(0, 1);
    ASSERT_FALSE(command("selection.all")->isEnabled());
    strip()->setFocus();
    QKeyEvent ctrlA(QEvent::KeyPress, Qt::Key_A, Qt::ControlModifier);
    QCoreApplication::sendEvent(strip(), &ctrlA);
    settle();
    EXPECT_EQ(window->animation()->panel()->selectedFrames().size(), 4u);
    EXPECT_FALSE(doc->selection().has_value());
}
