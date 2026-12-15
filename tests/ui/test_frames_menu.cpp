// The menus while several frames are selected in the timeline (MainWindowFrames.cpp): Layer becomes Frames, its commands and
// Effects' say they change the selected frames, Selection is disabled; and Canvas's whole-canvas commands say they change all
// frames of an animation.

#include "ScreenshotSupport.h"
#include "core/animation/AnimationOps.h"
#include "core/document/Document.h"
#include "core/options/AppOptions.h"
#include "ui/DocumentTabs.h"
#include "ui/EffectController.h"
#include "ui/EffectDialog.h"
#include "ui/MainWindow.h"
#include "ui/animation/AnimationController.h"
#include "ui/animation/FrameStrip.h"
#include "ui/animation/TimelinePanel.h"
#include "ui/panels/LayerPanel.h"

#include <QAction>
#include <QApplication>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPushButton>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTimer>
#include <QUndoStack>

#include <gtest/gtest.h>

#include <functional>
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

const QString kLines = QStringLiteral("Lines");

// Answers the next question asked: what it said goes in `asked` (its text, then its informative text), `look` sees the box, its
// picture is kept as `shot` when given, and its own button or Cancel is clicked. It waits for the question, which may come after
// other events, as after a menu closes.
void answer(QString& asked, bool go, const QString& shot = {}, std::function<void(QMessageBox*)> look = {}) {
    QTimer::singleShot(0, [&asked, go, shot, look] {
        auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        if (!box) {
            answer(asked, go, shot, look);
            return;
        }
        asked = box->text() + QLatin1Char('\n') + box->informativeText();
        if (look)
            look(box);
        if (!shot.isEmpty())
            EXPECT_TRUE(test::saveScreenshot(box->grab(), shot));
        (go ? box->findChild<QPushButton*>(QStringLiteral("framesConfirmGo")) : box->button(QMessageBox::Cancel))->click();
    });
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
    // Five frames. Frames 2 to 5 (1 … 4 from 0) have a layer "Lines" over the first, filled; frame 1 has none. The playhead on
    // frame 3, "Lines" current.
    void linesInFrames() {
        showTimeline();
        frames(5);
        for (int f = 1; f < 5; ++f) {
            ASSERT_TRUE(doc->goToFrame(f));
            ASSERT_TRUE(doc->addLayer());
            LayerProps props = doc->currentLayer()->props;
            props.name = kLines;
            ASSERT_TRUE(doc->setLayerProps(doc->currentLayerId(), props));
            ASSERT_TRUE(doc->fillLayer(doc->currentLayerId(), QColor(40 * f, 0, 0)));
        }
        ASSERT_TRUE(doc->goToFrame(2));
        settle();
    }
    QStringList namesIn(int frame) const {
        QStringList out;
        for (const LayerNode* n : animation_ops::ownLayers(doc->state(), frame).nodes)
            out << n->props.name;
        return out;
    }
    // The first pixel of frame `frame`'s layer "Lines".
    QColor linesAt(int frame, QPoint at = QPoint(0, 0)) const {
        for (const LayerNode* n : animation_ops::ownLayers(doc->state(), frame).nodes)
            if (n->props.name == kLines)
                return n->pixels.isEmpty() ? QColor() : QColor::fromRgba(n->pixels.toImage(QRect(at, QSize(1, 1))).pixel(0, 0));
        return {};
    }
    // Clear from the Frames menu itself, as a click on it chooses it.
    void clearFromTheMenu() {
        QMenu* layer = top("Layer")->menu();
        layer->popup(window->mapToGlobal(QPoint(0, 0)));
        settle();
        layer->setActiveAction(command("layer.erase"));
        QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
        QCoreApplication::sendEvent(layer, &enter);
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
    for (const char* id :
         {"layer.erase", "layer.mergeVisible", "layer.flatten", "layer.flipH", "layer.flipV", "layer.rotateCCW", "layer.rotateCW",
          "effects.brightnessContrast", "effects.hueSaturation", "effects.invert", "effects.gaussianBlur", "effects.chromaticAberration"})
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

// With several frames selected the Delete key deletes them, as ever; Clear is reached from the Frames menu only.
TEST_F(FramesMenuTest, DeleteDeletesTheSelectedFrames) {
    linesInFrames();
    select(1, 3);
    command("layer.erase")->trigger();  // the key, not the menu
    settle();
    EXPECT_EQ(doc->frameCount(), 2);
    ASSERT_TRUE(doc->undo());
    EXPECT_EQ(doc->frameCount(), 5);
}

// Frames › Clear asks first, with a red button; Cancel changes nothing. Then every layer of each selected frame goes, one empty
// layer left, the other frames as they were, in one undo step.
TEST_F(FramesMenuTest, ClearFromTheFramesMenuLeavesEachSelectedFrameOneEmptyLayer) {
    linesInFrames();
    select(1, 3);
    const int steps = doc->undoStack()->count();
    QString asked;
    answer(asked, false);
    clearFromTheMenu();
    EXPECT_TRUE(
        asked.startsWith(QStringLiteral("Clear 3 selected frames? Every layer in each of them is deleted, leaving one empty layer.")))
        << asked.toStdString();
    EXPECT_EQ(doc->undoStack()->count(), steps);
    EXPECT_EQ(doc->frameCount(), 5);
    EXPECT_EQ(namesIn(2), (QStringList{QStringLiteral("Layer1"), kLines}));

    select(1, 3);
    bool red = false;
    answer(asked, true, QStringLiteral("frames_clear_confirm"), [&red](QMessageBox* box) {
        const auto* go = box->findChild<QPushButton*>(QStringLiteral("framesConfirmGo"));
        red = go->text() == QStringLiteral("Clear") && go->property("role").toString() == QStringLiteral("destructive") &&
              box->defaultButton() == box->button(QMessageBox::Cancel);
    });
    clearFromTheMenu();
    EXPECT_TRUE(red) << "a red Clear, Cancel the default";
    EXPECT_EQ(doc->undoStack()->count(), steps + 1);
    EXPECT_EQ(doc->frameCount(), 5);
    for (const int f : {1, 2, 3}) {
        EXPECT_EQ(namesIn(f), QStringList{QStringLiteral("Layer1")}) << f;
        EXPECT_TRUE(animation_ops::ownLayers(doc->state(), f).nodes.front()->pixels.isEmpty()) << f;
    }
    EXPECT_EQ(namesIn(4), (QStringList{QStringLiteral("Layer1"), kLines}));
    ASSERT_TRUE(doc->undo());
    EXPECT_EQ(namesIn(2), (QStringList{QStringLiteral("Layer1"), kLines}));
}

// A Frames command acts in each selected frame on the layer named as the current layer; a frame without one is named in the
// question and left as it was. Cancel changes nothing; one undo step takes it back.
TEST_F(FramesMenuTest, AFramesCommandChangesTheLayerOfTheCurrentLayersNameInEachFrame) {
    linesInFrames();
    // Frame 3's Lines is a band, blue at its left edge and red beyond: a flip turns it about itself, as Layer's Flip turns a layer.
    for (const int f : {1, 2, 3, 4}) {
        ASSERT_TRUE(doc->goToFrame(f));
        ASSERT_TRUE(doc->clearLayer(doc->currentLayerId()));
    }
    ASSERT_TRUE(doc->goToFrame(2));
    {
        const LayerId id = doc->currentLayerId();
        auto target = doc->paintTarget(id);
        ASSERT_TRUE(target);
        const QRect band(0, 0, 4, doc->size().height());
        TileMap before;
        const QRect tiles = target.value()->tileRange(band);
        for (int ty = tiles.top(); ty <= tiles.bottom(); ++ty)
            for (int tx = tiles.left(); tx <= tiles.right(); ++tx)
                before[TileCoord{tx, ty}] = target.value()->tileShared(tx, ty);
        target.value()->fill(band, Qt::red);
        target.value()->fill(QRect(0, 0, 1, doc->size().height()), Qt::blue);
        doc->notifyPixelsChanged(id, band);
        doc->commitPixelEdit(id, before, QStringLiteral("Paint"));
    }
    select(0, 2);
    const int steps = doc->undoStack()->count();
    QString asked;
    answer(asked, false);
    command("layer.flipH")->trigger();
    settle();
    EXPECT_TRUE(asked.startsWith(QStringLiteral("Flip Horizontal the layer named Lines in 3 selected frames?\n"))) << asked.toStdString();
    EXPECT_TRUE(asked.contains(QStringLiteral("Frame 1 has no layer named Lines, so it is left as it is."))) << asked.toStdString();
    EXPECT_EQ(doc->undoStack()->count(), steps);

    select(0, 2);
    answer(asked, true, QStringLiteral("frames_command_confirm"));
    command("layer.flipH")->trigger();
    settle();
    EXPECT_EQ(doc->undoStack()->count(), steps + 1);
    EXPECT_EQ(linesAt(2, QPoint(0, 0)), QColor(Qt::red));
    EXPECT_EQ(linesAt(2, QPoint(3, 0)), QColor(Qt::blue));
    EXPECT_EQ(namesIn(0), QStringList{QStringLiteral("Layer1")}) << "no Lines: left as it was";
    ASSERT_TRUE(doc->undo());
    EXPECT_EQ(linesAt(2, QPoint(0, 0)), QColor(Qt::blue));
}

// The keys still work: Ctrl+U's effect, and an effect without a dialog, change the named layer in each selected frame.
TEST_F(FramesMenuTest, EffectsChangeTheNamedLayerInEachSelectedFrame) {
    linesInFrames();
    select(2, 4);
    const QColor before3 = linesAt(3), before1 = linesAt(1);
    QString asked;
    answer(asked, true);
    command("effects.invert")->trigger();
    settle();
    EXPECT_TRUE(asked.startsWith(QStringLiteral("Invert the layer named Lines in 3 selected frames?"))) << asked.toStdString();
    EXPECT_EQ(linesAt(3), QColor(255 - before3.red(), 255, 255));
    EXPECT_EQ(linesAt(1), before1) << "not selected";

    // With a dialog: it shows the effect on the current layer; OK changes every selected frame, the current one once.
    const int steps = doc->undoStack()->count();
    answer(asked, true);
    command("effects.invert")->trigger();  // back as they were
    settle();
    answer(asked, true);
    command("effects.desaturate")->trigger();
    settle();
    EXPECT_EQ(doc->undoStack()->count(), steps + 2);
    answer(asked, true);
    command("effects.brightnessContrast")->trigger();
    settle();
    EffectDialog* dialog = window->effects()->dialog();
    ASSERT_TRUE(dialog);
    dialog->setValue(0, 50);  // brighter
    emit dialog->okRequested();
    settle();
    EXPECT_EQ(doc->undoStack()->count(), steps + 3);
    EXPECT_FALSE(window->effects()->isBusy());
}

// The Layers panel greyed, saying so, while several frames are selected; as it was with one, or after a press elsewhere.
TEST_F(FramesMenuTest, TheLayersPanelIsGreyedWhileSeveralFramesAreSelected) {
    linesInFrames();
    auto* layers = window->findChild<LayerPanel*>();
    ASSERT_TRUE(layers);
    auto* note = layers->findChild<QLabel*>(QStringLiteral("multipleFramesNote"));
    ASSERT_TRUE(note);
    EXPECT_EQ(note->text(), QStringLiteral("Multiple frames selected"));
    select(2, 2);
    EXPECT_FALSE(layers->framesSelected());
    EXPECT_TRUE(note->isHidden());
    EXPECT_TRUE(layers->findChild<QWidget*>(QStringLiteral("layerTree"))->isEnabled());
    select(1, 3);
    EXPECT_TRUE(layers->framesSelected());
    EXPECT_FALSE(note->isHidden());
    for (const char* name : {"layerTree", "opacityBar", "blendModeCombo", "newLayerButton", "deleteButton"})
        EXPECT_FALSE(layers->findChild<QWidget*>(QString::fromLatin1(name))->isEnabled()) << name;
    settle();
    EXPECT_TRUE(test::saveScreenshot(layers->grab(), QStringLiteral("frames_layers_panel")));
    EXPECT_TRUE(test::saveScreenshot(window->grab(), QStringLiteral("frames_window")));
    click(window->statusBar(), QPoint(10, 10));
    settle();
    EXPECT_FALSE(layers->framesSelected());
    EXPECT_TRUE(note->isHidden());
    EXPECT_TRUE(layers->findChild<QWidget*>(QStringLiteral("opacityBar"))->isEnabled());
}
