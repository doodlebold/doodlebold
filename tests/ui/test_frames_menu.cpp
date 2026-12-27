// The menus while several frames are selected in the timeline (MainWindowFrames.cpp): Layer becomes Frames, its commands and
// Effects' say they change the selected frames, Selection is disabled; and Canvas's whole-canvas commands say they change all
// frames of an animation.

#include "ScreenshotSupport.h"
#include "core/animation/AnimationOps.h"
#include "core/document/Document.h"
#include "core/options/AppOptions.h"
#include "ui/BulkChangeDialog.h"
#include "ui/CanvasView.h"
#include "ui/DocumentTabs.h"
#include "ui/EffectController.h"
#include "ui/EffectDialog.h"
#include "ui/MainWindow.h"
#include "ui/ValueBar.h"
#include "ui/animation/AnimationController.h"
#include "ui/animation/FrameStrip.h"
#include "ui/animation/TimelinePanel.h"
#include "ui/panels/LayerPanel.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QKeyEvent>
#include <QLineEdit>
#include <QRadioButton>
#include <QSpinBox>
#include <QLabel>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPushButton>
#include <QShortcutEvent>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTimer>
#include <QToolBar>
#include <QTreeView>
#include <QUndoStack>

#include <gtest/gtest.h>

#include <algorithm>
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
// Tries enough for a question that comes once a menu has closed; none past that.
constexpr int kAnswerTries = 1000;
void answer(QString& asked, bool go, const QString& shot = {}, std::function<void(QMessageBox*)> look = {}, int tries = kAnswerTries) {
    QTimer::singleShot(0, [&asked, go, shot, look, tries] {
        auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        if (!box) {
            if (tries > 0)
                answer(asked, go, shot, look, tries - 1);
            return;
        }
        asked = box->text() + QLatin1Char('\n') + box->informativeText();
        QCoreApplication::processEvents();  // what the box itself does once it shows (Clear's no default)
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
TEST_F(FramesMenuTest, CanvasCommandsSayAllFrames) {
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
TEST_F(FramesMenuTest, LayerMenuBecomesFrames) {
    showTimeline();
    frames(5);
    select(1, 1);
    EXPECT_TRUE(strip()->framesChosen());
    EXPECT_EQ(top("Layer")->text(), QStringLiteral("Layer"));
    EXPECT_FALSE(command("layer.bulkChange")->isVisible());
    EXPECT_EQ(shownAfterTab(command("layer.erase")), QStringLiteral("Delete"));
    EXPECT_EQ(shownAfterTab(command("effects.hueSaturation")), QStringLiteral("Ctrl+U"));
    EXPECT_TRUE(command("layer.newNormal")->isEnabled());
    EXPECT_TRUE(top("Selection")->isVisible());
    EXPECT_TRUE(command("selection.all")->isEnabled());

    select(1, 4);
    EXPECT_EQ(top("Layer")->text(), QStringLiteral("Frames"));
    EXPECT_EQ(top("Layer")->objectName(), QStringLiteral("Layer"));
    for (const char* id :
         {"layer.newNormal", "layer.newFolder", "layer.copy", "layer.delete", "layer.fill", "layer.rasterize", "layer.transferDown",
          "layer.transform", "layer.styles", "layer.copyStyles", "layer.pasteStyles", "layer.clearStyles"})
        EXPECT_FALSE(command(id)->isEnabled()) << id;
    for (const char* id :
         {"layer.erase", "layer.mergeVisible", "layer.flatten", "layer.flipH", "layer.flipV", "layer.rotateCCW", "layer.rotateCW",
          "effects.brightnessContrast", "effects.hueSaturation", "effects.invert", "effects.gaussianBlur", "effects.chromaticAberration"})
        EXPECT_EQ(shownAfterTab(command(id)), QStringLiteral("Changes 4 selected frames")) << id;
    EXPECT_EQ(command("effects.hueSaturation")->shortcut(), QKeySequence(QStringLiteral("Ctrl+U"))) << "keys still work";
    EXPECT_EQ(command("layer.merge")->shortcut(), QKeySequence(QStringLiteral("Ctrl+E")));
    EXPECT_TRUE(command("layer.merge")->isEnabled()) << "each frame's own layers decide, not the current frame's one";
    EXPECT_TRUE(command("layer.bulkChange")->isVisible());
    EXPECT_TRUE(command("layer.bulkChange")->isEnabled());
    EXPECT_FALSE(top("Selection")->isVisible()) << "gone from the bar, not greyed";
    for (const char* id : {"selection.all", "selection.deselect", "selection.invert", "selection.dilate", "selection.show"})
        EXPECT_FALSE(command(id)->isEnabled()) << id;
    EXPECT_EQ(window->findChild<QLabel*>(QStringLiteral("frameStatus"))->text(), QStringLiteral("4 frames selected"));

    // One frame again: Layer and Selection as ever.
    select(2, 2);
    EXPECT_EQ(top("Layer")->text(), QStringLiteral("Layer"));
    EXPECT_TRUE(top("Selection")->isVisible());
    EXPECT_TRUE(command("selection.all")->isEnabled());
    EXPECT_TRUE(command("layer.newNormal")->isEnabled());
    EXPECT_EQ(shownAfterTab(command("layer.erase")), QStringLiteral("Delete"));
    select(1, 4);
    ASSERT_EQ(top("Layer")->text(), QStringLiteral("Frames"));

    // A press elsewhere, on the status bar as on the canvas: the frames are no longer what the keys act on.
    click(window->statusBar(), QPoint(10, 10));
    settle();
    EXPECT_FALSE(strip()->framesChosen());
    EXPECT_EQ(top("Layer")->text(), QStringLiteral("Layer"));
    EXPECT_TRUE(command("layer.newNormal")->isEnabled());
    EXPECT_EQ(shownAfterTab(command("layer.erase")), QStringLiteral("Delete"));
    EXPECT_EQ(shownAfterTab(command("effects.hueSaturation")), QStringLiteral("Ctrl+U"));
    EXPECT_TRUE(top("Selection")->isVisible());
    EXPECT_TRUE(command("selection.all")->isEnabled());
    EXPECT_FALSE(command("layer.bulkChange")->isVisible());
}

// Ctrl+A in the timeline still selects every frame while Selection is disabled.
TEST_F(FramesMenuTest, CtrlASelectsEveryFrame) {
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
TEST_F(FramesMenuTest, ClearLeavesOneEmptyLayer) {
    linesInFrames();
    select(1, 3);
    const int steps = doc->undoStack()->count();
    QString asked;
    answer(asked, false);
    clearFromTheMenu();
    EXPECT_TRUE(asked.startsWith(
        QStringLiteral("Clear 3 selected frames?\nEvery layer in frames 2 to 4 is deleted, leaving one empty layer in each. You can "
                       "undo it in one step.")))
        << asked.toStdString();
    EXPECT_EQ(doc->undoStack()->count(), steps);
    EXPECT_EQ(doc->frameCount(), 5);
    EXPECT_EQ(namesIn(2), (QStringList{QStringLiteral("Layer1"), kLines}));

    select(1, 3);
    bool red = false;
    answer(asked, true, QStringLiteral("frames_clear_confirm"), [&red](QMessageBox* box) {
        const auto* go = box->findChild<QPushButton*>(QStringLiteral("framesConfirmGo"));
        red = go->text() == QStringLiteral("Clear 3 Frames") && go->property("role").toString() == QStringLiteral("destructive") &&
              !go->isDefault() && !qobject_cast<QPushButton*>(box->button(QMessageBox::Cancel))->isDefault();
    });
    clearFromTheMenu();
    EXPECT_TRUE(red) << "a red Clear 3 Frames, and neither button the default";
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
TEST_F(FramesMenuTest, CommandsActOnSameName) {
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
    EXPECT_EQ(asked, QStringLiteral("Change 3 selected frames?\nFlip Horizontal will change frames 1 to 3 of the current track. Frame 1 "
                                    "has no layer named Lines, so it is left as it is. You can undo it in one step."));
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
TEST_F(FramesMenuTest, EffectsActOnSameName) {
    linesInFrames();
    select(2, 4);
    const QColor before3 = linesAt(3), before1 = linesAt(1);
    QString asked;
    answer(asked, true);
    command("effects.invert")->trigger();
    settle();
    EXPECT_EQ(asked, QStringLiteral("Change 3 selected frames?\nInvert will change frames 3 to 5 of the current track. You can undo it in "
                                    "one step."));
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

// The Layers panel greyed while several frames are selected, saying so in the middle of the list's place, where no layer is listed; as
// it was with one, or after a press elsewhere. Nothing in it moves.
TEST_F(FramesMenuTest, LayersPanelGreysOut) {
    linesInFrames();
    auto* layers = window->findChild<LayerPanel*>();
    ASSERT_TRUE(layers);
    auto* note = layers->findChild<QLabel*>(QStringLiteral("multipleFramesNote"));
    ASSERT_TRUE(note);
    EXPECT_EQ(note->text(), QStringLiteral("Multiple frames selected"));
    select(2, 2);
    EXPECT_FALSE(layers->framesSelected());
    EXPECT_TRUE(note->isHidden());
    auto* tree = layers->findChild<QTreeView*>(QStringLiteral("layerTree"));
    EXPECT_TRUE(tree->isEnabled());
    ASSERT_TRUE(tree->isVisible());
    const QRect list = tree->geometry();
    const auto* settings = layers->findChild<QWidget*>(QStringLiteral("opacityBar"));
    const QPoint settingsAt = settings->mapTo(layers, QPoint());
    select(1, 3);
    EXPECT_TRUE(layers->framesSelected());
    EXPECT_TRUE(note->isVisible());
    EXPECT_FALSE(tree->isVisible()) << "no layer is listed";
    EXPECT_EQ(note->geometry(), list);
    EXPECT_EQ(note->alignment() & Qt::AlignCenter, Qt::AlignCenter);
    EXPECT_EQ(settings->mapTo(layers, QPoint()), settingsAt);
    const QSize least = tree->minimumSizeHint().expandedTo(tree->minimumSize());
    const QSize text(note->minimumSizeHint().width(), note->heightForWidth(least.width()));
    EXPECT_EQ(text.expandedTo(least), least) << "the panel can be made as small as before";
    for (const char* name : {"layerTree", "opacityBar", "blendModeCombo", "newLayerButton", "deleteButton"})
        EXPECT_FALSE(layers->findChild<QWidget*>(QString::fromLatin1(name))->isEnabled()) << name;
    settle();
    EXPECT_TRUE(test::saveScreenshot(layers->grab(), QStringLiteral("frames_layers_panel")));
    EXPECT_TRUE(test::saveScreenshot(window->grab(), QStringLiteral("frames_window")));
    click(window->statusBar(), QPoint(10, 10));
    settle();
    EXPECT_FALSE(layers->framesSelected());
    EXPECT_TRUE(note->isHidden());
    EXPECT_TRUE(tree->isVisible());
    EXPECT_EQ(tree->geometry(), list);
    EXPECT_TRUE(layers->findChild<QWidget*>(QStringLiteral("opacityBar"))->isEnabled());
}

// Round 5, item 3: with several frames selected, clicks on the greyed Layers panel do nothing. The press first made the timeline
// not the last used, which ungreyed the panel, and then reached it: the Lock box turned and the layer's eye too.
TEST_F(FramesMenuTest, GreyedLayersIgnoreClicks) {
    linesInFrames();
    auto* layers = window->findChild<LayerPanel*>();
    ASSERT_TRUE(layers);
    select(1, 3);
    ASSERT_TRUE(layers->framesSelected());
    const LayerId current = doc->currentLayerId();
    const int steps = doc->undoStack()->count();
    click(layers->findChild<QCheckBox*>(QStringLiteral("lockCheck")), QPoint(4, 4));
    settle();
    auto* tree = layers->findChild<QTreeView*>(QStringLiteral("layerTree"));
    const QRect row = tree->visualRect(tree->currentIndex());
    click(tree->viewport(), QPoint(row.left() + test::px(4) + test::px(9), row.center().y() - test::px(9)));  // its visibility box
    settle();
    EXPECT_FALSE(doc->currentLayer()->props.locked);
    EXPECT_TRUE(doc->currentLayer()->props.visible);
    EXPECT_EQ(doc->currentLayerId(), current);
    EXPECT_EQ(doc->undoStack()->count(), steps);
    EXPECT_TRUE(layers->framesSelected()) << "still greyed";
    EXPECT_TRUE(strip()->framesChosen());
    EXPECT_EQ(strip()->selectedCells().size(), 3u);
    EXPECT_EQ(top("Layer")->text(), QStringLiteral("Frames"));
    // With one frame chosen the panel isn't greyed, and a press there hands the keys back to the layers, Delete included.
    select(2, 2);
    ASSERT_TRUE(strip()->framesChosen());
    click(tree->viewport(), tree->visualRect(tree->currentIndex()).center());
    settle();
    EXPECT_FALSE(strip()->framesChosen());
}

// Round 5, item 5: with several frames selected, a press on the tools panel, the color panel, a bar or the canvas ends the
// selection: the frame the canvas shows is left, drawn with the solid outline, and the window's menus are one frame's again. A
// press on the Navigator, the Layers panel, the menu bar or in the timeline keeps them.
TEST_F(FramesMenuTest, PressElsewhereEndsSelection) {
    showTimeline();
    frames(5);
    const auto ended = [&](QWidget* w, const char* where) {
        select(1, 3);
        ASSERT_EQ(strip()->selectedCells().size(), 3u) << where;
        const int shown = doc->currentFrame();
        click(w, QPoint(test::px(4), test::px(4)));
        settle();
        EXPECT_EQ(window->animation()->panel()->selectedFrames(), std::vector<int>{shown}) << where;
        EXPECT_EQ(strip()->selectedCells().size(), 1u) << where;
        EXPECT_FALSE(strip()->framesChosen()) << where;
        EXPECT_EQ(top("Layer")->text(), QStringLiteral("Layer")) << where;
        EXPECT_EQ(doc->currentFrame(), shown) << where;
    };
    const auto kept = [&](QWidget* w, QPoint at, const char* where) {
        select(1, 3);
        click(w, at);
        settle();
        EXPECT_EQ(strip()->selectedCells().size(), 3u) << where;
        EXPECT_TRUE(strip()->framesChosen()) << where;
        EXPECT_EQ(top("Layer")->text(), QStringLiteral("Frames")) << where;
    };
    ended(window->findChild<QWidget*>(QStringLiteral("toolsDock")), "the tools panel");
    ended(window->findChild<QWidget*>(QStringLiteral("colorDock")), "the color panel");
    ended(window->statusBar(), "the status bar");
    ended(window->findChild<QToolBar*>(), "the quick bar");
    ended(window->tabs()->currentCanvas(), "the canvas");
    QWidget* navigator = window->findChild<QWidget*>(QStringLiteral("navigatorDock"));
    kept(navigator, navigator->rect().center(), "the Navigator");
    QWidget* layers = window->findChild<QWidget*>(QStringLiteral("layersDock"));
    kept(layers, layers->rect().center(), "the Layers panel");
    auto* duration = window->animation()->panel()->findChild<QLabel*>(QStringLiteral("timelineDuration"));
    kept(duration, duration->rect().center(), "a label in the timeline");
    select(1, 3);
    settle();
    EXPECT_TRUE(test::saveScreenshot(window->animation()->panel()->grab(), QStringLiteral("round5_frames_chosen")));
    click(window->statusBar(), QPoint(test::px(4), test::px(4)));
    settle();
    EXPECT_TRUE(test::saveScreenshot(window->animation()->panel()->grab(), QStringLiteral("round5_frames_ended")));
}

// Frames › Bulk Change … opens the dialog on the selected frames' layers.
TEST_F(FramesMenuTest, BulkChangeOpensFromTheFramesMenu) {
    linesInFrames();
    select(1, 3);
    ASSERT_TRUE(command("layer.bulkChange")->isVisible());
    QString counted;
    QTimer::singleShot(0, [&counted] {
        auto* dialog = qobject_cast<BulkChangeDialog*>(QApplication::activeModalWidget());
        ASSERT_TRUE(dialog);
        counted = dialog->countText();
        dialog->reject();
    });
    command("layer.bulkChange")->trigger();
    EXPECT_EQ(counted, QStringLiteral("Changes 6 layers in 3 frames")) << "Layer1 and Lines in each";
}

namespace {

// Four frames' layers: a drawing's, and from frame 2 a video's picture in a folder "Video", and in frame 3 a sketch.
std::vector<BulkLayer> someLayers() {
    return {{0, QStringLiteral("Layer1"), {}},
            {0, QStringLiteral("Lines"), {}},
            {1, QStringLiteral("Lines"), {}},
            {2, QStringLiteral("Lines"), {}},
            {2, QStringLiteral("walk.mp4 · 3"), {QStringLiteral("Video")}},
            {3, QStringLiteral("Sketch"), {}},
            {3, QStringLiteral("walk.mp4 · 4"), {QStringLiteral("Reference"), QStringLiteral("Video 2")}}};
}

}

// The count follows the target as it is typed: every layer, layers by name, layers by a folder's name; any part of a name, and
// regular expressions; an invalid pattern says so.
TEST_F(FramesMenuTest, BulkChangeCountsWhatItWouldChange) {
    BulkChangeDialog dialog(someLayers(), Qt::red);
    EXPECT_EQ(dialog.change().kind, BulkChangeKind::LayerOpacity) << "it opens on Layer Opacity";
    EXPECT_EQ(dialog.change().opacity, 100);
    EXPECT_EQ(dialog.countText(), QStringLiteral("Changes 7 layers in 4 frames"));
    auto* pattern = dialog.findChild<QLineEdit*>(QStringLiteral("bulkPattern"));
    EXPECT_TRUE(pattern->isHidden());
    dialog.setTarget(BulkTarget::LayersNamed, QStringLiteral("Lines"));
    EXPECT_FALSE(pattern->isHidden());
    EXPECT_EQ(dialog.countText(), QStringLiteral("Changes 3 layers in 3 frames"));
    dialog.setTarget(BulkTarget::LayersNamed, QStringLiteral("Sketch|Lines"));
    EXPECT_EQ(dialog.countText(), QStringLiteral("Changes 4 layers in 4 frames"));
    dialog.setTarget(BulkTarget::LayersNamed, QStringLiteral("mp4"));  // any part of the name
    EXPECT_EQ(dialog.countText(), QStringLiteral("Changes 2 layers in 2 frames"));
    dialog.setTarget(BulkTarget::LayersNamed, QStringLiteral("^Sketch$"));
    EXPECT_EQ(dialog.countText(), QStringLiteral("Changes 1 layer in 1 frame"));
    dialog.setTarget(BulkTarget::LayersInFoldersNamed, QStringLiteral("^Video"));
    EXPECT_EQ(dialog.countText(), QStringLiteral("Changes 2 layers in 2 frames")) << "a folder inside another counts";
    dialog.setTarget(BulkTarget::LayersInFoldersNamed, QStringLiteral("Lines"));
    EXPECT_EQ(dialog.countText(), QStringLiteral("Changes 0 layers in 0 frames"));
    dialog.setTarget(BulkTarget::LayersNamed, QStringLiteral("(Lines"));
    EXPECT_FALSE(dialog.matches());
    EXPECT_TRUE(dialog.countText().startsWith(QStringLiteral("The pattern isn't a regular expression: ")))
        << dialog.countText().toStdString();
    EXPECT_TRUE(dialog.findChild<QLabel*>(QStringLiteral("bulkCount"))
                    ->text()
                    .endsWith(QStringLiteral("Undo takes it back in one step. On long animations, undoing can take a while.")));
    dialog.setTarget(BulkTarget::AllLayers, QStringLiteral("(Lines"));
    EXPECT_EQ(dialog.countText(), QStringLiteral("Changes 7 layers in 4 frames")) << "every layer needs no pattern";
}

// Each change shows its own fields, which all take values; the button says what it does, red for Delete, and is greyed until
// the changes are built.
TEST_F(FramesMenuTest, BulkChangeShowsFields) {
    BulkChangeDialog dialog(someLayers(), QColor(10, 20, 30));
    auto* apply = dialog.findChild<QPushButton*>(QStringLiteral("bulkApply"));
    ASSERT_TRUE(apply);
    EXPECT_FALSE(apply->isEnabled());
    EXPECT_TRUE(apply->toolTip().contains(QStringLiteral("Coming soon")));
    auto* kinds = dialog.findChild<QComboBox*>(QStringLiteral("bulkChangeKind"));
    QStringList listed;
    for (int i = 0; i < kinds->count(); ++i)
        listed << kinds->itemText(i);
    EXPECT_EQ(listed,
              (QStringList{"Delete Layers", "Duplicate Layers", "Fill Layers", "Layer Opacity", "Layer Visibility", "Transform Layers"}));
    auto* targets = dialog.findChild<QComboBox*>(QStringLiteral("bulkTarget"));
    EXPECT_EQ(targets->itemText(0), QStringLiteral("All layers in the selected frames"));
    EXPECT_EQ(targets->itemText(1), QStringLiteral("Layers named"));
    EXPECT_EQ(targets->itemText(2), QStringLiteral("Layers in folders named"));
    const auto shown = [&](const char* name) { return dialog.findChild<QWidget*>(QString::fromLatin1(name))->isVisibleTo(&dialog); };
    const auto shot = [&](const QString& name) {
        dialog.adjustSize();
        EXPECT_TRUE(test::saveScreenshot(dialog.grab(), name));
    };
    EXPECT_TRUE(shown("bulkOpacity"));
    EXPECT_FALSE(shown("bulkMoveX"));
    EXPECT_EQ(apply->text(), QStringLiteral("Apply"));
    shot(QStringLiteral("bulk_change_opacity"));

    dialog.setKind(BulkChangeKind::FillLayers);
    EXPECT_TRUE(shown("bulkFillColor"));
    EXPECT_FALSE(shown("bulkOpacity"));
    EXPECT_EQ(dialog.change().fill, QColor(10, 20, 30)) << "the main colour at first";
    EXPECT_EQ(dialog.countText(), QStringLiteral("Fills 7 layers in 4 frames"));
    shot(QStringLiteral("bulk_change_fill"));

    dialog.setKind(BulkChangeKind::LayerVisibility);
    EXPECT_TRUE(dialog.change().visible);
    dialog.findChild<QPushButton*>(QStringLiteral("bulkVisibility1"))->click();  // Hidden
    EXPECT_FALSE(dialog.change().visible);
    EXPECT_EQ(dialog.countText(), QStringLiteral("Changes 7 layers in 4 frames"));

    dialog.setKind(BulkChangeKind::TransformLayers);
    dialog.findChild<ValueBar*>(QStringLiteral("bulkMoveX"))->setValue(12);
    dialog.findChild<ValueBar*>(QStringLiteral("bulkMoveY"))->setValue(-5);
    dialog.findChild<ValueBar*>(QStringLiteral("bulkScale"))->setValue(50);
    dialog.findChild<ValueBar*>(QStringLiteral("bulkRotate"))->setValue(-90);
    dialog.findChild<QPushButton*>(QStringLiteral("bulkFlip2"))->click();  // Vertical
    EXPECT_EQ(dialog.countText(), QStringLiteral("Transforms 7 layers in 4 frames"));
    const BulkChange transform = dialog.change();
    EXPECT_EQ(transform.move, QPoint(12, -5));
    EXPECT_DOUBLE_EQ(transform.scale, 50);
    EXPECT_DOUBLE_EQ(transform.rotate, -90);
    EXPECT_EQ(transform.flip, BulkFlip::Vertical);
    dialog.setTarget(BulkTarget::LayersInFoldersNamed, QStringLiteral("^Video"));
    const auto labelled = [&](const QString& text) {
        const auto labels = dialog.findChildren<QLabel*>();
        return std::ranges::any_of(labels, [&](const QLabel* l) { return l->text() == text && l->isVisibleTo(&dialog); });
    };
    EXPECT_TRUE(labelled(QStringLiteral("Folder")));
    dialog.setTarget(BulkTarget::LayersNamed, QStringLiteral("^Video"));
    EXPECT_TRUE(labelled(QStringLiteral("Name")));
    shot(QStringLiteral("bulk_change_transform"));

    dialog.setKind(BulkChangeKind::DuplicateLayers);
    EXPECT_EQ(apply->text(), QStringLiteral("Duplicate"));
    EXPECT_FALSE(dialog.change().duplicateAtTop);
    dialog.findChild<QPushButton*>(QStringLiteral("bulkPlace1"))->click();  // At the top
    EXPECT_TRUE(dialog.change().duplicateAtTop);
    EXPECT_NE(apply->property("role").toString(), QStringLiteral("destructive"));

    dialog.setKind(BulkChangeKind::DeleteLayers);
    dialog.setTarget(BulkTarget::AllLayers);
    EXPECT_EQ(dialog.countText(), QStringLiteral("Deletes 3 layers in 3 frames, keeping each frame’s bottom layer"));
    dialog.setTarget(BulkTarget::LayersNamed, QStringLiteral("Lines"));
    EXPECT_EQ(dialog.countText(), QStringLiteral("Deletes 2 layers in 2 frames, keeping each frame’s bottom layer"))
        << "frame 2's only layer stays";
    dialog.setTarget(BulkTarget::LayersNamed, QStringLiteral("Sketch"));
    EXPECT_EQ(dialog.countText(), QStringLiteral("Deletes 1 layer in 1 frame"));
    EXPECT_EQ(apply->text(), QStringLiteral("Delete"));
    EXPECT_EQ(apply->property("role").toString(), QStringLiteral("destructive"));
    EXPECT_FALSE(apply->isEnabled());
    shot(QStringLiteral("bulk_change_delete"));
    dialog.setKind(BulkChangeKind::LayerOpacity);
    EXPECT_NE(apply->property("role").toString(), QStringLiteral("destructive"));
}

// A press on the menu bar opens a menu: the frames stay selected, so the menu it opens is Frames.
TEST_F(FramesMenuTest, MenuBarKeepsSelection) {
    showTimeline();
    frames(4);
    select(0, 2);
    ASSERT_EQ(top("Layer")->text(), QStringLiteral("Frames"));
    QMenuBar* bar = window->menuBar();
    const QPoint at = bar->actionGeometry(top("Layer")).center();
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(at), bar->mapToGlobal(QPointF(at)), Qt::LeftButton, Qt::LeftButton, {});
    QCoreApplication::sendEvent(bar, &press);
    settle();
    EXPECT_TRUE(strip()->framesChosen());
    EXPECT_EQ(top("Layer")->text(), QStringLiteral("Frames"));
    top("Layer")->menu()->hide();
    settle();
}

// Pictures of the menus as they show, for looking at (saved only with DOODLEBOLD_SCREENSHOT_DIR).
TEST_F(FramesMenuTest, ScreenshotsOfTheMenus) {
    showTimeline();
    frames(4);
    const auto shoot = [&](const char* menu, const QString& name) {
        QMenu* m = top(menu)->menu();
        m->popup(window->mapToGlobal(QPoint(0, 0)));
        settle();
        EXPECT_TRUE(test::saveScreenshot(m->grab(), name));
        m->hide();
        settle();
    };
    shoot("Canvas", QStringLiteral("menu_canvas_animation"));
    shoot("Animation", QStringLiteral("menu_animation"));
    select(0, 2);
    shoot("Layer", QStringLiteral("menu_frames"));
    shoot("Effects", QStringLiteral("menu_effects_frames"));
    shoot("Selection", QStringLiteral("menu_selection_frames"));
    shoot("Edit", QStringLiteral("menu_edit_frames"));
    EXPECT_TRUE(test::saveScreenshot(window->menuBar()->grab(), QStringLiteral("menu_bar_frames")));
}

// Frames not side by side are named in runs, as the timeline numbers them.
TEST_F(FramesMenuTest, TheQuestionNamesTheFramesInRuns) {
    linesInFrames();
    select(1, 1);
    strip()->selectFrames({1, 3, 4});
    settle();
    ASSERT_TRUE(window->findChild<QLabel*>(QStringLiteral("frameStatus"))->text() == QStringLiteral("3 frames selected"));
    QString asked;
    answer(asked, false);
    command("effects.invert")->trigger();
    settle();
    EXPECT_TRUE(asked.contains(QStringLiteral("Invert will change frames 2 and 4 to 5 of the current track."))) << asked.toStdString();
}

namespace {

// Every command off while several frames are selected (decided 2026-12-14 and 2026-12-15): the Frames menu's one-layer
// commands, Selection's, Edit's two drawn on one frame, and the layer commands that are only keys.
constexpr const char* kOffWithSeveralFrames[] = {
    "layer.newNormal",    "layer.newFolder",   "layer.copy",       "layer.delete",       "layer.fill",          "layer.rasterize",
    "layer.transferDown", "layer.transform",   "selection.all",    "selection.deselect", "selection.invert",    "selection.dilate",
    "selection.erode",    "selection.dilate1", "selection.erode1", "selection.show",     "edit.copyBounds",     "edit.pasteKeep",
    "layer.forward",      "layer.backward",    "layer.toFront",    "layer.toBack",       "layer.selectForward", "layer.selectBackward",
    "layer.selectMask",   "layer.styles",      "layer.copyStyles", "layer.pasteStyles",  "layer.clearStyles"};

// A key no command has by default, for the commands that have none, so each can be pressed.
constexpr QKeyCombination kSpareKey{Qt::ControlModifier | Qt::AltModifier | Qt::ShiftModifier, Qt::Key_F9};

// A key pressed as Qt delivers it: the window's shortcut first, to the command that has it while that command is on (Qt's
// shortcut map passes over a disabled one); otherwise the key goes to the widget with the keyboard, which may use it itself.
void pressKey(QAction* command, QWidget* focus, const QKeySequence& key) {
    if (command->isEnabled()) {
        QShortcutEvent shortcut(key, false);
        QCoreApplication::sendEvent(command, &shortcut);
        return;
    }
    const QKeyCombination combination = key[0];
    QKeyEvent override(QEvent::ShortcutOverride, combination.key(), combination.keyboardModifiers());
    QCoreApplication::sendEvent(focus, &override);
    QKeyEvent press(QEvent::KeyPress, combination.key(), combination.keyboardModifiers());
    QCoreApplication::sendEvent(focus, &press);
}

}

// With several frames selected, Edit's Copy Selection Rectangle and Paste and Keep Selection are greyed; back with one.
TEST_F(FramesMenuTest, SelectionRectCommandsOff) {
    showTimeline();
    frames(4);
    ASSERT_TRUE(doc->selectAll());
    settle();
    select(1, 1);
    EXPECT_TRUE(command("edit.copyBounds")->isEnabled());
    select(1, 3);
    EXPECT_FALSE(command("edit.copyBounds")->isEnabled());
    EXPECT_FALSE(command("edit.pasteKeep")->isEnabled());
    EXPECT_TRUE(command("edit.copy")->isEnabled()) << "Copy copies the frames";
    EXPECT_TRUE(test::saveScreenshot(window->menuBar()->grab(), QStringLiteral("frames_menu_bar")));
    select(1, 1);
    EXPECT_TRUE(command("edit.copyBounds")->isEnabled());
}

// While several frames are selected no key of a command that is off does anything, whether the keyboard is the timeline's or
// the canvas's: the document is as it was, no undo step. With one frame selected the same keys work again.
TEST_F(FramesMenuTest, DisabledKeysDoNothing) {
    linesInFrames();
    ASSERT_TRUE(doc->selectAll());
    settle();
    CanvasView* canvas = window->tabs()->currentCanvas();
    ASSERT_TRUE(canvas);
    for (const char* id : kOffWithSeveralFrames) {
        QAction* a = command(id);
        ASSERT_TRUE(a) << id;
        const QList<QKeySequence> keys = a->shortcuts();
        if (keys.isEmpty())
            a->setShortcut(QKeySequence(kSpareKey));
        // Duplicate Layer's key duplicates the frames while it is greyed (decided 2026-12-15; ShiftDDuplicates…): only greyed here.
        const bool keyDuplicatesFrames = id == QLatin1String("layer.copy");
        int triggered = 0;
        const QMetaObject::Connection counting = QObject::connect(a, &QAction::triggered, [&triggered] { ++triggered; });
        for (QWidget* focus : {static_cast<QWidget*>(strip()), static_cast<QWidget*>(canvas)}) {
            select(1, 3);
            ASSERT_GT(window->animation()->panel()->selectedFrames().size(), 1u);
            EXPECT_FALSE(a->isEnabled()) << id;
            if (keyDuplicatesFrames)
                continue;
            const int steps = doc->undoStack()->index();
            const bool selected = doc->selection().has_value();
            const LayerId layer = doc->currentLayerId();
            pressKey(a, focus, a->shortcut());
            settle();
            EXPECT_EQ(triggered, 0) << id;
            EXPECT_EQ(doc->undoStack()->index(), steps) << id;
            EXPECT_EQ(doc->selection().has_value(), selected) << id;
            EXPECT_EQ(doc->currentLayerId(), layer) << id;
            EXPECT_FALSE(doc->maskTarget()) << id;
        }
        // One frame: the command is as it is without frames, its key reaching it when it is on.
        select(2, 2);
        const bool asks = id == QLatin1String("selection.dilate") || id == QLatin1String("selection.erode");  // a dialog
        if (a->isEnabled() && !asks) {
            pressKey(a, strip(), a->shortcut());
            settle();
            EXPECT_EQ(triggered, 1) << id << " works again with one frame";
        }
        QObject::disconnect(counting);
        a->setShortcuts(keys);
        canvas->commitTransform();  // Transform's, so the next command can edit
        (void)doc->goToFrame(2);
        if (!doc->selection()) {
            ASSERT_TRUE(doc->selectAll());
        }
        if (doc->maskTarget())
            doc->setMaskTarget(false);
        settle();
    }
}

// The canvas's own keys that move the current layer or the selection (Ctrl or Alt with an arrow) do nothing while several
// frames are selected, though the canvas has the keyboard; with one frame they move it again.
TEST_F(FramesMenuTest, LayerMoveKeysDoNothing) {
    linesInFrames();
    CanvasView* canvas = window->tabs()->currentCanvas();
    ASSERT_TRUE(canvas);
    const auto press = [&](Qt::KeyboardModifiers mods) {
        QKeyEvent key(QEvent::KeyPress, Qt::Key_Right, mods);
        QCoreApplication::sendEvent(canvas, &key);
        settle();
    };
    select(1, 3);
    const int steps = doc->undoStack()->index();
    press(Qt::ControlModifier);
    EXPECT_EQ(doc->undoStack()->index(), steps) << "the layer stays";
    select(2, 2);
    press(Qt::ControlModifier);
    EXPECT_EQ(doc->undoStack()->index(), steps + 1) << "one frame: Ctrl+Right moves the layer";
}

// A tool used on the canvas while several frames are selected leaves its frame, the one the canvas shows, selected alone.
TEST_F(FramesMenuTest, ToolKeepsItsFrame) {
    showTimeline();
    frames(5);
    select(1, 3);
    ASSERT_EQ(top("Layer")->text(), QStringLiteral("Frames"));
    const int shown = doc->currentFrame();
    CanvasView* canvas = window->tabs()->currentCanvas();
    ASSERT_TRUE(canvas);
    click(canvas, canvas->rect().center());
    settle();
    EXPECT_EQ(window->animation()->panel()->selectedFrames(), std::vector<int>{shown});
    EXPECT_EQ(strip()->selectedCells().size(), 1u);
    EXPECT_EQ(doc->currentFrame(), shown);
    EXPECT_EQ(top("Layer")->text(), QStringLiteral("Layer"));
    EXPECT_TRUE(top("Selection")->isVisible());
}

namespace {

// A press, a drag in steps and a release, as the mouse makes them.
void drag(QWidget* w, QPoint from, QPoint to, Qt::KeyboardModifiers mods = {}) {
    constexpr int kSteps = 10;
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(from), w->mapToGlobal(QPointF(from)), Qt::LeftButton, Qt::LeftButton, mods);
    QCoreApplication::sendEvent(w, &press);
    for (int i = 1; i <= kSteps; ++i) {
        const QPoint at = from + (to - from) * i / kSteps;
        QMouseEvent move(QEvent::MouseMove, QPointF(at), w->mapToGlobal(QPointF(at)), Qt::NoButton, Qt::LeftButton, mods);
        QCoreApplication::sendEvent(w, &move);
    }
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(to), w->mapToGlobal(QPointF(to)), Qt::LeftButton, Qt::NoButton, mods);
    QCoreApplication::sendEvent(w, &release);
    settle();
}

}

// Item 9: a frame of one track selected, then a box drawn over three frames of another track: the window acted on the first
// frame alone, the current track's. Every selected frame of every track counts now (decided 2026-12-15): the status, the
// menus' notes and the question; a selection over two tracks names each track's frames, and changes them in one undo step.
TEST_F(FramesMenuTest, EveryTrackCounts) {
    showTimeline();
    frames(5);
    const EditResult<int> added = doc->addTrack();
    ASSERT_TRUE(added);
    const int upper = added.value();
    while (doc->animation().tracks[static_cast<std::size_t>(upper)].frameCount() < 5)
        command("canvas.newFrame")->trigger();
    // Two layers in the frames to change, so Flatten Image has something to flatten.
    for (const auto& [track, frame] : {std::pair{upper, 1}, {upper, 2}, {upper, 3}, {0, 1}}) {
        (void)doc->goToCell(track, frame);
        ASSERT_TRUE(doc->addLayer());
    }
    settle();
    const Animation& a = doc->animation();
    click(strip(), strip()->cellRect(0, 1).center());
    settle();
    ASSERT_EQ(a.currentTrack, 0);
    // From the margin over the lanes, which is no track's, across frames 2 to 4 of the upper track.
    const QRect first = strip()->cellRect(upper, 1), last = strip()->cellRect(upper, 3);
    ASSERT_EQ(strip()->trackAtY(1), -1);
    drag(strip(), QPoint(first.left() - 2, 1), last.center());
    EXPECT_EQ(a.currentTrack, 0) << "the current track stays";
    EXPECT_EQ(strip()->selectedCells().size(), 3u);
    EXPECT_EQ(window->findChild<QLabel*>(QStringLiteral("frameStatus"))->text(), QStringLiteral("3 frames selected"));
    EXPECT_EQ(top("Layer")->text(), QStringLiteral("Frames"));
    EXPECT_EQ(shownAfterTab(command("layer.flatten")), QStringLiteral("Changes 3 selected frames"));
    const QString upperName = a.tracks[static_cast<std::size_t>(upper)].name;
    QString asked;
    answer(asked, false);
    command("layer.flatten")->trigger();
    settle();
    EXPECT_EQ(asked,
              QStringLiteral("Change 3 selected frames?\nFlatten Image will change frames 2 to 4 of %1. You can undo it in one step.")
                  .arg(upperName));

    // Frame 2 of the lower track added: both tracks' frames named, the top track's first, and changed in one step.
    click(strip(), strip()->cellRect(0, 1).center(), Qt::ControlModifier);
    settle();
    EXPECT_EQ(window->findChild<QLabel*>(QStringLiteral("frameStatus"))->text(), QStringLiteral("4 frames selected"));
    const int steps = doc->undoStack()->count();
    answer(asked, true);
    command("layer.flatten")->trigger();
    settle();
    EXPECT_EQ(asked, QStringLiteral("Change 4 selected frames?\nFlatten Image will change frames 2 to 4 of %1 and frame 2 of %2. You "
                                    "can undo it in one step.")
                         .arg(upperName, a.tracks[0].name));
    EXPECT_EQ(doc->undoStack()->count(), steps + 1);
}

namespace {

// A key pressed as Qt delivers one whose command is greyed or none has: to the widget with the keyboard.
void pressUnbound(const QKeySequence& key) {
    QWidget* focus = QApplication::focusWidget();
    ASSERT_TRUE(focus);
    const QKeyCombination combination = key[0];
    QKeyEvent override(QEvent::ShortcutOverride, combination.key(), combination.keyboardModifiers());
    QCoreApplication::sendEvent(focus, &override);
    QKeyEvent press(QEvent::KeyPress, combination.key(), combination.keyboardModifiers());
    QCoreApplication::sendEvent(focus, &press);
    settle();
}

}

// Item 7: Shift+D is Layer › Duplicate Layer's key. It duplicates the selected frames while the timeline was used last, one
// frame or several, the keyboard on the timeline or on the canvas; after a press elsewhere, or from the Layer menu, the current
// layer (decided 2026-12-15).
TEST_F(FramesMenuTest, ShiftDDuplicates) {
    showTimeline();
    frames(4);
    QAction* duplicate = command("layer.copy");
    const QKeySequence shiftD(QStringLiteral("Shift+D"));
    EXPECT_EQ(duplicate->shortcut(), shiftD);
    EXPECT_EQ(shownAfterTab(duplicate), QStringLiteral("Shift+D"));
    EXPECT_EQ(window->animation()->panel()->action(QStringLiteral("timelineDuplicate"))->text(), QStringLiteral("Duplicate\tShift+D"));
    const auto layers = [&] { return animation_ops::ownLayers(doc->state(), doc->currentFrame()).nodes.size(); };

    // One frame chosen: the key, as Qt's shortcut sends it, duplicates the frame.
    select(1, 1);
    QShortcutEvent shortcut(shiftD, false);
    QCoreApplication::sendEvent(duplicate, &shortcut);
    settle();
    EXPECT_EQ(doc->frameCount(), 5);
    EXPECT_EQ(layers(), 1u);

    // Several frames: the command is greyed, and its key duplicates them, with the keyboard on the timeline and on the canvas.
    select(1, 2);
    ASSERT_FALSE(duplicate->isEnabled());
    strip()->setFocus();
    settle();
    pressUnbound(shiftD);
    EXPECT_EQ(doc->frameCount(), 7);
    select(1, 2);
    window->tabs()->currentCanvas()->setFocus(Qt::MouseFocusReason);
    settle();
    pressUnbound(shiftD);
    EXPECT_EQ(doc->frameCount(), 9);

    // From the Layer menu, the layer, the frame chosen or not.
    select(1, 1);
    QMenu* layer = top("Layer")->menu();
    layer->popup(window->mapToGlobal(QPoint(0, 0)));
    settle();
    layer->setActiveAction(duplicate);
    QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QCoreApplication::sendEvent(layer, &enter);
    settle();
    EXPECT_EQ(doc->frameCount(), 9);
    EXPECT_EQ(layers(), 2u);

    // After a press elsewhere the key is the layer's.
    click(window->statusBar(), QPoint(10, 10));
    settle();
    ASSERT_FALSE(strip()->framesChosen());
    QShortcutEvent again(shiftD, false);
    QCoreApplication::sendEvent(duplicate, &again);
    settle();
    EXPECT_EQ(doc->frameCount(), 9);
    EXPECT_EQ(layers(), 3u);
}

// Round 5, item 7 (option B, replacing round 2's item 14): the frame commands are in an Animation menu of their own, beside
// Canvas and always in the bar, a picture's too: Show Timeline, New Frame, Duplicate Frame, Delete Frame, Add Video …, Keep Only
// This Frame …. They stay there with several frames selected, showing their keys, and the Frames menu doesn't take them.
TEST_F(FramesMenuTest, FrameCommandsInAnimation) {
    const std::vector<const char*> ids = {"canvas.showTimeline", "canvas.newFrame", "canvas.duplicateFrame",
                                          "canvas.deleteFrame",  "canvas.addVideo", "canvas.keepOnlyFrame"};
    QMenu* animation = top("Animation")->menu();
    QMenu* canvas = top("Canvas")->menu();
    QMenu* layer = top("Layer")->menu();
    const QList<QAction*> built = animation->actions();
    const auto holdsThem = [&](const char* when) {
        EXPECT_EQ(animation->actions(), built) << when;
        for (const char* id : ids) {
            EXPECT_TRUE(animation->actions().contains(command(id))) << id << ' ' << when;
            EXPECT_FALSE(canvas->actions().contains(command(id))) << id << ' ' << when;
            EXPECT_FALSE(layer->actions().contains(command(id))) << id << ' ' << when;
        }
    };
    ASSERT_FALSE(doc->animation().isAnimation());
    EXPECT_TRUE(top("Animation")->isVisible());
    holdsThem("a picture");
    showTimeline();
    frames(4);
    select(1, 2);
    ASSERT_EQ(top("Layer")->text(), QStringLiteral("Frames"));
    holdsThem("several frames");
    EXPECT_FALSE(layer->actions().front()->isSeparator());
    EXPECT_EQ(shownAfterTab(command("canvas.newFrame")), QStringLiteral("Shift+N")) << "keys, not the frames' note";
    animation->popup(window->mapToGlobal(QPoint(0, 0)));
    settle();
    EXPECT_TRUE(test::saveScreenshot(animation->grab(), QStringLiteral("menu_animation_several_frames")));
    animation->hide();
    settle();
    QShortcutEvent newFrame(QKeySequence(QStringLiteral("Shift+N")), false);
    QCoreApplication::sendEvent(command("canvas.newFrame"), &newFrame);
    settle();
    EXPECT_EQ(doc->frameCount(), 5);
}

// While several frames are selected, Duplicate Frame and Delete Frame, in the Animation menu, act on the selected frames
// of every track in one undo step, as the timeline's Duplicate and Delete do; otherwise on the frame at the playhead alone, as
// before (decided 2026-12-15).
TEST_F(FramesMenuTest, DuplicateDeleteActOnSelection) {
    showTimeline();
    frames(4);
    const EditResult<int> added = doc->addTrack();
    ASSERT_TRUE(added);
    const int upper = added.value();
    while (doc->animation().tracks[static_cast<std::size_t>(upper)].frameCount() < 3)
        command("canvas.newFrame")->trigger();
    settle();
    const Animation& a = doc->animation();
    const auto count = [&](int track) { return a.tracks[static_cast<std::size_t>(track)].frameCount(); };
    const auto pick = [&] {
        click(strip(), strip()->cellRect(0, 1).center());
        click(strip(), strip()->cellRect(0, 2).center(), Qt::ControlModifier);
        click(strip(), strip()->cellRect(upper, 0).center(), Qt::ControlModifier);
        settle();
        ASSERT_EQ(top("Layer")->text(), QStringLiteral("Frames"));
        ASSERT_TRUE(top("Animation")->menu()->actions().contains(command("canvas.duplicateFrame")));
    };
    pick();
    const int steps = doc->undoStack()->count();
    command("canvas.duplicateFrame")->trigger();
    settle();
    EXPECT_EQ(count(0), 6);
    EXPECT_EQ(count(upper), 4);
    EXPECT_EQ(doc->undoStack()->count(), steps + 1);
    ASSERT_TRUE(doc->undo());
    pick();
    command("canvas.deleteFrame")->trigger();
    settle();
    EXPECT_EQ(count(0), 2);
    EXPECT_EQ(count(upper), 2);
    EXPECT_EQ(doc->undoStack()->count(), steps + 1);
    ASSERT_TRUE(doc->undo());
    ASSERT_TRUE(doc->undo());
    ASSERT_EQ(count(0), 4);

    // After a press elsewhere, which ends the several frames (round 5): the frame at the playhead alone, as before.
    pick();
    click(window->statusBar(), QPoint(10, 10));
    settle();
    ASSERT_FALSE(strip()->framesChosen());
    const int track = a.currentTrack, before = count(track);
    command("canvas.duplicateFrame")->trigger();
    settle();
    EXPECT_EQ(count(track), before + 1);
    EXPECT_EQ(count(track == 0 ? upper : 0), track == 0 ? 3 : 4) << "the other track as it was";
    command("canvas.deleteFrame")->trigger();
    settle();
    EXPECT_EQ(count(track), before);
}
