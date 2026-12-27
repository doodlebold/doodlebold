#include "core/document/Document.h"
#include "core/document/TransformSession.h"
#include "core/tools/ToolBox.h"
#include "core/tools/ToolBoxStore.h"
#include "ui/CanvasView.h"
#include "ui/DocumentTabs.h"
#include "ui/MainWindow.h"
#include "ui/SelectionGrowDialog.h"
#include "ui/ValueBar.h"
#include "ui/panels/FixedToolPanels.h"
#include "ui/panels/LayerPanel.h"
#include "ui/panels/LayerTreeModel.h"
#include "ui/panels/ToolPanel.h"
#include "ScreenshotSupport.h"

#include <QAction>
#include <QApplication>
#include <QBuffer>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QFile>
#include <QGuiApplication>
#include <QMenu>
#include <QMenuBar>
#include <QMimeData>
#include <QMouseEvent>
#include <QPushButton>
#include <QStandardPaths>
#include <QStatusBar>
#include <QKeyEvent>
#include <QThread>
#include <QToolButton>
#include <QTreeView>

#include <gtest/gtest.h>

#include <functional>
#include <memory>
#include <vector>

using namespace doodlebold;
using H = TransformSession::Handle;

namespace {

constexpr int kOne = kChannelOne;

class SelectionMenuTest : public testing::Test {
protected:
    void SetUp() override {
        QStandardPaths::setTestModeEnabled(true);  // never touch the real tools.json
        test::applyTheme();
        QFile::remove(ToolBoxStore::defaultPath());
        window = std::make_unique<MainWindow>();
        window->newDocument();  // before show(): the offscreen platform cannot paint a canvas added to a visible window
        window->show();
        QCoreApplication::processEvents();
    }
    void TearDown() override { QFile::remove(ToolBoxStore::defaultPath()); }

    QAction* action(const char* id) const {
        QAction* a = window->command(QString::fromLatin1(id));
        EXPECT_NE(a, nullptr) << id;
        return a;
    }
    void trigger(const char* id) const {
        if (QAction* a = action(id))
            a->trigger();
    }

    Document* doc() const { return window->tabs()->currentDocument(); }
    CanvasView* canvas() const { return window->tabs()->currentCanvas(); }
    int steps() const { return doc()->undoStack()->count(); }
    QRect content() const { return doc()->currentLayer()->pixels.contentBounds(true); }
    void paint(const QRect& r, const QColor& c) {
        doc()->paintTarget(doc()->currentLayerId()).value()->fill(r, c);
        doc()->notifyPixelsChanged(doc()->currentLayerId(), r);
    }
    void select(const QRect& r) { ASSERT_TRUE(doc()->setSelection(selection::marquee(doc()->size(), r.topLeft(), r.bottomRight()))); }
    template <typename T> T* find(const char* name) const {
        T* w = window->findChild<T*>(QString::fromLatin1(name));
        EXPECT_NE(w, nullptr) << name;
        return w;
    }

    // A menu's commands by id, "---" for a separator.
    static QStringList listed(const QMenu& menu) {
        QStringList ids;
        for (const QAction* a : menu.actions())
            ids << (a->isSeparator() ? QStringLiteral("---") : a->objectName());
        return ids;
    }
    static constexpr int kCommonRows = 7;  // what every layer's right-click menu lists: four for its styles, a separator, two for its mask

    std::unique_ptr<MainWindow> window;
};

}

TEST_F(SelectionMenuTest, ToolKeysSwitchTools) {
    ToolBox* tools = window->tools();
    trigger("tool.marquee");
    EXPECT_EQ(tools->fixedTool(), FixedTool::Marquee);
    trigger("tool.lasso");
    EXPECT_EQ(tools->fixedTool(), FixedTool::Lasso);
    trigger("tool.wand");
    EXPECT_EQ(tools->fixedTool(), FixedTool::MagicWand);
    tools->setFixedTool(FixedTool::Hand);
    trigger("tool.pencil");
    EXPECT_FALSE(tools->fixedTool());
    EXPECT_EQ(tools->settings().tool, ToolType::Pencil);

    for (const ToolType pen : {ToolType::SelectionPen, ToolType::SelectionEraser}) {  // default tools: taken out, to be made again
        ASSERT_TRUE(tools->selectToolOfType(pen));
        ASSERT_TRUE(tools->deleteSlot(tools->currentSlot()).ok());
    }
    const int count = tools->toolCount();
    trigger("tool.selectionPen");
    EXPECT_EQ(tools->settings().tool, ToolType::SelectionPen);
    EXPECT_EQ(tools->toolCount(), count + 1);
    trigger("tool.selectionEraser");
    EXPECT_EQ(tools->settings().tool, ToolType::SelectionEraser);
    trigger("tool.marquee");
    trigger("tool.selectionPen");
    EXPECT_EQ(tools->toolCount(), count + 2);
    EXPECT_FALSE(tools->fixedTool());
}

TEST_F(SelectionMenuTest, SelectAllDeselectAndInvert) {
    ASSERT_NE(doc(), nullptr);
    const int base = steps();
    trigger("selection.all");
    ASSERT_TRUE(doc()->selection());
    EXPECT_EQ(doc()->selection()->at(5, 5), kOne);
    EXPECT_EQ(steps(), base + 1);
    trigger("selection.invert");
    EXPECT_FALSE(doc()->selection());
    EXPECT_FALSE(action("selection.invert")->isEnabled());
    EXPECT_FALSE(action("selection.deselect")->isEnabled());

    select(QRect(100, 100, 50, 50));
    trigger("selection.invert");
    EXPECT_EQ(doc()->selection()->at(120, 120), 0);
    EXPECT_EQ(doc()->selection()->at(10, 10), kOne);
    trigger("selection.deselect");
    EXPECT_FALSE(doc()->selection());
    const int after = steps();
    action("selection.deselect")->trigger();
    EXPECT_EQ(steps(), after);
}

TEST_F(SelectionMenuTest, DilateAndErodeByOnePixelAndByWidth) {
    select(QRect(100, 100, 50, 50));
    trigger("selection.dilate1");
    EXPECT_EQ(doc()->selection()->bounds(true), QRect(99, 99, 52, 52));
    trigger("selection.erode1");
    EXPECT_EQ(doc()->selection()->bounds(true), QRect(100, 100, 50, 50));

    trigger("selection.dilate");
    auto* dlg = window->findChild<SelectionGrowDialog*>();
    ASSERT_NE(dlg, nullptr);
    EXPECT_TRUE(dlg->isDilate());
    EXPECT_EQ(dlg->windowTitle(), QStringLiteral("Grow Selection"));
    dlg->setGrowWidth(5);
    dlg->accept();
    QCoreApplication::processEvents();
    EXPECT_EQ(doc()->selection()->bounds(true), QRect(95, 95, 60, 60));

    trigger("selection.erode");
    dlg = window->findChild<SelectionGrowDialog*>();
    ASSERT_NE(dlg, nullptr);
    EXPECT_FALSE(dlg->isDilate());
    dlg->setGrowWidth(10);
    dlg->reject();
    QCoreApplication::processEvents();
    EXPECT_EQ(doc()->selection()->bounds(true), QRect(95, 95, 60, 60));
    EXPECT_EQ(SelectionGrowDialog::kMaxWidth, 500);
}

TEST_F(SelectionMenuTest, GrowDialogsNeedASelection) {
    EXPECT_FALSE(action("selection.dilate")->isEnabled());
    EXPECT_FALSE(action("selection.erode")->isEnabled());
    trigger("selection.dilate");
    EXPECT_EQ(window->findChild<SelectionGrowDialog*>(), nullptr);
}

TEST_F(SelectionMenuTest, ShowSelectionIsGlobal) {
    QAction* show = action("selection.show");
    ASSERT_TRUE(show->isCheckable());
    EXPECT_TRUE(show->isChecked());
    EXPECT_TRUE(canvas()->selectionVisible());
    show->trigger();
    EXPECT_FALSE(canvas()->selectionVisible());
    window->newDocument();
    EXPECT_FALSE(canvas()->selectionVisible());
    show->trigger();
    EXPECT_TRUE(canvas()->selectionVisible());
    window->tabs()->setCurrentIndex(0);
    EXPECT_TRUE(canvas()->selectionVisible());
}

TEST_F(SelectionMenuTest, PasteMakesLayerInPlace) {
    paint(QRect(100, 60, 40, 40), Qt::red);
    select(QRect(100, 60, 20, 20));
    trigger("edit.copy");
    const QImage clip = QGuiApplication::clipboard()->image();
    EXPECT_EQ(clip.size(), QSize(20, 20));
    EXPECT_EQ(content(), QRect(100, 60, 40, 40));

    const int layers = doc()->layers().layerCount();
    const int base = steps();
    trigger("edit.paste");
    EXPECT_EQ(doc()->layers().layerCount(), layers + 1);
    EXPECT_EQ(steps(), base + 1);
    EXPECT_EQ(content(), QRect(100, 60, 20, 20));
    EXPECT_FALSE(doc()->selection());
    ASSERT_TRUE(doc()->undo());
    EXPECT_EQ(doc()->layers().layerCount(), layers);
}

TEST_F(SelectionMenuTest, CopyIsOverWhiteOutside) {
    paint(QRect(100, 60, 10, 10), Qt::red);
    paint(QRect(130, 60, 10, 10), Qt::red);
    select(QRect(100, 60, 40, 10));
    trigger("edit.copy");
    const QImage clip = QGuiApplication::clipboard()->image();
    ASSERT_EQ(clip.size(), QSize(40, 10));
    EXPECT_FALSE(clip.hasAlphaChannel());
    EXPECT_EQ(clip.pixelColor(5, 5), QColor(Qt::red));
    EXPECT_EQ(clip.pixelColor(20, 5), QColor(Qt::white));

    trigger("edit.paste");
    EXPECT_EQ(content(), QRect(100, 60, 40, 10));
    EXPECT_EQ(doc()->currentLayer()->pixels.pixel(120, 65)[3], 0);
    EXPECT_EQ(doc()->currentLayer()->pixels.pixel(105, 65)[3], kChannelOne);
}

TEST_F(SelectionMenuTest, CutRemovesTheSelectedPart) {
    paint(QRect(100, 60, 40, 40), Qt::red);
    select(QRect(100, 60, 20, 40));
    const int base = steps();
    trigger("edit.cut");
    EXPECT_EQ(steps(), base + 1);
    EXPECT_EQ(content(), QRect(120, 60, 20, 40));
    EXPECT_EQ(QGuiApplication::clipboard()->image().size(), QSize(20, 40));
    trigger("edit.paste");
    EXPECT_EQ(content(), QRect(100, 60, 20, 40));
}

TEST_F(SelectionMenuTest, ClipboardCommandsWait) {
    QGuiApplication::clipboard()->clear();
    EXPECT_FALSE(action("edit.cut")->isEnabled());
    EXPECT_TRUE(action("edit.copy")->isEnabled()) << "with nothing selected, the whole layer";
    EXPECT_FALSE(action("edit.paste")->isEnabled());
    EXPECT_FALSE(action("edit.pasteKeep")->isEnabled());
    paint(QRect(100, 60, 40, 40), Qt::red);
    select(QRect(100, 60, 20, 20));
    EXPECT_TRUE(action("edit.cut")->isEnabled());
    EXPECT_TRUE(action("edit.copy")->isEnabled());
    trigger("edit.copy");
    EXPECT_TRUE(action("edit.paste")->isEnabled());
    EXPECT_TRUE(action("edit.pasteKeep")->isEnabled());
    ASSERT_TRUE(doc()->deselect());
    EXPECT_FALSE(action("edit.cut")->isEnabled());
    EXPECT_TRUE(action("edit.copy")->isEnabled());
}

TEST_F(SelectionMenuTest, PasteKeepKeepsSelection) {
    paint(QRect(100, 60, 40, 40), Qt::red);
    select(QRect(100, 60, 20, 20));
    trigger("edit.copy");
    trigger("edit.pasteKeep");
    EXPECT_TRUE(doc()->selection());
    EXPECT_EQ(content(), QRect(100, 60, 20, 20));
    trigger("edit.paste");
    EXPECT_FALSE(doc()->selection());
}

TEST_F(SelectionMenuTest, ForeignPasteIsCentred) {
    QImage picture(30, 20, QImage::Format_RGBA8888);
    picture.fill(QColor(0, 0, 255));
    QGuiApplication::clipboard()->setImage(picture);
    EXPECT_TRUE(action("edit.paste")->isEnabled());
    const int layers = doc()->layers().layerCount();
    trigger("edit.paste");
    EXPECT_EQ(doc()->layers().layerCount(), layers + 1);
    EXPECT_EQ(content(), QRect((2000 - 30) / 2, (1500 - 20) / 2, 30, 20));
}

// Another program's picture as bytes (as X11 and Wayland give it) pastes when they are an allowed format, whatever type names them,
// and doesn't when they are another format under an allowed type.
TEST_F(SelectionMenuTest, ForeignBytesPasteIfAllowed) {
    QImage picture(30, 20, QImage::Format_RGB32);
    picture.fill(QColor(0, 0, 255));
    QByteArray jpeg;
    QBuffer buffer(&jpeg);
    buffer.open(QIODevice::WriteOnly);
    ASSERT_TRUE(picture.save(&buffer, "jpeg"));
    auto* allowed = new QMimeData;
    allowed->setData(QStringLiteral("image/png"), jpeg);
    QGuiApplication::clipboard()->setMimeData(allowed);
    EXPECT_TRUE(action("edit.paste")->isEnabled());
    const int layers = doc()->layers().layerCount();
    trigger("edit.paste");
    EXPECT_EQ(doc()->layers().layerCount(), layers + 1);
    EXPECT_EQ(content(), QRect((2000 - 30) / 2, (1500 - 20) / 2, 30, 20));

    // A 2 × 2 grey PPM, which Qt reads with no plugin, under image/png: offered, but refused once read.
    constexpr int kPpmPixelBytes = 2 * 2 * 3;
    auto* other = new QMimeData;
    other->setData(QStringLiteral("image/png"), QByteArray("P6\n2 2\n255\n") + QByteArray(kPpmPixelBytes, '\x40'));
    QGuiApplication::clipboard()->setMimeData(other);
    trigger("edit.paste");
    EXPECT_EQ(doc()->layers().layerCount(), layers + 1);
}

TEST_F(SelectionMenuTest, TransformStartsInMarquee) {
    paint(QRect(100, 60, 40, 40), Qt::red);
    auto* ok = find<QPushButton>("transformOk");
    auto* cancel = find<QPushButton>("transformCancel");
    EXPECT_FALSE(ok->isEnabled());
    trigger("layer.transform");
    EXPECT_EQ(window->tools()->fixedTool(), FixedTool::Marquee);
    ASSERT_TRUE(canvas()->hasTransform());
    EXPECT_TRUE(ok->isEnabled());
    EXPECT_TRUE(cancel->isEnabled());

    TransformSession* s = canvas()->transformSession();
    s->beginDrag(H::Corner2, {140, 100});
    s->dragTo({180, 140}, {});
    s->endDrag();
    const int base = steps();
    ok->click();
    EXPECT_FALSE(canvas()->hasTransform());
    EXPECT_FALSE(ok->isEnabled());
    EXPECT_EQ(steps(), base + 1);
    EXPECT_EQ(doc()->undoStack()->undoText(), QStringLiteral("Transform Layer"));
    EXPECT_EQ(content(), QRect(100, 60, 80, 80).adjusted(-3, -3, 3, 3)) << "with the default Final quality's soft edge (Bicubic)";
}

TEST_F(SelectionMenuTest, CancelAndModeButtons) {
    paint(QRect(100, 60, 40, 40), Qt::red);
    find<QAbstractButton>("mode_rotate")->click();
    ASSERT_TRUE(canvas()->hasTransform());
    EXPECT_EQ(canvas()->transformSession()->mode(), TransformMode::Rotate);
    find<QAbstractButton>("mode_freeform")->click();
    EXPECT_EQ(canvas()->transformSession()->mode(), TransformMode::Freeform);
    EXPECT_EQ(window->tools()->fixedOptions().marquee.transformMode, TransformMode::Freeform);

    canvas()->transformSession()->beginDrag(H::Corner1, {140, 60});
    canvas()->transformSession()->dragTo({170, 50}, {});
    canvas()->transformSession()->endDrag();
    const int base = steps();
    find<QPushButton>("transformCancel")->click();
    EXPECT_FALSE(canvas()->hasTransform());
    EXPECT_EQ(steps(), base);
    EXPECT_EQ(content(), QRect(100, 60, 40, 40));
}

// "The freeform, resize, deform and rotate options should be deselected by default ... If the user cancels or stops the
// selection, deselect whatever option was selected." A mode button is checked while its transform is open, and only then.
TEST_F(SelectionMenuTest, ModesCheckedOnlyWhileOpen) {
    const auto key = [this](int k) {
        QKeyEvent e(QEvent::KeyPress, k, Qt::NoModifier);
        QCoreApplication::sendEvent(canvas(), &e);
    };
    const auto checked = [this]() -> QString {
        for (const char* name : {"mode_freeform", "mode_resize", "mode_deform", "mode_rotate", "mode_warp"})
            if (find<QAbstractButton>(name)->isChecked())
                return QString::fromLatin1(name);
        return {};
    };
    window->tools()->setFixedTool(FixedTool::Marquee);
    EXPECT_EQ(checked(), QString()) << "none at the start";
    find<QAbstractButton>("mode_deform")->click();
    EXPECT_EQ(checked(), QString()) << "nothing to transform: the click is refused and unchecks again";
    EXPECT_FALSE(canvas()->hasTransform());

    paint(QRect(100, 60, 40, 40), Qt::red);
    const struct {
        const char* mode;
        std::function<void()> stop;
        const char* how;
    } ends[] = {{"mode_deform", [this] { find<QPushButton>("transformOk")->click(); }, "OK"},
                {"mode_rotate", [this] { find<QPushButton>("transformCancel")->click(); }, "Cancel"},
                {"mode_freeform", [&key] { key(Qt::Key_Escape); }, "Escape"},
                {"mode_resize", [&key] { key(Qt::Key_Return); }, "Enter"},
                {"mode_warp", [this] { find<QPushButton>("transformOk")->click(); }, "OK in Warp"},
                {"mode_warp", [this] { find<QPushButton>("transformCancel")->click(); }, "Cancel in Warp"},
                {"mode_warp", [&key] { key(Qt::Key_Escape); }, "Escape in Warp"},
                {"mode_warp", [&key] { key(Qt::Key_Return); }, "Enter in Warp"},
                {"mode_warp", [this] { trigger("selection.deselect"); }, "deselecting in Warp"},
                {"mode_deform", [this] { trigger("selection.deselect"); }, "deselecting"}};
    for (const auto& end : ends) {
        SCOPED_TRACE(end.how);
        if (!doc()->selection())
            select(QRect(100, 60, 20, 20));  // deselecting needs one to take away
        find<QAbstractButton>(end.mode)->click();
        ASSERT_TRUE(canvas()->hasTransform());
        EXPECT_EQ(checked(), QString::fromLatin1(end.mode));
        end.stop();
        EXPECT_FALSE(canvas()->hasTransform());
        EXPECT_EQ(checked(), QString());
    }

    trigger("layer.transform");  // Ctrl+T: the saved mode, the one last clicked
    ASSERT_TRUE(canvas()->hasTransform());
    EXPECT_EQ(checked(), QStringLiteral("mode_deform"));
    find<QAbstractButton>("mode_rotate")->click();
    EXPECT_EQ(checked(), QStringLiteral("mode_rotate")) << "another mode, the same transform";
    EXPECT_EQ(canvas()->transformSession()->mode(), TransformMode::Rotate);
}

// Warp's Grid shows while Warp is the open transform's mode, and Perspective, which doesn't act on a warp, is greyed out then.
// The Grid's value reaches the open warp, and Ctrl+T starts in Warp again when it was the last mode clicked.
TEST_F(SelectionMenuTest, GridShowsOnlyWhileWarping) {
    window->tools()->setFixedTool(FixedTool::Marquee);
    QWidget* page = find<QWidget>("marqueePage");
    auto* grid = find<ValueBar>("warpGridBar");
    EXPECT_FALSE(grid->isVisibleTo(page));
    EXPECT_EQ(grid->minimum(), 1);
    EXPECT_EQ(grid->maximum(), 10);
    EXPECT_TRUE(find<ValueBar>("perspectiveBar")->isEnabled());
    paint(QRect(100, 60, 40, 40), Qt::red);

    find<QAbstractButton>("mode_warp")->click();
    ASSERT_TRUE(canvas()->hasTransform());
    EXPECT_TRUE(canvas()->transformSession()->warping());
    EXPECT_TRUE(grid->isVisibleTo(page));
    EXPECT_FALSE(find<ValueBar>("perspectiveBar")->isEnabled());
    const auto onPage = [page](QWidget* w) { return w->mapTo(page, QPoint()).y(); };
    EXPECT_GT(onPage(grid), onPage(find<QAbstractButton>("mode_warp"))) << "below the modes";
    EXPECT_LT(onPage(grid), onPage(find<QPushButton>("transformOk"))) << "above OK";
    EXPECT_EQ(grid->value(), 3);
    grid->setValue(5);
    EXPECT_EQ(canvas()->transformSession()->warp().cells, 5);
    EXPECT_TRUE(test::saveScreenshot(page->grab(), QStringLiteral("marquee_page_warp")));

    find<QAbstractButton>("mode_resize")->click();
    EXPECT_FALSE(grid->isVisibleTo(page)) << "another mode, the same transform";
    EXPECT_TRUE(find<ValueBar>("perspectiveBar")->isEnabled());
    find<QAbstractButton>("mode_warp")->click();
    EXPECT_TRUE(grid->isVisibleTo(page));
    find<QPushButton>("transformCancel")->click();
    EXPECT_FALSE(grid->isVisibleTo(page));

    trigger("layer.transform");  // Ctrl+T: the mode last clicked
    ASSERT_TRUE(canvas()->hasTransform());
    EXPECT_TRUE(canvas()->transformSession()->warping());
    EXPECT_EQ(canvas()->transformSession()->warp().cells, 5) << "the Grid is saved with the options";
    EXPECT_TRUE(find<QAbstractButton>("mode_warp")->isChecked());
}

// A warp applied by OK is one undo step, named as the other modes' are.
TEST_F(SelectionMenuTest, WarpAppliesAsOneStep) {
    paint(QRect(100, 60, 40, 40), Qt::red);
    find<QAbstractButton>("mode_warp")->click();
    TransformSession* s = canvas()->transformSession();
    ASSERT_TRUE(s && s->warping());
    s->beginWarpDrag(s->warpHitTest({140, 100}, 1.0), {140, 100});
    s->dragTo({170, 125}, {});
    s->endDrag();
    const int base = steps();
    find<QPushButton>("transformOk")->click();
    EXPECT_FALSE(canvas()->hasTransform());
    EXPECT_EQ(steps(), base + 1);
    EXPECT_EQ(doc()->undoStack()->undoText(), QStringLiteral("Transform Layer"));
    EXPECT_EQ(doc()->currentLayer()->pixels.pixel(160, 115)[3], kChannelOne);
}

TEST_F(SelectionMenuTest, FlipRotateActOnSelection) {
    paint(QRect(100, 60, 20, 40), Qt::red);
    select(QRect(100, 60, 40, 40));
    window->tools()->setFixedTool(FixedTool::Marquee);
    const int base = steps();
    find<QPushButton>("reverseHorizontal")->click();
    EXPECT_EQ(steps(), base + 1);
    EXPECT_EQ(content(), QRect(120, 60, 20, 40));
    find<QPushButton>("reverseVertical")->click();
    EXPECT_EQ(content(), QRect(120, 60, 20, 40));
    find<QPushButton>("rotate90cw")->click();
    EXPECT_EQ(content().size(), QSize(40, 20));
    find<QPushButton>("rotate90ccw")->click();
    EXPECT_EQ(content().size(), QSize(20, 40));
    EXPECT_EQ(steps(), base + 4);
}

TEST_F(SelectionMenuTest, TurnsApplyTransformFirst) {
    paint(QRect(100, 60, 40, 40), Qt::red);
    ASSERT_TRUE(canvas()->beginTransform(TransformMode::Resize));
    canvas()->transformSession()->beginDrag(H::Corner2, {140, 100});
    canvas()->transformSession()->dragTo({180, 140}, {});
    canvas()->transformSession()->endDrag();
    const int base = steps();
    find<QPushButton>("reverseHorizontal")->click();
    EXPECT_FALSE(canvas()->hasTransform());
    EXPECT_EQ(steps(), base + 2);
    EXPECT_EQ(content(), QRect(100, 60, 80, 80).adjusted(-3, -3, 3, 3)) << "with the default Final quality's soft edge (Bicubic)";
}

TEST(LayerThumbnailSelection, ModifiersCombine) {
    Document doc(QSize(300, 200), Qt::white);
    doc.paintTarget(doc.currentLayerId()).value()->fill(QRect(100, 60, 40, 40), Qt::red);
    const LayerId a = doc.currentLayerId();
    ASSERT_TRUE(doc.addLayer());
    doc.paintTarget(doc.currentLayerId()).value()->fill(QRect(120, 80, 40, 40), Qt::blue);
    const LayerId b = doc.currentLayerId();
    LayerPanel panel;
    panel.setDocument(&doc);
    const auto count = [&doc] {
        int n = 0;
        for (int y = 0; y < 200; ++y)
            for (int x = 0; x < 300; ++x)
                n += doc.selection() && doc.selection()->at(x, y) > 0;
        return n;
    };
    panel.selectionFromLayer(a, Qt::ControlModifier);
    EXPECT_EQ(count(), 1600);
    panel.selectionFromLayer(b, Qt::ControlModifier | Qt::ShiftModifier);
    EXPECT_EQ(count(), 2800);
    panel.selectionFromLayer(b, Qt::ControlModifier | Qt::AltModifier);
    EXPECT_EQ(count(), 1200);
    panel.selectionFromLayer(a, Qt::ControlModifier | Qt::AltModifier | Qt::ShiftModifier);
    EXPECT_EQ(count(), 1200);
    panel.selectionFromLayer(b, Qt::ControlModifier);
    EXPECT_EQ(count(), 1600);
}

TEST(LayerThumbnailSelection, ACtrlClickOnTheThumbnailDoesIt) {
    test::applyTheme();
    Document doc(QSize(300, 200), Qt::white);
    doc.paintTarget(doc.currentLayerId()).value()->fill(QRect(100, 60, 40, 40), Qt::red);
    LayerPanel panel;
    panel.resize(260, 520);
    panel.setDocument(&doc);
    panel.show();
    QCoreApplication::processEvents();
    auto* view = panel.findChild<QTreeView*>("layerTree");
    ASSERT_NE(view, nullptr);
    const QRect row = view->visualRect(view->model()->index(0, 0));
    ASSERT_TRUE(row.isValid());
    bool found = false;
    int where = -1;
    for (int x = row.left(); x < row.right() && !found; x += 2) {
        QMouseEvent press(QEvent::MouseButtonPress, QPointF(x, row.center().y()), QPointF(x, row.center().y()), Qt::LeftButton,
                          Qt::LeftButton, Qt::ControlModifier);
        QCoreApplication::sendEvent(view->viewport(), &press);
        QMouseEvent release(QEvent::MouseButtonRelease, QPointF(x, row.center().y()), QPointF(x, row.center().y()), Qt::LeftButton,
                            Qt::NoButton, Qt::ControlModifier);
        QCoreApplication::sendEvent(view->viewport(), &release);
        if (doc.selection()) {
            found = true;
            where = x;
        }
    }
    ASSERT_TRUE(found);
    EXPECT_GT(where, row.left() + 12);
    EXPECT_LT(where, row.left() + 90);
    ASSERT_TRUE(doc.deselect());
    QMouseEvent plain(QEvent::MouseButtonPress, QPointF(where, row.center().y()), QPointF(where, row.center().y()), Qt::LeftButton,
                      Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(view->viewport(), &plain);
    EXPECT_FALSE(doc.selection());
}

TEST_F(SelectionMenuTest, ToolOptionsAreSavedWithTheToolBox) {
    FixedToolOptions o = window->tools()->fixedOptions();
    o.lasso.mode = LassoMode::Polygonal;
    o.wand.gapTolerance = 12;
    o.marquee.transformMode = TransformMode::Rotate;
    o.marquee.final = transform::Interpolation::Lanczos2;
    window->tools()->setFixedOptions(o);
    window->close();
    ToolBox fresh;
    ToolBoxStore store(&fresh, ToolBoxStore::defaultPath());
    ASSERT_TRUE(store.load().ok());
    EXPECT_EQ(fresh.fixedOptions(), o);
}

namespace {

// Lets the window paint (the canvas draws on the first frames after it is shown, and the queued reset of its view runs).
void settle() {
    for (int i = 0; i < 15; ++i) {
        QCoreApplication::processEvents();
        QThread::msleep(15);
    }
}

}

TEST_F(SelectionMenuTest, ScreenshotOfTheWindowWithASelection) {
    paint(QRect(300, 300, 400, 300), QColor(200, 80, 60));
    window->resize(1400, 900);
    settle();
    canvas()->setZoom(0.5, QPointF(canvas()->width() / 2.0, canvas()->height() / 2.0));
    select(QRect(250, 250, 300, 200));
    window->tools()->setFixedTool(FixedTool::Marquee);
    settle();
    EXPECT_TRUE(test::saveScreenshot(window->grab(), QStringLiteral("main_window_marquee_selection")));
    EXPECT_TRUE(test::saveScreenshot(QPixmap::fromImage(canvas()->grabFramebuffer()), QStringLiteral("canvas_with_selection")));
    trigger("layer.transform");
    settle();
    EXPECT_TRUE(test::saveScreenshot(QPixmap::fromImage(canvas()->grabFramebuffer()), QStringLiteral("canvas_transform_handles")));
    EXPECT_TRUE(test::saveScreenshot(window->grab(), QStringLiteral("main_window_transform")));
}

namespace {

// Gives the layer a mask that hides a square, the mask left as the editing target.
void maskWithHole(Document& doc, LayerId id) {
    ASSERT_TRUE(doc.addLayerMask(id));
    ASSERT_TRUE(doc.setSelection(selection::rectangle(doc.size(), QRectF(10, 10, 20, 20), false)));
    ASSERT_TRUE(doc.clearLayer(id));
    ASSERT_TRUE(doc.deselect());
}

}

// Copy Layer Mask is greyed on a layer without a mask, Paste Layer Mask until a mask has been copied, which is then kept.
TEST_F(SelectionMenuTest, MaskEntriesGreyedUntilUsable) {
    EXPECT_FALSE(action("layer.copyMask")->isEnabled());
    EXPECT_FALSE(action("layer.pasteMask")->isEnabled());
    ASSERT_TRUE(doc()->addLayerMask(doc()->currentLayerId()));
    EXPECT_TRUE(action("layer.copyMask")->isEnabled());
    EXPECT_FALSE(action("layer.pasteMask")->isEnabled());
    trigger("layer.copyMask");
    EXPECT_TRUE(action("layer.pasteMask")->isEnabled());
    ASSERT_TRUE(doc()->addLayer());
    EXPECT_FALSE(action("layer.copyMask")->isEnabled()) << "the new layer has no mask";
    EXPECT_TRUE(action("layer.pasteMask")->isEnabled()) << "the copied mask is kept";
}

// Paste Layer Mask gives the copied mask to the current layer, replacing its own, as one undo step.
TEST_F(SelectionMenuTest, PasteMaskReplacesMask) {
    const LayerId first = doc()->currentLayerId();
    maskWithHole(*doc(), first);
    trigger("layer.copyMask");
    const LayerId second = doc()->addLayer().value();
    ASSERT_TRUE(doc()->addLayerMask(second));
    const int layers = doc()->layers().layerCount(), base = steps();
    trigger("layer.pasteMask");
    EXPECT_EQ(steps(), base + 1);
    EXPECT_EQ(doc()->layers().layerCount(), layers);
    EXPECT_EQ(*doc()->layer(second)->mask, *doc()->layer(first)->mask);
}

// With a mask as the target, Edit › Copy copies the whole mask without a selection, and Edit › Paste then pastes it onto the
// current layer: no new layer is made.
TEST_F(SelectionMenuTest, CopyOnMaskTargetCopiesMask) {
    const LayerId first = doc()->currentLayerId();
    maskWithHole(*doc(), first);
    ASSERT_TRUE(doc()->maskTarget());
    EXPECT_TRUE(action("edit.copy")->isEnabled()) << "the whole mask, so no selection is needed";
    trigger("edit.copy");
    EXPECT_TRUE(action("layer.pasteMask")->isEnabled());
    const LayerId second = doc()->addLayer().value();
    const int layers = doc()->layers().layerCount();
    EXPECT_TRUE(action("edit.paste")->isEnabled());
    trigger("edit.paste");
    EXPECT_EQ(doc()->layers().layerCount(), layers) << "a mask, not a new layer";
    ASSERT_TRUE(doc()->layer(second)->mask);
    EXPECT_EQ(*doc()->layer(second)->mask, *doc()->layer(first)->mask);
}

// The latest copy decides what Edit › Paste pastes: pixels copied after a mask, here or in another program, paste as pixels.
TEST_F(SelectionMenuTest, PixelsCopiedAfterMaskPaste) {
    maskWithHole(*doc(), doc()->currentLayerId());
    trigger("edit.copy");
    const LayerId pixels = doc()->addLayer().value();
    paint(QRect(100, 60, 20, 20), Qt::red);
    select(QRect(100, 60, 20, 20));
    trigger("edit.copy");
    int layers = doc()->layers().layerCount();
    trigger("edit.paste");
    EXPECT_EQ(doc()->layers().layerCount(), layers + 1) << "the pixels, as a new layer";
    EXPECT_FALSE(doc()->layer(pixels)->mask);
    EXPECT_TRUE(action("layer.pasteMask")->isEnabled()) << "Paste Layer Mask keeps the mask";

    doc()->setCurrentLayer(doc()->layers().root().children.front().props.id);
    doc()->setMaskTarget(true);
    trigger("edit.copy");
    QImage outside(8, 8, QImage::Format_RGB32);
    outside.fill(Qt::blue);
    QGuiApplication::clipboard()->setImage(outside);
    layers = doc()->layers().layerCount();
    trigger("edit.paste");
    EXPECT_EQ(doc()->layers().layerCount(), layers + 1) << "another program's picture, copied last";
}

// The layer list's right-click menu holds the four layer style entries and the two mask entries, and makes the row clicked current first, as a left click does.
TEST_F(SelectionMenuTest, RowMenuChoosesRowFirst) {
    const LayerId first = doc()->currentLayerId();
    maskWithHole(*doc(), first);
    ASSERT_TRUE(doc()->addLayer());
    auto* view = find<QTreeView>("layerTree");
    ASSERT_TRUE(view);
    const QModelIndex row = view->model()->index(1, 0);  // the bottom layer: the list shows the top layer first
    ASSERT_EQ(LayerId(row.data(LayerTreeModel::LayerIdRole).toUInt()), first);
    const QPoint at = view->visualRect(row).center();
    QContextMenuEvent click(QContextMenuEvent::Mouse, at, view->viewport()->mapToGlobal(at));
    QCoreApplication::sendEvent(view->viewport(), &click);
    EXPECT_EQ(doc()->currentLayerId(), first);
    auto* menu = find<QMenu>("layerRowMenu");
    ASSERT_TRUE(menu);
    EXPECT_TRUE(menu->isVisible());
    EXPECT_EQ(listed(*menu), (QStringList{"layer.styles", "layer.copyStyles", "layer.pasteStyles", "layer.clearStyles", "---",
                                          "layer.copyMask", "layer.pasteMask"}));
    EXPECT_TRUE(action("layer.copyMask")->isEnabled()) << "the row's layer has a mask";
    menu->close();
}

// A text layer's row lists Rasterize too, after a separator, and it rasterizes the row clicked, not the layer that was current. Other
// rows don't list it.
TEST_F(SelectionMenuTest, TextRowMenuRasterizes) {
    TextContent content;
    content.runs = {{QStringLiteral("Hello"), TextStyle{}}};
    const LayerId text = doc()->addTextLayer(content).value();
    const LayerId above = doc()->addLayer().value();
    auto* view = find<QTreeView>("layerTree");
    auto* menu = find<QMenu>("layerRowMenu");
    auto* model = window->findChild<LayerTreeModel*>();
    ASSERT_TRUE(view && menu && model);
    const auto openOn = [&](LayerId id) {
        const QPoint at = view->visualRect(model->indexOf(id)).center();
        QContextMenuEvent click(QContextMenuEvent::Mouse, at, view->viewport()->mapToGlobal(at));
        QCoreApplication::sendEvent(view->viewport(), &click);
    };
    openOn(text);
    EXPECT_EQ(listed(*menu).mid(kCommonRows), (QStringList{"---", "layer.rasterize"}));
    EXPECT_TRUE(action("layer.rasterize")->isEnabled());
    EXPECT_TRUE(test::saveScreenshot(window->grab(), QStringLiteral("layer_text_row_window")));
    EXPECT_TRUE(test::saveScreenshot(menu->grab(), QStringLiteral("layer_text_row_menu")));
    const int base = steps();
    menu->actions().constLast()->trigger();
    menu->close();
    EXPECT_FALSE(doc()->layer(text)->isText());
    EXPECT_EQ(steps(), base + 1);

    for (const LayerId id : {text, above}) {
        openOn(id);
        EXPECT_EQ(listed(*menu).size(), kCommonRows) << "neither text nor styled";
        menu->close();
    }
    EXPECT_TRUE(action("layer.rasterize")->isVisible()) << "Layer still lists it";
}

namespace {

// Selects the layers' rows in the Layers panel, as Ctrl+clicks do; the last one becomes current.
void selectLayerRows(MainWindow& window, std::initializer_list<LayerId> ids) {
    auto* view = window.findChild<QTreeView*>(QStringLiteral("layerTree"));
    auto* model = window.findChild<LayerTreeModel*>();
    ASSERT_TRUE(view && model);
    QItemSelectionModel::SelectionFlags flags = QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows;
    for (const LayerId id : ids) {
        view->selectionModel()->setCurrentIndex(model->indexOf(id), flags);
        flags = QItemSelectionModel::Select | QItemSelectionModel::Rows;
    }
}

}

// Layer › New Layer Folder does what the panel's button does: several chosen layers go into the new folder.
TEST_F(SelectionMenuTest, FolderCommandTakesChosen) {
    const LayerId low = doc()->currentLayerId();
    const LayerId high = doc()->addLayer().value();
    selectLayerRows(*window, {low, high});
    const int base = steps();
    trigger("layer.newFolder");
    ASSERT_TRUE(doc()->currentLayer()->isFolder());
    EXPECT_EQ(doc()->layers().parentOf(low)->props.id, doc()->currentLayerId());
    EXPECT_EQ(doc()->layers().parentOf(high)->props.id, doc()->currentLayerId());
    EXPECT_EQ(steps(), base + 1);
    trigger("layer.newFolder");
    EXPECT_TRUE(doc()->currentLayer()->children.empty()) << "one row chosen: an empty folder";
}

// With several layers chosen in the Layers panel, Copy takes all of them and Paste puts them back above the current layer, in
// their order, as one step, chosen. Other programs get the picture they make together.
TEST_F(SelectionMenuTest, CopiesAllChosenLayers) {
    const LayerId low = doc()->currentLayerId();
    paint(QRect(100, 60, 40, 40), Qt::red);
    const LayerId high = doc()->addLayer().value();
    paint(QRect(120, 60, 40, 40), Qt::blue);
    select(QRect(100, 60, 80, 40));
    selectLayerRows(*window, {low, high});
    trigger("edit.copy");
    const QImage clip = QGuiApplication::clipboard()->image();
    ASSERT_EQ(clip.size(), QSize(60, 40));
    EXPECT_EQ(clip.pixelColor(5, 5), QColor(Qt::red));
    EXPECT_EQ(clip.pixelColor(30, 5), QColor(Qt::blue)) << "the higher layer covers the lower one";

    const int layers = doc()->layers().layerCount();
    const int base = steps();
    trigger("edit.paste");
    EXPECT_EQ(doc()->layers().layerCount(), layers + 2);
    EXPECT_EQ(steps(), base + 1);
    const std::vector<LayerId> chosen = window->findChild<LayerPanel*>()->selectedLayers();
    ASSERT_EQ(chosen.size(), 2u);
    const LayerNode& root = doc()->layers().root();
    ASSERT_EQ(root.children.size(), 4u);
    EXPECT_EQ(root.children[2].pixels.contentBounds(true), QRect(100, 60, 40, 40));
    EXPECT_EQ(root.children[3].pixels.contentBounds(true), QRect(120, 60, 40, 40));
    EXPECT_EQ(doc()->currentLayerId(), root.children[3].props.id);
    for (const LayerId id : chosen)
        EXPECT_TRUE(id == root.children[2].props.id || id == root.children[3].props.id) << id.value();
}

// With several layers chosen and nothing selected, Copy is offered and takes the whole layers, hidden ones too.
TEST_F(SelectionMenuTest, CopiesChosenLayersWhole) {
    const LayerId low = doc()->currentLayerId();
    paint(QRect(10, 10, 20, 20), Qt::red);
    const LayerId high = doc()->addLayer().value();
    paint(QRect(150, 100, 20, 20), Qt::blue);
    ASSERT_FALSE(doc()->selection());
    selectLayerRows(*window, {low, high});
    EXPECT_TRUE(action("edit.copy")->isEnabled());
    trigger("edit.copy");
    EXPECT_EQ(QGuiApplication::clipboard()->image().size(), QSize(160, 110));
    trigger("edit.paste");
    const LayerNode& root = doc()->layers().root();
    ASSERT_EQ(root.children.size(), 4u);
    EXPECT_EQ(root.children[2].pixels.contentBounds(true), QRect(10, 10, 20, 20));
    EXPECT_EQ(root.children[3].pixels.contentBounds(true), QRect(150, 100, 20, 20));

    for (const LayerId id : {low, high}) {
        LayerProps p = doc()->layer(id)->props;
        p.visible = false;
        ASSERT_TRUE(doc()->setLayerProps(id, p));
    }
    selectLayerRows(*window, {low, high});
    trigger("edit.copy");
    trigger("edit.paste");
    ASSERT_EQ(doc()->layers().root().children.size(), 6u) << "hidden layers copy too, though they make no picture";
}

// Clear Layer, from the menu or the panel's button, on one layer or several, takes only what lies in the selection; it stays.
TEST_F(SelectionMenuTest, ClearTakesOnlyTheSelection) {
    const LayerId low = doc()->currentLayerId();
    paint(QRect(100, 60, 40, 40), Qt::red);
    const LayerId high = doc()->addLayer().value();
    paint(QRect(100, 60, 40, 40), Qt::blue);
    select(QRect(100, 60, 20, 40));
    selectLayerRows(*window, {low, high});
    const int base = steps();
    trigger("layer.erase");
    EXPECT_EQ(steps(), base + 1);
    for (const LayerId id : {low, high}) {
        EXPECT_EQ(doc()->layer(id)->pixels.contentBounds(true), QRect(120, 60, 20, 40)) << id.value();
    }
    EXPECT_TRUE(doc()->selection());
    ASSERT_TRUE(doc()->undo());

    selectLayerRows(*window, {high});
    find<QToolButton>("clearLayerButton")->click();
    EXPECT_EQ(doc()->layer(high)->pixels.contentBounds(true), QRect(120, 60, 20, 40));
    EXPECT_EQ(doc()->layer(low)->pixels.contentBounds(true), QRect(100, 60, 40, 40));
    EXPECT_TRUE(doc()->selection());
}

// A soft selection clears in proportion to how much each pixel is selected.
TEST_F(SelectionMenuTest, SoftSelectionClearsInPart) {
    paint(QRect(100, 60, 40, 40), Qt::red);
    SelectionMask half(doc()->size());
    std::vector<std::uint16_t> row(40, static_cast<std::uint16_t>(kOne / 2));
    for (int y = 60; y < 100; ++y)
        half.writeRow(y, 100, 40, row.data());
    half.squeeze();
    ASSERT_TRUE(doc()->setSelection(half));
    find<QToolButton>("clearLayerButton")->click();
    EXPECT_NEAR(doc()->currentLayer()->pixels.pixel(110, 70)[3], kOne / 2, 1);
}

// Duplicate Layer (Shift+D) from the Layer menu duplicates every chosen layer, as one step, and chooses the copies.
TEST_F(SelectionMenuTest, DuplicateTakesEveryChosen) {
    const LayerId low = doc()->currentLayerId();
    const LayerId high = doc()->addLayer().value();
    selectLayerRows(*window, {low, high});
    const int base = steps();
    trigger("layer.copy");
    EXPECT_EQ(steps(), base + 1);
    const LayerNode& root = doc()->layers().root();
    ASSERT_EQ(root.children.size(), 4u);
    EXPECT_EQ(root.children[0].props.id, low);
    EXPECT_EQ(root.children[2].props.id, high);
    EXPECT_EQ(window->findChild<LayerPanel*>()->selectedLayers(),
              (std::vector<LayerId>{root.children[1].props.id, root.children[3].props.id}));
}

namespace {

// A plain click on the layer's name in the Layers panel, as the mouse makes it.
void clickLayerRow(MainWindow& window, LayerId id, Qt::KeyboardModifiers mods = Qt::NoModifier) {
    auto* view = window.findChild<QTreeView*>(QStringLiteral("layerTree"));
    auto* model = window.findChild<LayerTreeModel*>();
    ASSERT_TRUE(view && model);
    const QRect row = view->visualRect(model->indexOf(id));
    const QPointF at(row.left() + test::px(120), row.center().y());
    const QPointF global = view->viewport()->mapToGlobal(at);
    QMouseEvent press(QEvent::MouseButtonPress, at, global, Qt::LeftButton, Qt::LeftButton, mods);
    QMouseEvent release(QEvent::MouseButtonRelease, at, global, Qt::LeftButton, Qt::NoButton, mods);
    QCoreApplication::sendEvent(view->viewport(), &press);
    QCoreApplication::sendEvent(view->viewport(), &release);
    QCoreApplication::processEvents();
}

}

// Paste gives what was copied last: several layers, then one, then several again, then a selection's pixels, a folder, and
// another program's picture, with nothing selected on the canvas unless said.
TEST_F(SelectionMenuTest, PasteGivesTheLastCopy) {
    const LayerId low = doc()->currentLayerId();
    paint(QRect(10, 10, 20, 20), Qt::red);
    const LayerId high = doc()->addLayer().value();
    paint(QRect(150, 100, 20, 20), Qt::blue);
    const auto pastedTop = [this] { return doc()->currentLayerId(); };  // Paste makes the top pasted layer current
    const auto copyAndPaste = [this](int added) {
        const int layers = int(doc()->layers().root().children.size());
        trigger("edit.copy");
        trigger("edit.paste");
        EXPECT_EQ(int(doc()->layers().root().children.size()), layers + added);
    };

    selectLayerRows(*window, {low, high});
    copyAndPaste(2);
    clickLayerRow(*window, low);
    ASSERT_EQ(window->findChild<LayerPanel*>()->selectedLayers(), std::vector<LayerId>{low});
    EXPECT_TRUE(action("edit.copy")->isEnabled()) << "one layer, nothing selected: the whole layer";
    copyAndPaste(1);
    EXPECT_EQ(doc()->layer(pastedTop())->pixels.contentBounds(true), QRect(10, 10, 20, 20)) << "the one layer, not the two again";

    selectLayerRows(*window, {low, high});
    copyAndPaste(2);

    clickLayerRow(*window, high);
    select(QRect(150, 100, 10, 10));
    copyAndPaste(1);
    EXPECT_EQ(doc()->layer(pastedTop())->pixels.contentBounds(true), QRect(150, 100, 10, 10));
    ASSERT_FALSE(doc()->selection()) << "Paste deselects";

    doc()->setCurrentLayer(high);
    const LayerId folder = doc()->addFolder().value();
    ASSERT_TRUE(doc()->moveLayer(high, folder, 0));
    clickLayerRow(*window, folder);
    copyAndPaste(1);
    ASSERT_TRUE(doc()->layer(pastedTop())->isFolder());
    EXPECT_EQ(doc()->layer(pastedTop())->children.size(), 1u) << "with what is in it";

    selectLayerRows(*window, {low, high});
    trigger("edit.copy");
    QImage outside(30, 30, QImage::Format_ARGB32);
    outside.fill(Qt::green);
    QGuiApplication::clipboard()->setImage(outside);
    QCoreApplication::processEvents();
    const int layers = doc()->layers().layerCount();
    trigger("edit.paste");
    EXPECT_EQ(doc()->layers().layerCount(), layers + 1) << "another program's picture, copied last";
    EXPECT_EQ(doc()->currentLayer()->pixels.contentBounds(true).size(), QSize(30, 30));
}
