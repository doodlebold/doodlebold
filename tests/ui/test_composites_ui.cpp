// Composites in the interface: the blocks in the timeline, their menus and dialog, the Composites popup, drawing on a block, and
// exports while a composite is open.
#include "ScreenshotSupport.h"

#include "core/animation/Composites.h"
#include "core/document/Document.h"
#include "core/options/AppOptions.h"
#include "core/raster/TiledImage.h"
#include "ui/BulkChangeDialog.h"
#include "ui/CanvasView.h"
#include "ui/DocumentTabs.h"
#include "ui/MainWindow.h"
#include "ui/Toast.h"
#include "ui/animation/AnimationController.h"
#include "ui/animation/CompositeList.h"
#include "ui/animation/CompositesPopup.h"
#include "ui/animation/FrameStrip.h"
#include "ui/animation/TimelinePanel.h"
#include "ui/animation/TrackLabels.h"

#include <QAction>
#include <QApplication>
#include <QElapsedTimer>
#include <QContextMenuEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMouseEvent>
#include <QPushButton>
#include <QScrollBar>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTimer>
#include <QToolButton>
#include <QUndoStack>

#include <gtest/gtest.h>

#include <algorithm>
#include <functional>
#include <memory>

using namespace doodlebold;

namespace {

constexpr int kPictureWaitMs = 5000;  // the longest a thumbnail's thread may take

void settle() {
    for (int i = 0; i < 5; ++i) {
        QCoreApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    }
}

bool waitFor(const std::function<bool()>& done, int ms = kPictureWaitMs) {
    QElapsedTimer clock;
    clock.start();
    while (!done() && clock.elapsed() < ms)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    return done();
}

void mouse(QWidget* w, QEvent::Type type, const QPoint& pos, Qt::KeyboardModifiers mods = {}) {
    const Qt::MouseButtons held = type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::MouseButtons(Qt::LeftButton);
    QMouseEvent e(type, QPointF(pos), w->mapToGlobal(QPointF(pos)), type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton, held, mods);
    QCoreApplication::sendEvent(w, &e);
}
void click(QWidget* w, const QPoint& pos, Qt::KeyboardModifiers mods = {}) {
    mouse(w, QEvent::MouseButtonPress, pos, mods);
    mouse(w, QEvent::MouseButtonRelease, pos, mods);
}
void doubleClick(QWidget* w, const QPoint& pos) {
    click(w, pos);
    mouse(w, QEvent::MouseButtonDblClick, pos);
    mouse(w, QEvent::MouseButtonRelease, pos);
}
// As Qt does: first asked for as a shortcut, then, if someone took it, sent as a key. Whether it was taken.
bool key(QWidget* w, int k, Qt::KeyboardModifiers mods = {}) {
    QKeyEvent ask(QEvent::ShortcutOverride, k, mods);
    ask.ignore();
    QCoreApplication::sendEvent(w, &ask);
    if (!ask.isAccepted())
        return false;
    QKeyEvent press(QEvent::KeyPress, k, mods);
    QCoreApplication::sendEvent(w, &press);
    return true;
}

class CompositesUiTest : public testing::Test {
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
        window->command(QStringLiteral("canvas.showTimeline"))->trigger();
        settle();
    }
    // `count` frames on one track, each with a square of its own, further right in each.
    void frames(int count) {
        for (int i = 0; i < count; ++i) {
            if (i > 0) {
                ASSERT_TRUE(doc->newFrame());
            }
            paint(QColor::fromHsv(i * 40 % 360, 200, 200), i);
        }
        settle();
    }
    void paint(const QColor& color, int at) {
        const int side = doc->size().height() / 3;
        const QRect square(at * side / 3, side, side, side);
        const LayerId id = doc->currentLayerId();
        const auto target = doc->paintTarget(id);
        ASSERT_TRUE(target);
        TileMap before;
        const QRect tiles = target.value()->tileRange(square);
        for (int ty = tiles.top(); ty <= tiles.bottom(); ++ty)
            for (int tx = tiles.left(); tx <= tiles.right(); ++tx)
                before[TileCoord{tx, ty}] = target.value()->tileShared(tx, ty);
        target.value()->fill(square, color);
        doc->notifyPixelsChanged(id, square);
        doc->commitPixelEdit(id, before, QStringLiteral("Paint"));
    }
    // A composite of `count` frames, named, its block the timeline's one frame.
    int composite(int count, const QString& name) {
        frames(count);
        std::vector<animation_ops::FrameCell> cells;
        for (int i = 0; i < count; ++i)
            cells.push_back({0, i});
        const auto made = doc->makeComposite(cells, name);
        EXPECT_TRUE(made);
        settle();
        return made ? made.value() : 0;
    }
    // More of them, unused, by copying `id`.
    void more(int id, const QStringList& names) {
        for (const QString& name : names) {
            const auto made = doc->duplicateComposites({id});
            ASSERT_TRUE(made);
            ASSERT_TRUE(doc->renameComposite(made.value().front(), name));
        }
        settle();
    }
    // Takes back the last of `more`'s: its name, then the copy.
    void undoCopy() {
        doc->undoStack()->undo();
        doc->undoStack()->undo();
        settle();
    }
    int called(const QString& name) const {
        for (const CompositeHandle& c : doc->animation().composites)
            if (c->name == name)
                return c->id;
        return 0;
    }
    QStringList namesOf(const std::vector<int>& ids) const {
        QStringList out;
        for (const int id : ids)
            out << doc->animation().composite(id)->name;
        return out;
    }
    const AnimationFrame& block(int track = 0, int frame = 0) const {
        return doc->animation().tracks[static_cast<std::size_t>(track)].frames[static_cast<std::size_t>(frame)];
    }
    TimelinePanel* panel() { return window->animation()->panel(); }
    FrameStrip* strip() { return panel()->strip(); }
    QToolButton* button(const char* name) { return window->findChild<QToolButton*>(QLatin1String(name)); }
    CompositesPopup* popup() {
        if (!panel()->compositesButton()->isChecked())
            panel()->compositesButton()->click();
        settle();
        return window->animation()->compositesPopup();
    }
    CompositeList* list() { return popup()->list(); }
    QPoint row(const QString& name) {
        const std::vector<int> ids = list()->shown();
        const auto at = std::ranges::find(ids, called(name)) - ids.begin();
        return list()->rowRect(static_cast<int>(at)).center();
    }
    void drag(const QPoint& from, QWidget* onto, const QPoint& to) {
        QWidget* v = list()->viewport();
        mouse(v, QEvent::MouseButtonPress, from);
        mouse(v, QEvent::MouseMove, from + QPoint(test::px(20), 0));
        const QPoint end = v->mapFromGlobal(onto->mapToGlobal(to));
        mouse(v, QEvent::MouseMove, end);
        mouse(v, QEvent::MouseButtonRelease, end);
        settle();
    }
    QStringList toasts() const {
        QStringList out;
        for (const Toast* t : window->findChildren<Toast*>())
            if (!t->isLeaving())
                out << t->text();
        return out;
    }
    // The menu that opens within `open`, given to `use`, then closed.
    void withMenu(const char* name, const std::function<void()>& open, const std::function<void(QMenu*)>& use) {
        bool seen = false;
        QTimer::singleShot(0, window.get(), [&] {
            auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            ASSERT_TRUE(menu) << name;
            EXPECT_EQ(menu->objectName(), QLatin1String(name));
            seen = true;
            use(menu);
            if (menu->isVisible())
                menu->close();
        });
        open();
        EXPECT_TRUE(seen);
        settle();
    }
    void rightClick(QWidget* w, const QPoint& pos) {
        QContextMenuEvent e(QContextMenuEvent::Mouse, pos, w->mapToGlobal(pos));
        QCoreApplication::sendEvent(w, &e);
    }
    static QStringList textsOf(const QMenu* menu) {
        QStringList out;
        for (const QAction* a : menu->actions())
            out << (a->isSeparator() ? QStringLiteral("-") : a->text().section(QLatin1Char('\t'), 0, 0));
        return out;
    }
    static void pick(QMenu* menu, const QString& text) {
        for (QAction* a : menu->actions())
            if (a->text().section(QLatin1Char('\t'), 0, 0) == text) {
                menu->setActiveAction(a);
                QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
                QCoreApplication::sendEvent(menu, &enter);
                return;
            }
        ADD_FAILURE() << text.toStdString() << " is not in the menu";
    }
    QImage grabbed(int track = 0, int frame = 0) { return strip()->grab(strip()->cellRect(track, frame)).toImage(); }

    std::unique_ptr<MainWindow> window;
    Document* doc = nullptr;
};

}

// ---- The blocks ----

// The strip across a block's top is its composite's colour, over the pictures of the frames inside, each at its own beat.
TEST_F(CompositesUiTest, ABlockShowsNameAndPictures) {
    composite(4, QStringLiteral("Walk"));
    const QColor colour = track_labels::colour(doc->animation().composites.front()->label);
    const QRect cell = strip()->cellRect(0, 0);
    const auto at = [&](int beat, int y) {
        return grabbed().pixelColor(QPoint(beat * strip()->beatWidth() + strip()->beatWidth() / 2, y) * grabbed().devicePixelRatio());
    };
    EXPECT_EQ(at(3, FrameStrip::kBlockStrip / 2), colour);
    ASSERT_TRUE(waitFor([&] { return at(2, cell.height() - test::px(8)) != Theme::color(Theme::Token::Window); }));
    EXPECT_NE(at(2, cell.height() - test::px(8)), colour);
}

// The edge drags by whole beats, past a frame's own limit, as one undo step; part repeats stay.
TEST_F(CompositesUiTest, DraggingTheEdgeRepeats) {
    composite(4, QStringLiteral("Walk"));
    ASSERT_TRUE(doc->setFrameHold(0, AnimationFrame::kMaxHold));
    settle();
    const int steps = doc->undoStack()->count();
    const QRect cell = strip()->cellRect(0, 0);
    const QPoint edge(cell.right() - 1, cell.center().y());
    mouse(strip(), QEvent::MouseButtonPress, edge);
    mouse(strip(), QEvent::MouseMove, edge + QPoint(3 * strip()->beatWidth(), 0));
    mouse(strip(), QEvent::MouseMove, edge + QPoint(6 * strip()->beatWidth(), 0));
    mouse(strip(), QEvent::MouseButtonRelease, edge + QPoint(6 * strip()->beatWidth(), 0));
    EXPECT_EQ(block().hold, AnimationFrame::kMaxHold + 6);
    EXPECT_EQ(doc->undoStack()->count(), steps + 1);
}

// Repeats are darker than the pictures they repeat.
TEST_F(CompositesUiTest, RepeatsAreDimmed) {
    composite(2, QStringLiteral("Walk"));
    ASSERT_TRUE(doc->repeatComposite(0, 0, 2));
    settle();
    const auto paper = [&](int beat) {
        const QImage image = grabbed();
        return image.pixelColor(QPoint(beat * strip()->beatWidth() + strip()->beatWidth() / 2, FrameStrip::kBlockStrip + test::px(3)) *
                                image.devicePixelRatio());
    };
    ASSERT_TRUE(waitFor([&] { return paper(0) == QColor(Qt::white); }));
    EXPECT_LT(paper(2).lightness(), 200);
    EXPECT_GT(paper(2).lightness(), 150);
}

// An edit inside a composite shows in the block's picture; moving the playhead over the block makes none again.
TEST_F(CompositesUiTest, PicturesFollowTheEdit) {
    const int id = composite(3, QStringLiteral("Walk"));
    CompositeThumbnails thumbs(48);
    thumbs.setDocument(doc);
    int made = 0;
    QObject::connect(&thumbs, &CompositeThumbnails::made, [&made] { ++made; });
    for (int b = 0; b < 3; ++b)
        thumbs.picture(id, b);
    ASSERT_TRUE(waitFor([&] { return made == 3; }));
    for (int b = 0; b < 3; ++b) {
        ASSERT_TRUE(b == doc->beat() || doc->goToBeat(b));
        for (int i = 0; i < 3; ++i)
            EXPECT_FALSE(thumbs.picture(id, i).isNull());
    }
    settle();
    EXPECT_EQ(made, 3);
    const QImage before = thumbs.picture(id, 1);
    const QImage other = thumbs.picture(id, 2);
    ASSERT_TRUE(doc->openComposite(id, 1));
    paint(Qt::black, 2);
    ASSERT_TRUE(doc->closeComposite());
    thumbs.picture(id, 1);
    thumbs.picture(id, 2);
    ASSERT_TRUE(waitFor([&] { return made == 4; }));
    settle();
    EXPECT_EQ(made, 4);
    EXPECT_NE(thumbs.picture(id, 1), before);
    EXPECT_EQ(thumbs.picture(id, 2), other);
}

TEST_F(CompositesUiTest, DoubleClickOpensAndBackCloses) {
    const int id = composite(3, QStringLiteral("Walk"));
    ASSERT_TRUE(doc->repeatComposite(0, 0, 2));
    ASSERT_TRUE(doc->goToBeat(4));
    settle();
    EXPECT_FALSE(button("timelineBack")->isVisible());
    const int top = strip()->mapTo(window.get(), QPoint(0, 0)).y();
    // The press of a double-click goes to the block's first beat, as a click on any frame does.
    doubleClick(strip(), strip()->cellRect(0, 0).center());
    settle();
    EXPECT_EQ(doc->openCompositeId(), id);
    EXPECT_EQ(strip()->mapTo(window.get(), QPoint(0, 0)).y(), top) << "the lanes stay where they were";
    EXPECT_TRUE(button("timelineBack")->isVisible());
    EXPECT_FALSE(button("timelineExport")->isVisible());
    EXPECT_FALSE(button("timelineAddMenu")->isVisible());
    EXPECT_EQ(window->findChild<QLabel*>(QStringLiteral("timelineCompositeName"))->text(), QStringLiteral("Walk"));
    EXPECT_EQ(window->findChild<QLabel*>(QStringLiteral("timelineCompositeUses"))->text(), QStringLiteral("Used 1 time"));
    button("timelineBack")->click();
    settle();
    EXPECT_EQ(doc->openCompositeId(), 0);
    EXPECT_FALSE(button("timelineBack")->isVisible());
    EXPECT_TRUE(button("timelineExport")->isVisible());
}

// ---- The menus and the dialog ----

TEST_F(CompositesUiTest, MakeCompositeOpensThePopup) {
    frames(3);
    strip()->selectFrames({0, 1, 2});
    ASSERT_TRUE(panel()->action(QStringLiteral("timelineMakeComposite"))->isEnabled());
    panel()->action(QStringLiteral("timelineMakeComposite"))->trigger();
    settle();
    ASSERT_EQ(doc->animation().composites.size(), 1U);
    EXPECT_TRUE(popup()->isVisible());
    EXPECT_EQ(namesOf(popup()->chosen()), QStringList{QStringLiteral("Composite 1")});
    EXPECT_FALSE(panel()->action(QStringLiteral("timelineMakeComposite"))->isEnabled()) << "a block is chosen";
    EXPECT_FALSE(button("compositeMake")->isEnabled());
}

TEST_F(CompositesUiTest, ABlockHasItsOwnMenu) {
    const int id = composite(3, QStringLiteral("Walk"));
    const QPoint on = strip()->cellRect(0, 0).center();
    withMenu(
        "blockMenu", [&] { rightClick(strip(), on); },
        [&](QMenu* menu) {
            EXPECT_EQ(textsOf(menu), QStringList({"Open Composite", "Repeat …", "Break Apart", "Rename …", "-", "Delete"}));
            pick(menu, QStringLiteral("Open Composite"));
        });
    EXPECT_EQ(doc->openCompositeId(), id);
    ASSERT_TRUE(doc->closeComposite());
    settle();
    withMenu("blockMenu", [&] { rightClick(strip(), on); }, [&](QMenu* menu) { pick(menu, QStringLiteral("Break Apart")); });
    EXPECT_EQ(doc->animation().track()->frameCount(), 3);
    withMenu("frameMenu", [&] { rightClick(strip(), on); }, [](QMenu*) {});
}

TEST_F(CompositesUiTest, RepeatCompositeCounts) {
    RepeatCompositeDialog dialog(8, 1);
    auto* times = dialog.findChild<QSpinBox*>(QStringLiteral("repeatCompositeTimes"));
    auto* length = dialog.findChild<QLabel*>(QStringLiteral("repeatCompositeLength"));
    EXPECT_EQ(length->text(), QStringLiteral("The composite plays for 24 frames."));
    times->setValue(5);
    EXPECT_EQ(length->text(), QStringLiteral("The composite plays for 40 frames."));
    EXPECT_EQ(dialog.times(), 5);
    EXPECT_LE(times->maximum() * 8, AnimationFrame::kMaxBlockBeats);
    dialog.show();
    settle();
    EXPECT_TRUE(test::saveScreenshot(dialog.grab(), QStringLiteral("composites_repeat_dialog")));
}

// Repeat … on one block asks how often it plays; the Frame menu's does too.
TEST_F(CompositesUiTest, RepeatOnABlockSetsItsPlays) {
    composite(3, QStringLiteral("Walk"));
    strip()->selectFrames({0});
    QTimer::singleShot(0, window.get(), [] {
        auto* dialog = qobject_cast<RepeatCompositeDialog*>(QApplication::activeModalWidget());
        ASSERT_TRUE(dialog);
        dialog->findChild<QSpinBox*>(QStringLiteral("repeatCompositeTimes"))->setValue(4);
        dialog->accept();
    });
    panel()->action(QStringLiteral("timelineRepeat"))->trigger();
    EXPECT_EQ(block().hold, 12);
}

// ---- Drawing and editing on a block ----

TEST_F(CompositesUiTest, DrawingOffersToOpen) {
    const int id = composite(3, QStringLiteral("Walk"));
    CanvasView* canvas = window->tabs()->currentCanvas();
    const QImage before = doc->displayImage().copy();
    click(canvas, canvas->rect().center());
    settle();
    EXPECT_EQ(toasts(), QStringList{QStringLiteral("This frame is in the composite “Walk”. Open it to draw on it.")});
    EXPECT_EQ(doc->displayImage().copy(), before);
    auto* open = window->findChild<QPushButton*>(QStringLiteral("toastAction"));
    ASSERT_TRUE(open);
    EXPECT_EQ(open->text(), QStringLiteral("Open"));
    waitFor([] { return false; }, 2 * Theme::kMotionBase);  // for the picture
    EXPECT_TRUE(test::saveScreenshot(window->grab(), QStringLiteral("composites_drawing")));
    open->click();
    settle();
    EXPECT_EQ(doc->openCompositeId(), id);
    EXPECT_TRUE(toasts().isEmpty());
}

// A message without a button lets every press through, as before.
TEST_F(CompositesUiTest, PlainMessagesPassPressesOn) {
    ToastStack stack(window.get(), window->tabs());
    stack.showMessage(QStringLiteral("plain"));
    stack.showMessage(QStringLiteral("asks"), QStringLiteral("Open"), [] {});
    EXPECT_TRUE(stack.toasts()[0]->testAttribute(Qt::WA_TransparentForMouseEvents));
    EXPECT_FALSE(stack.toasts()[1]->testAttribute(Qt::WA_TransparentForMouseEvents));
    EXPECT_FALSE(stack.toasts()[0]->findChild<QPushButton*>());
}

// Not faded in yet, nothing of the message shows, the button included; then both do.
TEST_F(CompositesUiTest, TheButtonFadesWithItsMessage) {
    ToastStack stack(window.get(), window->tabs());
    stack.showMessage(QStringLiteral("asks"), QStringLiteral("Open"), [] {});
    Toast* toast = stack.toasts()[0];
    const auto shows = [toast](const QRect& part) {
        QImage image(toast->size(), QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        toast->render(&image, {}, {}, QWidget::DrawChildren);
        const QImage cut = image.copy(part);
        QImage nothing(cut.size(), cut.format());
        nothing.fill(Qt::transparent);
        return cut != nothing;
    };
    EXPECT_FALSE(shows(toast->rect()));
    const QRect button = toast->findChild<QPushButton*>()->geometry();
    EXPECT_TRUE(waitFor([&] { return shows(button); }));
}

// Bulk Change lists the ordinary frames' layers alone.
TEST_F(CompositesUiTest, BulkChangePassesBlocksBy) {
    composite(3, QStringLiteral("Walk"));
    ASSERT_TRUE(doc->newFrame());
    const auto listed = bulkLayersOf(doc->state(), {{0, 0}, {0, 1}});
    ASSERT_EQ(listed.size(), 1U);
    EXPECT_EQ(listed.front().frame, 1);
    EXPECT_TRUE(bulkLayersOf(doc->state(), {{0, 0}}).empty());
}

// With only blocks chosen the frames' commands are refused, and every other command still runs.
TEST_F(CompositesUiTest, OnlyBlocksRefuseFrameEdits) {
    composite(2, QStringLiteral("Walk"));
    ASSERT_TRUE(doc->placeComposite(called("Walk"), 0, 1));
    settle();
    strip()->selectFrames({0, 1});
    settle();
    const int steps = doc->undoStack()->index();
    window->command(QStringLiteral("layer.flatten"))->trigger();
    settle();
    EXPECT_EQ(toasts(), QStringList{describe(EditError::InComposite)});
    EXPECT_EQ(doc->undoStack()->index(), steps);
    window->command(QStringLiteral("layer.bulkChange"))->trigger();
    settle();
    EXPECT_EQ(doc->undoStack()->index(), steps);
    window->command(QStringLiteral("edit.undo"))->trigger();
    settle();
    EXPECT_EQ(doc->undoStack()->index(), steps - 1);
}

// ---- The popup ----

TEST_F(CompositesUiTest, TheButtonOpensAndClosesIt) {
    composite(2, QStringLiteral("Walk"));
    QToolButton* b = panel()->compositesButton();
    b->click();
    settle();
    CompositesPopup* p = window->animation()->compositesPopup();
    EXPECT_TRUE(p->isVisible());
    const auto right = [this](const QWidget* w) { return w->mapTo(window.get(), QPoint(w->width(), 0)).x(); };
    EXPECT_EQ(right(p), right(b));
    EXPECT_LT(p->geometry().bottom(), panel()->mapTo(window.get(), QPoint(0, 0)).y());
    click(strip(), strip()->cellRect(0, 0).center());
    EXPECT_TRUE(p->isVisible()) << "clicking frames keeps it";
    b->click();
    EXPECT_FALSE(p->isVisible());
    b->click();
    ASSERT_TRUE(p->isVisible());
    p->list()->setFocus();
    EXPECT_TRUE(key(p->list(), Qt::Key_Escape));
    EXPECT_FALSE(p->isVisible());
    EXPECT_FALSE(b->isChecked());
    b->click();
    click(window->tabs()->currentCanvas(), QPoint(5, 5));
    EXPECT_FALSE(p->isVisible()) << "touching the canvas closes it";
}

// The touch that closes it paints all the same.
TEST_F(CompositesUiTest, ThePressThatClosesPaints) {
    composite(2, QStringLiteral("Walk"));
    ASSERT_TRUE(doc->newFrame());
    settle();
    CompositesPopup* p = popup();
    ASSERT_TRUE(p->isVisible());
    const int steps = doc->undoStack()->count();
    const QImage before = doc->displayImage().copy();
    CanvasView* canvas = window->tabs()->currentCanvas();
    const QPoint middle = canvas->rect().center();
    mouse(canvas, QEvent::MouseButtonPress, middle);
    mouse(canvas, QEvent::MouseMove, middle + QPoint(test::px(30), 0));
    mouse(canvas, QEvent::MouseButtonRelease, middle + QPoint(test::px(30), 0));
    settle();
    EXPECT_FALSE(p->isVisible());
    EXPECT_EQ(doc->undoStack()->count(), steps + 1);
    EXPECT_NE(doc->displayImage().copy(), before);
}

// Esc clears a search first, then closes.
TEST_F(CompositesUiTest, EscClearsTheSearchFirst) {
    composite(2, QStringLiteral("Walk"));
    CompositesPopup* p = popup();
    auto* search = p->findChild<QLineEdit*>(QStringLiteral("compositeSearch"));
    window->activateWindow();
    search->setFocus();
    settle();
    ASSERT_TRUE(search->hasFocus());
    search->setText(QStringLiteral("x"));
    EXPECT_TRUE(key(search, Qt::Key_Escape));
    EXPECT_TRUE(p->isVisible());
    EXPECT_TRUE(search->text().isEmpty());
    EXPECT_TRUE(key(search, Qt::Key_Escape));
    EXPECT_FALSE(p->isVisible());
}

// It grows upward with its rows, then its list scrolls; a search leaves its size.
TEST_F(CompositesUiTest, ItGrowsThenScrolls) {
    const int id = composite(2, QStringLiteral("A"));
    CompositesPopup* p = popup();
    const int bottom = p->geometry().bottom();
    const int one = p->height();
    EXPECT_EQ(p->list()->height(), CompositeList::kRowHeight);
    more(id, {QStringLiteral("B"), QStringLiteral("C")});
    EXPECT_GT(p->height(), one);
    EXPECT_EQ(p->geometry().bottom(), bottom);
    const int three = p->height();
    p->findChild<QLineEdit*>(QStringLiteral("compositeSearch"))->setText(QStringLiteral("B"));
    settle();
    EXPECT_EQ(p->height(), three);
    more(id, {QStringLiteral("D"), QStringLiteral("E"), QStringLiteral("F"), QStringLiteral("G")});
    EXPECT_EQ(p->list()->height(), CompositesPopup::kListHeight);
    EXPECT_EQ(p->geometry().bottom(), bottom);
}

// At every width of the timeline what its bar shows lies side by side inside it, open or not.
TEST_F(CompositesUiTest, TheBarFitsItsWidth) {
    constexpr int kLeastWhole = 560;  // px: narrower, the bar's buttons were squeezed before there were composites too
    const int id = composite(2, QStringLiteral("A name far too long for a bar as narrow as this one can be"));
    TimelinePanel panel;
    panel.setDocument(doc);
    panel.show();
    for (const bool open : {false, true}) {
        if (open) {
            ASSERT_TRUE(doc->openComposite(id));
        }
        QStringList wrong;
        for (int width = test::px(kLeastWhole); width <= test::px(900); width += test::px(10)) {
            panel.resize(width, test::px(360));
            settle();
            QWidget* bar = panel.compositesButton()->parentWidget();
            int right = 0;
            for (QWidget* w : bar->findChildren<QWidget*>(QString(), Qt::FindDirectChildrenOnly)) {
                if (!w->isVisible())
                    continue;
                right = std::max(right, w->geometry().right() + 1);
                if (w->width() < w->minimumSizeHint().width())
                    wrong << QStringLiteral("%1 cut at %2").arg(w->objectName()).arg(panel.width());
            }
            if (right > bar->width() || bar->mapTo(&panel, QPoint(bar->width(), 0)).x() > panel.width())
                wrong << QStringLiteral("past the bar at %1").arg(panel.width());
        }
        EXPECT_TRUE(wrong.isEmpty()) << open << ": " << wrong.join(QStringLiteral(", ")).toStdString();
    }
}

// Numbers in number order, upper and lower case alike; the search keeps what holds its text.
TEST_F(CompositesUiTest, RowsAreAlphabetical) {
    const int id = composite(2, QStringLiteral("walk 2"));
    more(id, {QStringLiteral("Walk 10"), QStringLiteral("Blink"), QStringLiteral("rain")});
    EXPECT_EQ(namesOf(list()->shown()), QStringList({"Blink", "rain", "walk 2", "Walk 10"}));
    auto* search = popup()->findChild<QLineEdit*>(QStringLiteral("compositeSearch"));
    auto* count = popup()->findChild<QLabel*>(QStringLiteral("compositeCount"));
    EXPECT_EQ(count->text(), QStringLiteral("4 composites"));
    list()->setFocus();
    EXPECT_TRUE(key(list(), Qt::Key_A, Qt::ControlModifier));
    EXPECT_EQ(count->text(), QStringLiteral("4 selected"));
    search->setText(QStringLiteral("WALK"));
    EXPECT_EQ(namesOf(popup()->chosen()), QStringList({"walk 2", "Walk 10"})) << "a search hides the rest from every command";
    click(list()->viewport(), QPoint(list()->viewport()->width() - 2, list()->viewport()->height() - 2));
    EXPECT_EQ(count->text(), QStringLiteral("2 found"));
}

TEST_F(CompositesUiTest, ClicksAndArrowsChoose) {
    const int id = composite(2, QStringLiteral("A"));
    more(id, {QStringLiteral("B"), QStringLiteral("C"), QStringLiteral("D")});
    QWidget* v = list()->viewport();
    click(v, row("B"));
    EXPECT_EQ(namesOf(popup()->chosen()), QStringList({"B"}));
    click(v, row("D"), Qt::ControlModifier);
    EXPECT_EQ(namesOf(popup()->chosen()), QStringList({"B", "D"}));
    click(v, row("B"), Qt::ControlModifier);
    EXPECT_EQ(namesOf(popup()->chosen()), QStringList({"D"}));
    click(v, row("A"));
    click(v, row("C"), Qt::ShiftModifier);
    EXPECT_EQ(namesOf(popup()->chosen()), QStringList({"A", "B", "C"}));
    EXPECT_TRUE(key(list(), Qt::Key_Down));
    EXPECT_EQ(namesOf(popup()->chosen()), QStringList({"D"}));
    EXPECT_TRUE(key(list(), Qt::Key_Up, Qt::ShiftModifier));
    EXPECT_EQ(namesOf(popup()->chosen()), QStringList({"C", "D"}));
}

// From the gap between two rows a box chooses those it touches; Esc brings the earlier choice back.
TEST_F(CompositesUiTest, ABoxChoosesRows) {
    const int id = composite(2, QStringLiteral("A"));
    more(id, {QStringLiteral("B"), QStringLiteral("C"), QStringLiteral("D")});
    QWidget* v = list()->viewport();
    const QPoint gap(row("B").x(), list()->rowRect(0).bottom() + 1 + CompositeList::kRowGap / 2);
    mouse(v, QEvent::MouseButtonPress, gap);
    mouse(v, QEvent::MouseMove, row("C") + QPoint(test::px(60), 0));
    EXPECT_EQ(namesOf(popup()->chosen()), QStringList({"B", "C"}));
    EXPECT_TRUE(test::saveScreenshot(window->grab(), QStringLiteral("composites_popup_box")));
    mouse(v, QEvent::MouseButtonRelease, row("C"));
    EXPECT_EQ(namesOf(popup()->chosen()), QStringList({"B", "C"}));
    mouse(v, QEvent::MouseButtonPress, gap);
    mouse(v, QEvent::MouseMove, row("D"));
    EXPECT_EQ(namesOf(popup()->chosen()), QStringList({"B", "C", "D"}));
    EXPECT_TRUE(key(list(), Qt::Key_Escape));
    EXPECT_EQ(namesOf(popup()->chosen()), QStringList({"B", "C"}));
    EXPECT_TRUE(popup()->isVisible());
    mouse(v, QEvent::MouseButtonRelease, row("D"));
    EXPECT_EQ(namesOf(popup()->chosen()), QStringList({"B", "C"}));
}

// With Ctrl a box starts over a row too, and adds to the rows chosen.
TEST_F(CompositesUiTest, CtrlBoxesFromARow) {
    const int id = composite(2, QStringLiteral("A"));
    more(id, {QStringLiteral("B"), QStringLiteral("C"), QStringLiteral("D")});
    QWidget* v = list()->viewport();
    click(v, row("A"));
    mouse(v, QEvent::MouseButtonPress, row("C"), Qt::ControlModifier);
    mouse(v, QEvent::MouseMove, row("D"), Qt::ControlModifier);
    EXPECT_FALSE(window->findChild<QLabel*>(QStringLiteral("compositeGhost"))) << "no row is dragged";
    mouse(v, QEvent::MouseButtonRelease, row("D"), Qt::ControlModifier);
    EXPECT_EQ(namesOf(popup()->chosen()), QStringList({"A", "C", "D"}));
}

// Undo while a chosen row is pressed: let go, its composite is chosen wherever its row went, and nothing is if it is gone.
TEST_F(CompositesUiTest, AMovedRowIsStillClicked) {
    const int id = composite(2, QStringLiteral("Walk"));
    more(id, {QStringLiteral("Rain"), QStringLiteral("A")});
    QWidget* v = list()->viewport();
    click(v, row("Rain"));
    mouse(v, QEvent::MouseButtonPress, row("Rain"));
    undoCopy();
    ASSERT_EQ(namesOf(list()->shown()), QStringList({"Rain", "Walk"}));
    mouse(v, QEvent::MouseButtonRelease, row("Rain"));
    EXPECT_EQ(namesOf(popup()->chosen()), QStringList({"Rain"}));
}
TEST_F(CompositesUiTest, AGoneRowIsNotClicked) {
    const int id = composite(2, QStringLiteral("Walk"));
    more(id, {QStringLiteral("Rain")});
    QWidget* v = list()->viewport();
    click(v, row("Rain"));
    const QPoint first = row("Rain");
    mouse(v, QEvent::MouseButtonPress, first);
    undoCopy();
    mouse(v, QEvent::MouseButtonRelease, first);
    EXPECT_EQ(namesOf(popup()->chosen()), QStringList()) << "the row that took its place";
    click(v, row("Walk"));
    mouse(v, QEvent::MouseButtonPress, row("Walk"));
    while (!doc->animation().composites.empty())
        doc->undoStack()->undo();
    mouse(v, QEvent::MouseButtonRelease, first);  // no row is left to read
    EXPECT_TRUE(popup()->chosen().empty());
    EXPECT_FALSE(list()->isDragging());
}

// Rows gone while they are dragged, or before the drag began: it ends there, and letting go places nothing and says nothing.
TEST_F(CompositesUiTest, DraggingGoneRowsEnds) {
    const int id = composite(2, QStringLiteral("Walk"));
    QWidget* v = list()->viewport();
    const QRect cell = strip()->cellRect(0, 0);
    const QPoint end = v->mapFromGlobal(strip()->mapToGlobal(QPoint(cell.right() + strip()->beatWidth(), cell.center().y())));
    for (const bool begun : {true, false}) {
        more(id, {QStringLiteral("Rain")});
        const QPoint from = row("Rain");
        mouse(v, QEvent::MouseButtonPress, from);
        if (begun) {
            mouse(v, QEvent::MouseMove, end);
            ASSERT_TRUE(window->findChild<QLabel*>(QStringLiteral("compositeGhost")));
        }
        undoCopy();
        const int steps = doc->undoStack()->index();
        mouse(v, QEvent::MouseMove, end);
        EXPECT_FALSE(window->findChild<QLabel*>(QStringLiteral("compositeGhost"))) << begun;
        EXPECT_FALSE(list()->isDragging()) << begun;
        mouse(v, QEvent::MouseButtonRelease, end);
        EXPECT_EQ(doc->undoStack()->index(), steps) << begun;
        EXPECT_EQ(toasts(), QStringList()) << begun;
        EXPECT_EQ(doc->animation().tracks.front().frameCount(), 1) << begun;
    }
}

// Whether a press adds is settled by Ctrl at the press: let go of first, or pressed later, it changes nothing.
TEST_F(CompositesUiTest, CtrlCountsAtThePress) {
    const int id = composite(2, QStringLiteral("A"));
    more(id, {QStringLiteral("B"), QStringLiteral("C"), QStringLiteral("D")});
    QWidget* v = list()->viewport();
    click(v, row("A"));
    click(v, row("A"));  // on a chosen row, which the next press must forget
    mouse(v, QEvent::MouseButtonPress, row("C"), Qt::ControlModifier);
    mouse(v, QEvent::MouseButtonRelease, row("C"));
    EXPECT_EQ(namesOf(popup()->chosen()), QStringList({"A", "C"}));
    click(v, row("B"));
    mouse(v, QEvent::MouseButtonPress, row("B"));
    mouse(v, QEvent::MouseMove, row("D"), Qt::ControlModifier);
    EXPECT_TRUE(window->findChild<QLabel*>(QStringLiteral("compositeGhost"))) << "a plain press drags the row";
    EXPECT_EQ(namesOf(popup()->chosen()), QStringList({"B"}));
    EXPECT_TRUE(key(list(), Qt::Key_Escape));
}

// Another canvas shown during a press: its composites have the same ids, and are not clicked.
TEST_F(CompositesUiTest, AnotherCanvasEndsThePress) {
    composite(2, QStringLiteral("Walk"));
    CompositeList* l = list();
    click(l->viewport(), row("Walk"));
    mouse(l->viewport(), QEvent::MouseButtonPress, row("Walk"));
    Document other(QSize(64, 64), QColor(Qt::white));
    ASSERT_TRUE(other.newFrame());
    ASSERT_TRUE(other.makeComposite({{0, 0}, {0, 1}}, QStringLiteral("Other")));
    ASSERT_EQ(other.animation().composites.front()->id, called("Walk"));
    l->setDocument(&other);
    EXPECT_FALSE(l->isDragging());
    mouse(l->viewport(), QEvent::MouseButtonRelease, l->rowRect(0).center());
    EXPECT_TRUE(l->chosen().empty());
    l->setDocument(doc);
}

// A search leaves room below the rows it finds: a box starts there.
TEST_F(CompositesUiTest, ABoxStartsBelowTheRows) {
    const int id = composite(2, QStringLiteral("Walk 1"));
    more(id, {QStringLiteral("Walk 2"), QStringLiteral("Rain"), QStringLiteral("Run")});
    popup()->findChild<QLineEdit*>(QStringLiteral("compositeSearch"))->setText(QStringLiteral("walk"));
    QWidget* v = list()->viewport();
    const QPoint below(row("Walk 2").x(), v->height() - test::px(4));
    mouse(v, QEvent::MouseButtonPress, below);
    mouse(v, QEvent::MouseMove, row("Walk 2"));
    EXPECT_EQ(namesOf(popup()->chosen()), QStringList({"Walk 2"}));
    mouse(v, QEvent::MouseMove, row("Walk 1"));
    mouse(v, QEvent::MouseButtonRelease, row("Walk 1"));
    EXPECT_EQ(namesOf(popup()->chosen()), QStringList({"Walk 1", "Walk 2"}));
}

// The rows end where the search field does, or at the scroll bar, which then ends there; nothing else moves.
TEST_F(CompositesUiTest, RowsReachTheSearchField) {
    const int id = composite(2, QStringLiteral("Walk"));
    more(id, {QStringLiteral("A waiting pose with the red cape blowing in the wind"), QStringLiteral("Blink")});
    CompositesPopup* p = popup();
    const auto rightOf = [p](const QWidget* w, int right) { return w->mapTo(p, QPoint(right, 0)).x(); };
    const auto* search = p->findChild<QLineEdit*>(QStringLiteral("compositeSearch"));
    const int right = rightOf(search, search->width());
    const QWidget* v = p->list()->viewport();
    const auto rowsRight = [&] { return rightOf(v, p->list()->rowRect(0).right() + 1); };
    const QScrollBar* bar = p->list()->verticalScrollBar();
    waitFor([] { return false; }, 1000);  // the thumbnails, for the pictures
    EXPECT_FALSE(bar->isVisible());
    EXPECT_EQ(rowsRight(), right);
    EXPECT_EQ(p->width() - right, v->mapTo(p, QPoint(0, 0)).x()) << "the same at the card's left and right";
    EXPECT_TRUE(test::saveScreenshot(p->grab(), QStringLiteral("composites_popup_short")));
    const int width = p->width();
    more(id, {QStringLiteral("Clouds"), QStringLiteral("Grass"), QStringLiteral("Idle"), QStringLiteral("Rain")});
    waitFor([] { return false; }, 1000);
    ASSERT_TRUE(bar->isVisible());
    EXPECT_EQ(rightOf(bar, bar->width()), right);
    EXPECT_EQ(rowsRight(), rightOf(bar, 0));
    EXPECT_EQ(p->width(), width);
    EXPECT_EQ(rightOf(search, search->width()), right);
    EXPECT_TRUE(test::saveScreenshot(p->grab(), QStringLiteral("composites_popup_scrolling")));
}

// Dropped on a track they go there one after another, alphabetically, in one undo step; below the tracks, on a new one.
TEST_F(CompositesUiTest, DroppingPlacesThem) {
    const int id = composite(2, QStringLiteral("Walk"));
    more(id, {QStringLiteral("Blink"), QStringLiteral("Rain")});
    click(list()->viewport(), row("Rain"));
    click(list()->viewport(), row("Blink"), Qt::ControlModifier);
    const int steps = doc->undoStack()->count();
    const QRect cell = strip()->cellRect(0, 0);
    drag(row("Rain"), strip(), QPoint(cell.right() + strip()->beatWidth(), cell.center().y()));
    ASSERT_EQ(doc->animation().tracks.front().frameCount(), 3);
    EXPECT_EQ(block(0, 1).composite, called("Blink"));
    EXPECT_EQ(block(0, 2).composite, called("Rain"));
    EXPECT_EQ(doc->undoStack()->count(), steps + 1);
    EXPECT_TRUE(popup()->isVisible());
    click(list()->viewport(), row("Rain"));
    const QWidget* lanes = strip()->parentWidget();
    drag(row("Rain"), strip(), QPoint(test::px(60), strip()->mapFrom(lanes, QPoint(0, lanes->height() - 2)).y()));
    ASSERT_EQ(doc->animation().trackCount(), 2);
    EXPECT_EQ(block(0, 0).composite, called("Rain"));
    EXPECT_EQ(doc->animation().tracks.front().name, QStringLiteral("Rain"));
}

// Let go anywhere else, nothing changes.
TEST_F(CompositesUiTest, DroppingElsewhereDoesNothing) {
    composite(2, QStringLiteral("Walk"));
    const int steps = doc->undoStack()->count();
    drag(row("Walk"), window->tabs()->currentCanvas(), QPoint(5, 5));
    EXPECT_EQ(doc->undoStack()->count(), steps);
    EXPECT_FALSE(window->findChild<QLabel*>(QStringLiteral("compositeGhost")));
}

TEST_F(CompositesUiTest, DeleteKeepsTheUsedOnes) {
    const int id = composite(2, QStringLiteral("Walk"));
    more(id, {QStringLiteral("Blink"), QStringLiteral("Rain")});
    click(list()->viewport(), row("Walk"));
    EXPECT_TRUE(key(list(), Qt::Key_A, Qt::ControlModifier));
    EXPECT_TRUE(key(list(), Qt::Key_Delete));
    settle();
    EXPECT_EQ(namesOf(list()->shown()), QStringList({"Walk"}));
    EXPECT_EQ(toasts(), QStringList{QStringLiteral("Deleted 2 composites. “Walk” is used 1 time, so it was kept.")});
    EXPECT_EQ(doc->animation().track()->frameCount(), 1);
}

// Pasting in the popup makes new composites; on a track it places the copied ones, new to a canvas that hasn't them.
TEST_F(CompositesUiTest, PastingFollowsTheLastClick) {
    const int id = composite(2, QStringLiteral("Walk"));
    click(list()->viewport(), row("Walk"));
    EXPECT_TRUE(key(list(), Qt::Key_C, Qt::ControlModifier));
    EXPECT_TRUE(key(list(), Qt::Key_V, Qt::ControlModifier));
    settle();
    EXPECT_EQ(namesOf(list()->shown()), QStringList({"Walk", "Walk copy"}));
    EXPECT_EQ(namesOf(popup()->chosen()), QStringList({"Walk copy"}));
    click(strip(), strip()->cellRect(0, 0).center());
    EXPECT_TRUE(key(strip(), Qt::Key_V, Qt::ControlModifier));
    settle();
    ASSERT_EQ(doc->animation().track()->frameCount(), 2);
    EXPECT_EQ(block(0, 1).composite, id);
    EXPECT_EQ(doc->animation().composites.size(), 2U);

    window->newDocument();
    settle();
    doc = window->tabs()->currentDocument();
    window->animation()->setTimelineShown(true);
    settle();
    click(strip(), strip()->cellRect(0, 0).center());
    EXPECT_TRUE(key(strip(), Qt::Key_V, Qt::ControlModifier));
    settle();
    ASSERT_EQ(doc->animation().composites.size(), 1U);
    EXPECT_EQ(doc->animation().composites.front()->name, QStringLiteral("Walk"));
    EXPECT_EQ(block(0, 1).composite, doc->animation().composites.front()->id);
}

// Pasted into the popup of a canvas that is no animation yet, then dragged onto its one lane and below it.
TEST_F(CompositesUiTest, PastingIntoAnotherCanvas) {
    composite(2, QStringLiteral("Walk"));
    click(list()->viewport(), row("Walk"));
    EXPECT_TRUE(key(list(), Qt::Key_C, Qt::ControlModifier));
    window->newDocument();
    settle();
    doc = window->tabs()->currentDocument();
    window->animation()->setTimelineShown(true);
    settle();
    EXPECT_TRUE(list()->shown().empty());
    button("compositePaste")->click();
    settle();
    EXPECT_EQ(namesOf(list()->shown()), QStringList({"Walk"}));
    const QRect cell = strip()->cellRect(0, 0);
    drag(row("Walk"), strip(), QPoint(cell.right() + strip()->beatWidth(), cell.center().y()));
    ASSERT_EQ(doc->animation().trackCount(), 1);
    EXPECT_EQ(doc->animation().tracks.front().frameCount(), 2);
}

// The frames chosen stay chosen for + while the popup is clicked, and its keys never reach them.
TEST_F(CompositesUiTest, ThePopupKeepsFramesChosen) {
    const int id = composite(2, QStringLiteral("Walk"));
    more(id, {QStringLiteral("Rain")});
    ASSERT_TRUE(doc->newFrame());
    ASSERT_TRUE(doc->newFrame());
    settle();
    popup();
    click(strip(), strip()->cellRect(0, 1).center());
    click(strip(), strip()->cellRect(0, 2).center(), Qt::ShiftModifier);
    click(list()->viewport(), row("Rain"));
    click(list()->viewport(), row("Rain"));
    EXPECT_TRUE(key(list(), Qt::Key_Delete));
    settle();
    EXPECT_EQ(doc->animation().track()->frameCount(), 3) << "Delete was the popup's";
    EXPECT_EQ(namesOf(list()->shown()), QStringList({"Walk"}));
    ASSERT_TRUE(button("compositeMake")->isEnabled());
    button("compositeMake")->click();
    settle();
    EXPECT_EQ(doc->animation().composites.size(), 2U);
    EXPECT_EQ(doc->animation().track()->frameCount(), 2);
}

TEST_F(CompositesUiTest, OpeningFromThePopupClosesIt) {
    const int id = composite(3, QStringLiteral("Walk"));
    CompositesPopup* p = popup();
    doubleClick(list()->viewport(), row("Walk"));
    settle();
    EXPECT_EQ(doc->openCompositeId(), id);
    EXPECT_FALSE(p->isVisible());
    // The open one's row still says what it holds.
    popup();
    waitFor([] { return false; }, 1500);  // the thumbnails, for the picture
    EXPECT_EQ(p->list()->shown(), std::vector<int>{id});
    EXPECT_TRUE(test::saveScreenshot(window->grab(), QStringLiteral("composites_open")));
}

TEST_F(CompositesUiTest, TheRowsHaveAMenu) {
    const int id = composite(2, QStringLiteral("Walk"));
    more(id, {QStringLiteral("Rain")});
    const QStringList all{"Open Composite", "Rename …", "-", "Copy", "Paste", "Duplicate", "-", "Delete"};
    const QPoint on = row("Walk");
    QWidget* v = list()->viewport();  // before the menu's timer: asking for the popup lets events through
    withMenu(
        "compositeMenu", [&] { rightClick(v, on); },
        [&](QMenu* menu) {
            EXPECT_EQ(textsOf(menu), all);
            EXPECT_TRUE(menu->actions().front()->isEnabled());
            pick(menu, QStringLiteral("Duplicate"));
        });
    EXPECT_EQ(namesOf(list()->shown()), QStringList({"Rain", "Walk", "Walk copy"}));
    EXPECT_TRUE(popup()->isVisible());
    list()->setFocus();
    EXPECT_TRUE(key(list(), Qt::Key_A, Qt::ControlModifier));
    withMenu(
        "compositeMenu", [&] { rightClick(v, on); },
        [&](QMenu* menu) { EXPECT_FALSE(menu->actions().front()->isEnabled()) << "one is opened at a time"; });
}

// ---- Pictures for review ----

TEST_F(CompositesUiTest, Screenshots) {
    const int id = composite(8, QStringLiteral("Walk"));
    more(id, {QStringLiteral("Blink"), QStringLiteral("Rain"), QStringLiteral("Run"), QStringLiteral("Clouds"), QStringLiteral("Idle"),
              QStringLiteral("Grass"), QStringLiteral("Cape")});
    ASSERT_TRUE(doc->setFrameHold(0, 20));
    ASSERT_TRUE(doc->placeComposite(called("Rain"), -1, 0));
    ASSERT_TRUE(doc->placeComposite(called("Rain"), 0, 1));
    strip()->setBeatWidth(test::px(24));  // the mock's: the whole block with its repeats in view
    settle();
    popup();
    waitFor([] { return false; }, 1500);  // the thumbnails
    click(list()->viewport(), row("Clouds"));
    EXPECT_TRUE(test::saveScreenshot(window->grab(), QStringLiteral("composites_timeline")));
    QWidget* v = list()->viewport();
    const QRect cell = strip()->cellRect(1, 0);
    mouse(v, QEvent::MouseButtonPress, row("Clouds"));
    mouse(v, QEvent::MouseMove, row("Clouds") + QPoint(test::px(20), 0));
    mouse(v, QEvent::MouseMove, v->mapFromGlobal(strip()->mapToGlobal(QPoint(cell.left() + test::px(120), cell.center().y()))));
    EXPECT_TRUE(test::saveScreenshot(window->grab(), QStringLiteral("composites_dragging")));
    mouse(v, QEvent::MouseButtonRelease, QPoint(-test::px(900), 0));
}
