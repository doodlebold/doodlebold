#include "core/brush/BrushResources.h"
#include "core/document/Document.h"
#include "core/layers/StyleRender.h"
#include "core/tools/ToolBoxStore.h"
#include "ui/CanvasView.h"
#include "ui/Components.h"
#include "ui/DocumentTabs.h"
#include "ui/LayerStylesDialog.h"
#include "ui/MainWindow.h"
#include "ui/PatternList.h"
#include "ui/Theme.h"
#include "ui/ValueBar.h"
#include "ui/animation/AnimationController.h"
#include "ui/panels/LayerPanel.h"
#include "ui/panels/LayerTreeModel.h"
#include "ScreenshotSupport.h"

#include <QAction>
#include <QCheckBox>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QAbstractItemView>
#include <QDialogButtonBox>
#include <QFile>
#include <QGuiApplication>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QStandardItemModel>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTreeView>

#include <gtest/gtest.h>

#include <functional>
#include <memory>

using namespace doodlebold;
using Style = LayerStylesDialog::Style;

namespace {

void click(QWidget* on, const QPoint& at) {
    const QPointF pos(at), global = on->mapToGlobal(pos);
    QMouseEvent press(QEvent::MouseButtonPress, pos, global, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(on, &press);
    QMouseEvent release(QEvent::MouseButtonRelease, pos, global, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(on, &release);
    QCoreApplication::processEvents();
}

template <typename T> T* control(const QWidget& in, const char* name) {
    T* w = in.findChild<T*>(QString::fromLatin1(name));
    EXPECT_NE(w, nullptr) << name;
    return w;
}

// The dialog by itself, with Doodlebold's own pictures as Resources.
struct Dialog {
    QTemporaryDir dir;
    BrushResourceLibrary library{dir.filePath(QStringLiteral("brushes"))};
    std::unique_ptr<LayerStylesDialog> dialog;
    int changes = 0;

    explicit Dialog(const LayerStyles& styles = {}, int light = LayerStyles::kDefaultLight) {
        test::applyTheme();
        dialog = std::make_unique<LayerStylesDialog>(QStringLiteral("Fox"), styles, light, &library);
        QObject::connect(dialog.get(), &LayerStylesDialog::changed, [this] { ++changes; });
        dialog->show();
        QCoreApplication::processEvents();
    }
    QListWidget* list() const { return control<QListWidget>(*dialog, "stylesList"); }
    const LayerStyles& styles() const { return dialog->styles(); }
    QRect row(Style style) const { return list()->visualItemRect(list()->item(style)); }
    void clickName(Style style) const { click(list()->viewport(), row(style).center()); }
    void clickTick(Style style) const {
        click(list()->viewport(), {row(style).left() + test::px(12) + test::px(7), row(style).center().y()});
    }
    void set(const char* bar, int value) const { control<ValueBar>(*dialog, bar)->setValue(value); }
};

}

// A press on a style's name only shows its settings, as the keyboard's going through the list does; its tick turns it on or off.
TEST(LayerStylesDialog, NameShowsTickToggles) {
    Dialog d;
    EXPECT_EQ(d.list()->currentRow(), Style::DropShadow) << "none is on: Drop Shadow";
    EXPECT_EQ(d.styles(), LayerStyles());
    d.clickName(Style::Stroke);
    EXPECT_EQ(d.list()->currentRow(), Style::Stroke);
    EXPECT_EQ(d.changes, 0);
    EXPECT_EQ(d.styles(), LayerStyles());
    d.clickTick(Style::Stroke);
    EXPECT_TRUE(d.styles().stroke.on);
    d.clickName(Style::Stroke);
    EXPECT_TRUE(d.styles().stroke.on) << "a press on its name leaves it on";
    d.clickTick(Style::Stroke);
    EXPECT_FALSE(d.styles().stroke.on);
    d.clickTick(Style::InnerGlow);
    EXPECT_TRUE(d.styles().innerGlow.on);
    EXPECT_EQ(d.list()->currentRow(), Style::InnerGlow);
    d.clickTick(Style::InnerGlow);
    EXPECT_FALSE(d.styles().innerGlow.on);
    const int before = d.changes;
    QKeyEvent up(QEvent::KeyPress, Qt::Key_Up, Qt::NoModifier);
    QCoreApplication::sendEvent(d.list(), &up);
    EXPECT_EQ(d.list()->currentRow(), Style::InnerShadow);
    EXPECT_EQ(d.changes, before);
    EXPECT_EQ(d.styles(), LayerStyles());
}

// It opens on the first style that is on, and a changed setting turns its style on.
TEST(LayerStylesDialog, ChangedSettingTurnsStyleOn) {
    LayerStyles styles;
    styles.outerGlow.on = styles.innerShadow.on = true;
    Dialog d(styles);
    EXPECT_EQ(d.list()->currentRow(), Style::InnerShadow);
    d.set("stylesBevelDepth", 250);
    EXPECT_TRUE(d.styles().bevel.on);
    EXPECT_EQ(d.styles().bevel.depth, 250);
    EXPECT_EQ(d.list()->item(Style::BevelEmboss)->checkState(), Qt::Checked);
    auto* direction = control<QComboBox>(*d.dialog, "stylesBevelDirection");
    direction->setCurrentIndex(1);
    EXPECT_TRUE(d.styles().bevel.down);
    auto* mode = control<QComboBox>(*d.dialog, "stylesStrokeMode");
    EXPECT_EQ(mode->findData(static_cast<int>(BlendMode::PassThrough)), -1) << "a folder's own mode";
    mode->setCurrentIndex(mode->findData(static_cast<int>(BlendMode::DifferenceShape)));
    EXPECT_EQ(d.styles().stroke.paint.mode, BlendMode::DifferenceShape);
}

// With Use Global Light one Angle moves every style's; switched off, the style keeps the angle it showed, as its own.
TEST(LayerStylesDialog, AnglesFollowGlobalLight) {
    Dialog d({}, 45);
    auto* drop = control<ValueBar>(*d.dialog, "stylesDropShadowAngle");
    auto* bevel = control<ValueBar>(*d.dialog, "stylesBevelAngle");
    EXPECT_EQ(drop->value(), 45);
    drop->setValue(-90);
    EXPECT_EQ(d.dialog->light(), -90);
    EXPECT_EQ(bevel->value(), -90);
    EXPECT_FALSE(d.styles().bevel.on) << "moved along, not turned on";
    control<QCheckBox>(*d.dialog, "stylesBevelGlobalLight")->setChecked(false);
    EXPECT_FALSE(d.styles().bevel.light.global);
    EXPECT_EQ(d.styles().bevel.light.angle, -90);
    bevel->setValue(10);
    EXPECT_EQ(d.dialog->light(), -90);
    EXPECT_EQ(drop->value(), -90);
    control<QCheckBox>(*d.dialog, "stylesBevelGlobalLight")->setChecked(true);
    EXPECT_EQ(bevel->value(), -90);
}

// The Preview box always shows the ticked styles; the Preview check box is for the canvas.
TEST(LayerStylesDialog, BoxShowsTickedStyles) {
    Dialog d;
    auto* box = control<QWidget>(*d.dialog, "stylesPreviewBox");
    const QImage plain = box->grab().toImage();
    d.clickTick(Style::Stroke);
    const QImage stroked = box->grab().toImage();
    EXPECT_NE(stroked, plain);
    auto* preview = control<QCheckBox>(*d.dialog, "stylesPreview");
    const int before = d.changes;
    preview->setChecked(false);
    EXPECT_EQ(d.changes, before + 1);
    EXPECT_FALSE(d.dialog->isPreviewOn());
    EXPECT_EQ(box->grab().toImage(), stroked);
    d.clickTick(Style::Stroke);
    EXPECT_EQ(box->grab().toImage(), plain);
}

namespace {

class AskedPatternList : public PatternList {
public:
    using PatternList::PatternList;
    QString answer;
    int asked = 0;

protected:
    QString askFile() override {
        ++asked;
        return answer;
    }
};

QStringList rowsOf(const QComboBox& list) {
    QStringList rows;
    for (int i = 0; i < list.count(); ++i)
        rows << list.itemText(i);
    return rows;
}

}

// The Pattern Overlay's list: a picture chosen from the computer goes into Resources' patterns, keeps its colours, and is chosen. One the
// canvas came with that Resources lack has a row too, and only the open list offers the file dialog.
TEST(LayerStylesDialog, PatternFromComputer) {
    test::applyTheme();
    QTemporaryDir dir;
    BrushResourceLibrary library(dir.filePath(QStringLiteral("brushes")));
    QImage dots(20, 20, QImage::Format_ARGB32);
    dots.fill(QColor(60, 140, 230));
    dots.setPixelColor(3, 3, QColor(250, 200, 40));
    const auto carried = PatternPicture::make(QStringLiteral("Canvas"), dots);  // a paper texture's name, and another picture
    AskedPatternList list(&library, carried);
    EXPECT_EQ(list.currentText(), QStringLiteral("Canvas"));
    EXPECT_EQ(list.currentIndex(), list.count() - 1) << "the canvas's own, not the paper of that name";
    EXPECT_EQ(list.picture()->id, carried->id);
    auto* rows = qobject_cast<QStandardItemModel*>(list.model());
    ASSERT_TRUE(rows);
    EXPECT_FALSE(rows->item(0)->isEnabled());
    list.show();
    list.showPopup();
    QCoreApplication::processEvents();
    EXPECT_TRUE(test::saveScreenshot(list.view()->window()->grab(), QStringLiteral("styles_pattern_in_canvas")));
    list.hidePopup();

    int chosen = 0;
    QObject::connect(&list, &PatternList::chosen, [&] { ++chosen; });
    emit list.activated(0);
    EXPECT_EQ(list.asked, 1);
    EXPECT_EQ(chosen, 0) << "the file dialog was cancelled";
    EXPECT_EQ(list.picture()->id, carried->id);

    list.answer = dir.filePath(QStringLiteral("My Dots.png"));
    dots.setPixelColor(9, 9, Qt::black);
    ASSERT_TRUE(dots.save(list.answer));
    emit list.activated(0);
    EXPECT_EQ(chosen, 1);
    EXPECT_EQ(list.currentText(), QStringLiteral("My Dots"));
    EXPECT_EQ(list.picture()->image, dots.convertToFormat(QImage::Format_RGBA8888));
    ASSERT_TRUE(library.lookup(ResourceKind::Pattern, QStringLiteral("My Dots")));
    EXPECT_TRUE(rowsOf(list).contains(QStringLiteral("From Computer")));
    EXPECT_FALSE(rowsOf(list).contains(QStringLiteral("In This Canvas"))) << "no longer the canvas's picture";

    QString refused;
    QObject::connect(&list, &PatternList::refused, [&](const QString& why) { refused = why; });
    QFile text(dir.filePath(QStringLiteral("notes.png")));
    ASSERT_TRUE(text.open(QIODevice::WriteOnly));
    text.write("not a picture");
    text.close();
    list.importFile(text.fileName());
    EXPECT_FALSE(refused.isEmpty());
    EXPECT_EQ(list.currentText(), QStringLiteral("My Dots"));
}

namespace {

class LayerStylesUiTest : public testing::Test {
protected:
    void SetUp() override {
        QStandardPaths::setTestModeEnabled(true);  // never touch the real tools.json
        test::applyTheme();
        QFile::remove(ToolBoxStore::defaultPath());
        window = std::make_unique<MainWindow>();
        window->newDocument();  // before show(): the offscreen platform cannot paint a canvas added to a visible window
        window->show();
        QCoreApplication::processEvents();
        paint(QRect(100, 100, 200, 150), QColor(220, 110, 60));
    }
    void TearDown() override { QFile::remove(ToolBoxStore::defaultPath()); }

    QAction* action(const char* id) const {
        QAction* a = window->command(QString::fromLatin1(id));
        EXPECT_NE(a, nullptr) << id;
        return a;
    }
    void trigger(const char* id) const {
        action(id)->trigger();
        QCoreApplication::processEvents();
    }
    Document* doc() const { return window->tabs()->currentDocument(); }
    int steps() const { return doc()->undoStack()->count(); }
    void paint(const QRect& r, const QColor& c) const {
        doc()->paintTarget(doc()->currentLayerId()).value()->fill(r, c);
        doc()->notifyPixelsChanged(doc()->currentLayerId(), r);
    }
    void give(LayerId id, const LayerStyles& styles) const { ASSERT_TRUE(doc()->pasteLayerStyles({id}, styles).ok()); }
    const LayerStylesRef& stylesOf(LayerId id) const { return doc()->layer(id)->props.styles; }
    LayerStylesDialog* dialog() const { return window->findChild<LayerStylesDialog*>(); }
    void press(QDialogButtonBox::StandardButton button) const {
        dialog()->findChild<QDialogButtonBox*>()->button(button)->click();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCoreApplication::processEvents();
    }
    // Selects the layers' rows in the Layers panel, as Ctrl+clicks do; the last one becomes current.
    void choose(std::initializer_list<LayerId> ids) const {
        auto* view = window->findChild<QTreeView*>(QStringLiteral("layerTree"));
        auto* model = window->findChild<LayerTreeModel*>();
        QItemSelectionModel::SelectionFlags flags = QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows;
        for (const LayerId id : ids) {
            view->selectionModel()->setCurrentIndex(model->indexOf(id), flags);
            flags = QItemSelectionModel::Select | QItemSelectionModel::Rows;
        }
        QCoreApplication::processEvents();
    }

    std::unique_ptr<MainWindow> window;
};

LayerStyles stroked(int size = 6) {
    LayerStyles s;
    s.stroke.on = true;
    s.stroke.size = size;
    s.stroke.paint.colour = 0xff102030;  // seen on white paper, as the start colour isn't
    return s;
}

}

// While the dialog is open the canvas shows its values and nothing else changes; Cancel puts the canvas back, the light too.
TEST_F(LayerStylesUiTest, CancelPutsAllBack) {
    const LayerId id = doc()->currentLayerId();
    give(id, stroked());
    const int before = steps();
    const QImage was = doc()->projection().copy();
    trigger("layer.styles");
    ASSERT_TRUE(dialog());
    EXPECT_EQ(dialog()->windowTitle(), QStringLiteral("Layer Styles: ") + doc()->layer(id)->props.name);
    EXPECT_EQ(doc()->projection(), was);
    control<ValueBar>(*dialog(), "stylesDropShadowAngle")->setValue(-20);
    control<ValueBar>(*dialog(), "stylesStrokeSize")->setValue(20);
    const QImage shown = doc()->projection().copy();
    EXPECT_NE(shown, was);
    EXPECT_EQ(stylesOf(id)->stroke.size, 6);
    EXPECT_EQ(steps(), before);

    auto* preview = control<QCheckBox>(*dialog(), "stylesPreview");
    preview->setChecked(false);
    EXPECT_EQ(doc()->projection(), was) << "Preview off: the canvas without the dialog's values";
    preview->setChecked(true);
    EXPECT_EQ(doc()->projection(), shown);
    press(QDialogButtonBox::Cancel);
    EXPECT_FALSE(dialog());
    EXPECT_EQ(doc()->projection(), was);
    EXPECT_EQ(doc()->globalLight(), LayerStyles::kDefaultLight);
    EXPECT_EQ(steps(), before);
}

// OK keeps the values and the light in one undo step, also with Preview off; untouched, it is none.
TEST_F(LayerStylesUiTest, OkIsOneUndoStep) {
    const LayerId id = doc()->currentLayerId();
    const int before = steps();
    const QImage was = doc()->projection().copy();
    trigger("layer.styles");
    press(QDialogButtonBox::Ok);
    EXPECT_EQ(steps(), before) << "nothing touched";
    EXPECT_FALSE(stylesOf(id));

    trigger("layer.styles");
    control<ValueBar>(*dialog(), "stylesDropShadowAngle")->setValue(-20);
    control<ValueBar>(*dialog(), "stylesStrokeSize")->setValue(20);
    control<ValueBar>(*dialog(), "stylesDropShadowDistance")->setValue(50);
    const QImage shown = doc()->projection().copy();
    EXPECT_NE(shown, was);
    control<QCheckBox>(*dialog(), "stylesPreview")->setChecked(false);
    press(QDialogButtonBox::Ok);
    EXPECT_EQ(steps(), before + 1);
    EXPECT_EQ(doc()->projection(), shown);
    EXPECT_EQ(doc()->globalLight(), -20);
    EXPECT_TRUE(stylesOf(id)->dropShadow.on && stylesOf(id)->stroke.on);
    trigger("edit.undo");
    EXPECT_EQ(doc()->projection(), was);
    EXPECT_EQ(doc()->globalLight(), LayerStyles::kDefaultLight);
}

// With several layers chosen the dialog shows the current one's styles, and OK gives them all what was changed in it.
TEST_F(LayerStylesUiTest, OkReachesEveryChosenLayer) {
    const LayerId low = doc()->currentLayerId();
    const LayerId high = doc()->addLayer().value(), apart = doc()->addLayer().value();
    LayerStyles shadowed;
    shadowed.dropShadow.on = true;
    give(low, shadowed);
    give(high, stroked());
    choose({low, high});
    const int before = steps();
    trigger("layer.styles");
    ASSERT_TRUE(dialog());
    EXPECT_EQ(dialog()->styles().stroke.size, 6) << "the current layer's";
    control<ValueBar>(*dialog(), "stylesStrokeSize")->setValue(20);
    press(QDialogButtonBox::Ok);
    EXPECT_EQ(steps(), before + 1);
    EXPECT_EQ(stylesOf(high)->stroke.size, 20);
    EXPECT_FALSE(stylesOf(high)->dropShadow.on);
    EXPECT_EQ(stylesOf(low)->stroke, stylesOf(high)->stroke);
    EXPECT_TRUE(stylesOf(low)->dropShadow.on) << "its own stays";
    EXPECT_FALSE(stylesOf(apart)) << "not chosen";
}

// Copy keeps the current layer's styles for Paste, which gives them to every chosen layer in one step, as Clear takes them; the entries
// are on when there is something to copy, paste or clear, also when only other rows are chosen. A picture copied is still what Paste pastes.
TEST_F(LayerStylesUiTest, CopyPasteAndClear) {
    const LayerId low = doc()->currentLayerId();
    const LayerId middle = doc()->addLayer().value();
    const LayerId high = doc()->addLayer().value();
    QCoreApplication::processEvents();
    EXPECT_TRUE(action("layer.styles")->isEnabled());
    for (const char* id : {"layer.copyStyles", "layer.pasteStyles", "layer.clearStyles"})
        EXPECT_FALSE(action(id)->isEnabled()) << id;
    give(low, stroked());
    choose({low, high});
    EXPECT_FALSE(action("layer.copyStyles")->isEnabled()) << "the current layer has none";
    EXPECT_TRUE(action("layer.clearStyles")->isEnabled()) << "a chosen one has";
    choose({high});
    EXPECT_FALSE(action("layer.clearStyles")->isEnabled());

    QImage picture(8, 8, QImage::Format_RGB32);
    picture.fill(Qt::blue);
    QGuiApplication::clipboard()->setImage(picture);
    choose({low});
    trigger("layer.copyStyles");
    EXPECT_EQ(QGuiApplication::clipboard()->image().size(), picture.size()) << "the clipboard is left alone";
    EXPECT_TRUE(action("layer.pasteStyles")->isEnabled());

    choose({middle, high});
    const int before = steps();
    trigger("layer.pasteStyles");
    EXPECT_EQ(steps(), before + 1);
    EXPECT_EQ(stylesOf(middle), stylesOf(low));
    EXPECT_EQ(stylesOf(high), stylesOf(low));
    EXPECT_EQ(window->findChild<LayerPanel*>()->selectedLayers().size(), 2u) << "still chosen";
    trigger("layer.clearStyles");
    EXPECT_EQ(steps(), before + 2);
    EXPECT_FALSE(stylesOf(middle) || stylesOf(high));
    EXPECT_TRUE(stylesOf(low));
}

// Rasterize is in the right-click menu of any layer with styles, and draws them into its pixels.
TEST_F(LayerStylesUiTest, StyledRowRasterizes) {
    const LayerId id = doc()->currentLayerId();
    give(id, stroked());
    QCoreApplication::processEvents();
    const QImage was = doc()->projection().copy();
    auto* view = window->findChild<QTreeView*>(QStringLiteral("layerTree"));
    auto* menu = window->findChild<QMenu*>(QStringLiteral("layerRowMenu"));
    ASSERT_TRUE(view && menu);
    const QPoint at = view->visualRect(view->model()->index(0, 0)).center();
    QContextMenuEvent asked(QContextMenuEvent::Mouse, at, view->viewport()->mapToGlobal(at));
    QCoreApplication::sendEvent(view->viewport(), &asked);
    ASSERT_TRUE(menu->actions().contains(action("layer.rasterize")));
    action("layer.rasterize")->trigger();
    menu->close();
    EXPECT_FALSE(stylesOf(id));
    EXPECT_EQ(doc()->projection(), was);
}

// In an animation it is about the frame shown: playing stops, and the other frames' layers keep their styles.
TEST_F(LayerStylesUiTest, PlayingStopsForTheDialog) {
    ASSERT_TRUE(doc()->addFrames(3).ok());
    ASSERT_TRUE(doc()->goToBeat(1).ok());
    auto* animation = window->findChild<AnimationController*>();
    ASSERT_TRUE(animation);
    animation->togglePlay();
    ASSERT_TRUE(doc()->isPlaying());
    trigger("layer.styles");
    EXPECT_FALSE(doc()->isPlaying());
    ASSERT_TRUE(dialog());
    const LayerId id = doc()->currentLayerId();
    control<ValueBar>(*dialog(), "stylesStrokeSize")->setValue(20);
    press(QDialogButtonBox::Ok);
    EXPECT_TRUE(stylesOf(id).shows());
    int styled = 0;
    for (int beat = 0; beat < 4; ++beat) {
        const auto frame = doc()->frameStack(beat);
        styled += styles::anyShown(frame.root().children);
    }
    EXPECT_EQ(styled, 1);
}

// The dialog blocks its window, but should the canvas be closed under it, OK has nothing to change.
TEST_F(LayerStylesUiTest, OkWithoutTheCanvasIsSafe) {
    doc()->markSaved(QString(), false);  // closing asks nothing
    trigger("layer.styles");
    ASSERT_TRUE(dialog());
    control<ValueBar>(*dialog(), "stylesStrokeSize")->setValue(20);
    ASSERT_TRUE(window->tabs()->requestCloseTab(0));
    ASSERT_FALSE(doc());
    press(QDialogButtonBox::Ok);
    EXPECT_FALSE(dialog());
}

namespace {

QImage shapes(const QSize& size, const std::function<void(QPainter&)>& draw) {
    QImage picture(size, QImage::Format_ARGB32_Premultiplied);
    picture.fill(Qt::transparent);
    QPainter p(&picture);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    draw(p);
    return picture;
}

// `over`, a popup of its own window, laid on a picture of `under` where the screen shows it.
QPixmap grabTogether(QWidget& under, QWidget& over) {
    const QRect a(under.mapToGlobal(QPoint()), under.size()), b(over.mapToGlobal(QPoint()), over.size());
    QPixmap shot(a.united(b).size());
    shot.fill(Theme::color(Theme::Token::Window));
    QPainter p(&shot);
    p.drawPixmap(a.topLeft() - a.united(b).topLeft(), under.grab());
    p.drawPixmap(b.topLeft() - a.united(b).topLeft(), over.grab());
    return shot;
}

// Texts wider than their place, among what `page` shows.
QStringList cutTexts(const QWidget& page) {
    QStringList cut;
    for (const QWidget* w : page.findChildren<QWidget*>()) {
        const bool text = qobject_cast<const QLabel*>(w) || qobject_cast<const QCheckBox*>(w);
        if (text && w->isVisible() && w->sizeHint().width() > w->width())
            cut << w->objectName() + QLatin1Char(' ') + QString::number(w->sizeHint().width()) + QLatin1Char('>') +
                       QString::number(w->width());
    }
    return cut;
}

}

// The dialog on each style, its lists open, the menus and the Layers panel, as pictures; and no text of it is cut short.
TEST_F(LayerStylesUiTest, EveryStyleHasItsPage) {
    const QSize size(416, 258);
    window->resize(test::px(1280), test::px(760));
    ASSERT_TRUE(doc()->resizeCanvas(size, Qt::AlignCenter).ok());
    const LayerId background = doc()->currentLayerId();
    paint(QRect(QPoint(), size), QColor(0x6f, 0x9f, 0x86));
    const LayerId fox = doc()->addImageLayer(TiledImage(size), QStringLiteral("Fox")).value();
    doc()->paintTarget(fox).value()->writeImage(shapes(size,
                                                       [](QPainter& p) {
                                                           p.setBrush(QColor(0xf2, 0x9a, 0x4a));
                                                           p.drawEllipse(QRect(60, 60, 190, 160));
                                                           p.drawPolygon(QPolygon({{70, 120}, {90, 30}, {140, 70}}));
                                                           p.drawPolygon(QPolygon({{240, 120}, {220, 30}, {170, 70}}));
                                                       }),
                                                {0, 0});
    doc()->notifyPixelsChanged(fox, QRect(QPoint(), size));
    LayerStyles styles;
    styles.stroke.on = true;
    styles.dropShadow.on = true;
    give(fox, styles);
    const LayerId greeting = doc()->addImageLayer(TiledImage(size), QStringLiteral("Greeting to everybody out there")).value();
    paint(QRect(290, 60, 90, 60), QColor(0xd8, 0x45, 0x2f));
    LayerStyles bevelled;
    bevelled.bevel.on = true;
    give(greeting, bevelled);
    doc()->setCurrentLayer(fox);
    choose({fox});
    EXPECT_TRUE(test::saveScreenshot(window->grab(), QStringLiteral("styles_window")));
    EXPECT_TRUE(test::saveScreenshot(window->findChild<LayerPanel*>()->grab(), QStringLiteral("styles_layers_panel")));

    trigger("layer.copyStyles");
    for (QAction* top : window->menuBar()->actions())
        if (top->objectName() == QLatin1String("Layer")) {
            top->menu()->popup(window->mapToGlobal(QPoint(test::px(200), test::px(30))));
            QCoreApplication::processEvents();
            EXPECT_TRUE(test::saveScreenshot(top->menu()->grab(), QStringLiteral("styles_layer_menu")));
            top->menu()->close();
        }
    auto* view = window->findChild<QTreeView*>(QStringLiteral("layerTree"));
    const QPoint at = view->visualRect(view->model()->index(1, 0)).center();
    QContextMenuEvent asked(QContextMenuEvent::Mouse, at, view->viewport()->mapToGlobal(at));
    QCoreApplication::sendEvent(view->viewport(), &asked);
    auto* row = window->findChild<QMenu*>(QStringLiteral("layerRowMenu"));
    EXPECT_TRUE(test::saveScreenshot(row->grab(), QStringLiteral("styles_row_menu")));
    row->close();

    trigger("layer.styles");
    ASSERT_TRUE(dialog());
    const QSize opened = dialog()->size();
    auto* list = control<QListWidget>(*dialog(), "stylesList");
    EXPECT_TRUE(list->viewport()->rect().contains(list->visualItemRect(list->item(Style::DropShadow)))) << "every row is in sight";
    for (int style = 0; style < LayerStylesDialog::StyleCount; ++style)  // all seven on, for the pictures
        list->item(style)->setCheckState(Qt::Checked);
    for (int style = 0; style < LayerStylesDialog::StyleCount; ++style) {
        click(list->viewport(), list->visualItemRect(list->item(style)).center());
        EXPECT_EQ(dialog()->size(), opened) << "it keeps its size";
        EXPECT_EQ(cutTexts(*dialog()), QStringList()) << style;
        EXPECT_TRUE(test::saveScreenshot(dialog()->grab(), QStringLiteral("styles_dialog_%1").arg(style)));
        for (const char* open : {"stylesPatternPicture", "stylesBevelHighlightMode"}) {
            auto* combo = control<QComboBox>(*dialog(), open);
            if (!combo->isVisible())
                continue;
            combo->showPopup();
            QCoreApplication::processEvents();
            EXPECT_TRUE(
                test::saveScreenshot(grabTogether(*dialog(), *combo->view()->window()), QLatin1String(open) + QStringLiteral("_open")));
            combo->hidePopup();
        }
    }
    press(QDialogButtonBox::Cancel);
    EXPECT_EQ(doc()->layer(background)->props.styles.shows(), false);
}
