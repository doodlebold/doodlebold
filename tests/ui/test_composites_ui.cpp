// Composites in the interface: the blocks in the timeline, their menus and dialog, the Composites popup, drawing on a block, and
// exports while a composite is open.
#include "CanvasFrames.h"
#include "ScreenshotSupport.h"

#include "core/animation/Composites.h"
#include "core/document/Document.h"
#include "core/io/DoodleFormat.h"
#include "core/options/AppOptions.h"
#include "core/raster/TiledImage.h"
#include "ui/BulkChangeDialog.h"
#include "ui/CanvasView.h"
#include "ui/DocumentTabs.h"
#include "ui/DoodleboldStyle.h"
#include "ui/FileController.h"
#include "ui/MainWindow.h"
#include "ui/PanelCard.h"
#include "ui/Toast.h"
#include "ui/ValueBar.h"
#include "ui/animation/AnimationController.h"
#include "ui/animation/CompositeInk.h"
#include "ui/animation/CompositeList.h"
#include "ui/animation/CompositePill.h"
#include "ui/animation/CompositesPopup.h"
#include "ui/animation/FrameStrip.h"
#include "ui/animation/TimelinePanel.h"
#include "ui/animation/TrackHeaders.h"
#include "ui/animation/TrackLabels.h"
#include "ui/panels/LayerPanel.h"
#include "ui/panels/LayerTreeModel.h"

#include <QAction>
#include <QApplication>
#include <QElapsedTimer>
#include <QContextMenuEvent>
#include <QKeyEvent>
#include <QColorDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSpinBox>
#include <QStandardPaths>
#include <QStatusBar>
#include <QSet>
#include <QMdiSubWindow>
#include <QTabletEvent>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolButton>
#include <QTreeView>
#include <QUndoStack>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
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

// How often a widget is asked to paint itself.
class PaintCounter : public QObject {
public:
    explicit PaintCounter(QWidget* watched) { watched->installEventFilter(this); }
    int count() const { return m_count; }

protected:
    bool eventFilter(QObject*, QEvent* event) override {
        m_count += event->type() == QEvent::Paint;
        return false;
    }

private:
    int m_count = 0;
};

// The colour a widget shows at `pos`.
QColor at(QWidget* w, const QPoint& pos) {
    return w->grab(QRect(pos, QSize(1, 1))).toImage().pixelColor(0, 0);
}

bool shows(const QImage& picture, const QColor& colour) {
    for (int y = 0; y < picture.height(); ++y)
        for (int x = 0; x < picture.width(); ++x)
            if (picture.pixelColor(x, y).rgb() == colour.rgb())
                return true;
    return false;
}

// Whether what is drawn on `ground` is lighter than it, by what differs from it most: small text has no pixel of its whole colour.
bool isLightOn(const QImage& picture, const QColor& ground) {
    int most = 0;
    for (int y = 0; y < picture.height(); ++y)
        for (int x = 0; x < picture.width(); ++x)
            if (const int by = qGray(picture.pixel(x, y)) - qGray(ground.rgb()); std::abs(by) > std::abs(most))
                most = by;
    EXPECT_GT(std::abs(most), 20) << "nothing is drawn on it";
    return most > 0;
}

// WCAG's contrast of two colours.
double contrast(const QColor& a, const QColor& b) {
    const auto light = [](const QColor& c) {
        const auto linear = [](double v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); };
        return 0.2126 * linear(c.redF()) + 0.7152 * linear(c.greenF()) + 0.0722 * linear(c.blueF());
    };
    const double la = light(a), lb = light(b);
    return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

class CompositesUiTest : public testing::Test {
protected:
    void SetUp() override {
        QStandardPaths::setTestModeEnabled(true);
        test::applyTheme();
        AppOptions::settings().clear();
        animation_ops::pickNewLabelsWith([](int) { return 0; });  // Red first, then Yellow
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
    void TearDown() override { animation_ops::pickNewLabelsWith(nullptr); }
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
    // Rows are dragged: the cursor is the drag's.
    bool dragsRows() { return list()->isDragging() && list()->viewport()->cursor().shape() == Qt::BitmapCursor; }
    CompositePill* pill() { return window->tabs()->compositePillOf(doc); }
    TrackHeaders* headers() { return window->findChild<TrackHeaders*>(QStringLiteral("trackHeaders")); }
    void pressOn(QWidget* w) {
        click(w, w->rect().center());
        settle();
    }
    // A wobbly circle in the canvas's middle, without the pen-up; returns where it ends.
    QPointF drawCircle(CanvasView* canvas) {
        constexpr int kSteps = 90;
        const double radius = std::min(canvas->width(), canvas->height()) / 4.0;
        QPointF at;
        for (int i = 0; i <= kSteps; ++i) {
            const double t = double(i) / kSteps, a = t * 2.0 * M_PI - M_PI / 2.0, out = radius * (1.0 + 0.008 * std::sin(t * 23.0));
            at = QPointF(canvas->rect().center()) + QPointF(out * std::cos(a), out * std::sin(a));
            mouse(canvas, i == 0 ? QEvent::MouseButtonPress : QEvent::MouseMove, at.toPoint());
        }
        return at;
    }
    // A short stroke from `from` in `area`, sent to the widget there, as Qt does.
    void stroke(QWidget* area, const QPoint& from, bool pen) {
        QWidget* under = area->childAt(from);
        const QPoint start = under->mapFrom(area, from);
        const auto send = [&](QEvent::Type penType, QEvent::Type mouseType, const QPoint& pos) {
            const bool up = penType == QEvent::TabletRelease;
            QTabletEvent e(penType, QPointingDevice::primaryPointingDevice(), QPointF(pos), under->mapToGlobal(QPointF(pos)),
                           up ? 0.0 : 0.7, 0.0, 0.0, 0.0, 0.0, 0.0, Qt::NoModifier, Qt::LeftButton, up ? Qt::NoButton : Qt::LeftButton);
            if (pen)
                QCoreApplication::sendEvent(under, &e);
            if (!pen || !e.isAccepted())  // a pen press nobody takes comes again as the mouse's
                mouse(under, mouseType, pos);
        };
        send(QEvent::TabletPress, QEvent::MouseButtonPress, start);
        for (int i = 1; i <= 10; ++i)
            send(QEvent::TabletMove, QEvent::MouseMove, start + QPoint(i, 0));
        send(QEvent::TabletRelease, QEvent::MouseButtonRelease, start + QPoint(10, 0));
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
    // An item of a menu's Colour menu, which opens beside it.
    static void pickColour(QMenu* menu, const QString& text) {
        auto* colours = menu->findChild<QMenu*>();
        ASSERT_TRUE(colours);
        menu->setActiveAction(colours->menuAction());
        QKeyEvent right(QEvent::KeyPress, Qt::Key_Right, Qt::NoModifier);
        QCoreApplication::sendEvent(menu, &right);
        ASSERT_TRUE(colours->isVisible());
        pick(colours, text);
    }
    static QStringList coloursOf(QMenu* menu) { return textsOf(menu->findChild<QMenu*>()); }
    // The colour picker that opens within `open`, given to `use`, which closes it.
    void withPicker(const std::function<void()>& open, const std::function<void(QColorDialog*)>& use) {
        bool seen = false;
        QTimer waits;
        waits.setInterval(0);
        QObject::connect(&waits, &QTimer::timeout, [&] {
            auto* picker = qobject_cast<QColorDialog*>(QApplication::activeModalWidget());
            if (!picker || seen)
                return;
            seen = true;
            use(picker);
        });
        waits.start();
        open();
        EXPECT_TRUE(seen);
        settle();
    }
    // The dialog that asks before used ones are deleted, opened within `open` and closed by `use`.
    void withDeleteDialog(const std::function<void()>& open, const std::function<void(DeleteCompositesDialog*)>& use) {
        bool seen = false;
        QTimer waits;
        waits.setInterval(0);
        QObject::connect(&waits, &QTimer::timeout, [&] {
            auto* dialog = qobject_cast<DeleteCompositesDialog*>(QApplication::activeModalWidget());
            if (!dialog || seen)
                return;
            seen = true;
            use(dialog);
        });
        waits.start();
        open();
        EXPECT_TRUE(seen);
        settle();
    }
    static QStringList rowsOf(const DeleteCompositesDialog* dialog) {
        const auto tracks = dialog->findChildren<QLabel*>(QStringLiteral("compositeUseTrack"));
        const auto times = dialog->findChildren<QLabel*>(QStringLiteral("compositeUseTimes"));
        QStringList out;
        for (int i = 0; i < std::min(tracks.size(), times.size()); ++i)
            out << tracks[i]->text() + QStringLiteral(": ") + times[i]->text();
        return out;
    }
    static QStringList wordsOf(const DeleteCompositesDialog* dialog) {
        QStringList out;
        for (const QLabel* l : dialog->findChildren<QLabel*>())
            out << l->text();
        return out;
    }
    const Composite& of(int id) const { return *doc->animation().composite(id); }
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
}

// The frames chosen, from their own menu; a block among them, or an open composite, greys it.
TEST_F(CompositesUiTest, TheFrameMenuMakesOne) {
    const QString create = QStringLiteral("To Composite");
    const auto offered = [&](QMenu* menu) {
        return std::ranges::any_of(menu->actions(), [&](const QAction* a) { return a->text() == create && a->isEnabled(); });
    };
    frames(4);
    strip()->selectFrames({1, 2});
    withMenu(
        "frameMenu", [&] { rightClick(strip(), strip()->cellRect(0, 1).center()); },
        [&](QMenu* menu) {
            EXPECT_EQ(textsOf(menu),
                      QStringList({"Duplicate Frame", "Hold …", "Hold Always", "Clear Frame", "-", create, "-", "Delete Frame"}));
            EXPECT_TRUE(offered(menu));
            pick(menu, create);
        });
    ASSERT_EQ(doc->animation().composites.size(), 1U);
    EXPECT_EQ(block(0, 1).composite, doc->animation().composites.front()->id);
    EXPECT_EQ(doc->undoStack()->undoText(), create);
    EXPECT_EQ(panel()->action(QStringLiteral("timelineMakeComposite"))->text(), create);
    strip()->selectFrames({0, 1});
    settle();
    const auto greyed = [&](QMenu* menu) { EXPECT_FALSE(offered(menu)); };
    withMenu("frameMenu", [&] { rightClick(strip(), strip()->cellRect(0, 0).center()); }, greyed);
    ASSERT_TRUE(doc->openComposite(block(0, 1).composite, 0));
    settle();
    withMenu("frameMenu", [&] { rightClick(strip(), strip()->cellRect(0, 0).center()); }, greyed);
}

// One frame, several, and several across tracks, from the frames' own menu and from the bar's.
TEST_F(CompositesUiTest, ToCompositeTakesAnyFrames) {
    frames(3);
    ASSERT_TRUE(doc->addTrack());
    ASSERT_TRUE(doc->newFrame());
    settle();
    using Cells = std::vector<FrameStrip::Cell>;
    const std::vector<Cells> choices{{{0, 1}}, {{0, 0}, {0, 1}}, {{0, 0}, {0, 1}, {1, 0}}};
    for (const bool own : {true, false})
        for (const Cells& cells : choices) {
            click(strip(), strip()->cellRect(cells.front().track, cells.front().frame).center());
            for (std::size_t i = 1; i < cells.size(); ++i)
                click(strip(), strip()->cellRect(cells[i].track, cells[i].frame).center(), Qt::ControlModifier);
            settle();
            ASSERT_EQ(strip()->selectedCells().size(), cells.size());
            if (own) {
                const QPoint on = strip()->cellRect(cells.front().track, cells.front().frame).center();
                withMenu("frameMenu", [&] { rightClick(strip(), on); }, [&](QMenu* menu) { pick(menu, QStringLiteral("To Composite")); });
            } else {
                panel()->action(QStringLiteral("timelineMakeComposite"))->trigger();
                settle();
            }
            ASSERT_EQ(doc->animation().composites.size(), 1U) << cells.size();
            const Composite& made = *doc->animation().composites.front();
            EXPECT_EQ(made.tracks.size(), cells.back().track + 1U);
            EXPECT_EQ(block(0, cells.front().frame).composite, made.id) << "in the frames' place";
            EXPECT_EQ(doc->undoStack()->undoText(), QStringLiteral("To Composite"));
            ASSERT_TRUE(doc->undo());
            settle();
        }
}

// Deleting all that a track holds, a block among it, leaves one empty frame; the composite stays in the list. Every way there is.
TEST_F(CompositesUiTest, DeletingTheLastBlockWorks) {
    const int id = composite(3, QStringLiteral("Walk"));
    const auto choose = [&] {
        click(strip(), strip()->cellRect(0, 0).center());
        settle();
    };
    const auto expectEmptied = [&](const char* how) {
        settle();
        EXPECT_EQ(doc->animation().tracks[0].frameCount(), 1) << how;
        EXPECT_FALSE(block().isBlock()) << how;
        EXPECT_FALSE(animation_ops::frameHasDrawing(doc->state(), 0, 0)) << how;
        EXPECT_TRUE(doc->animation().composite(id)) << how;
        EXPECT_TRUE(toasts().isEmpty()) << how << ": " << toasts().join(QLatin1Char('|')).toStdString();
        ASSERT_TRUE(doc->undo()) << how;
        settle();
        EXPECT_EQ(block().composite, id) << how << ", undone in one step";
    };
    choose();
    withMenu(
        "blockMenu", [&] { rightClick(strip(), strip()->cellRect(0, 0).center()); },
        [&](QMenu* menu) {
            EXPECT_TRUE(menu->actions().last()->isEnabled());
            pick(menu, QStringLiteral("Delete"));
        });
    expectEmptied("the block's menu");
    choose();
    EXPECT_TRUE(key(strip(), Qt::Key_Delete));
    expectEmptied("the Delete key");
    for (const char* name : {"canvas.deleteFrame", "edit.cut"}) {
        choose();
        QAction* command = window->command(QLatin1String(name));
        EXPECT_TRUE(command->isEnabled()) << name;
        command->trigger();
        expectEmptied(name);
    }
    choose();
    QAction* bar = panel()->action(QStringLiteral("timelineDelete"));
    EXPECT_TRUE(bar->isEnabled());
    bar->trigger();
    expectEmptied("the bar's Frame menu");
}

// A block and a frame that are all of one track, and all of another's blocks: one step. Of a track with frames alone: not all of them.
TEST_F(CompositesUiTest, DeletingAcrossTracksLeavesOne) {
    const int id = composite(2, QStringLiteral("Walk"));
    ASSERT_TRUE(doc->newFrame());
    ASSERT_TRUE(doc->addTrack());
    ASSERT_TRUE(doc->placeComposite(id, 1, 0));
    ASSERT_TRUE(doc->placeComposite(id, 1, 0));
    ASSERT_TRUE(doc->deleteFrames({2}));
    ASSERT_TRUE(doc->addTrack());
    settle();
    const auto choose = [this](const std::vector<FrameStrip::Cell>& cells) {
        click(strip(), strip()->cellRect(cells.front().track, cells.front().frame).center());
        for (std::size_t i = 1; i < cells.size(); ++i)
            click(strip(), strip()->cellRect(cells[i].track, cells[i].frame).center(), Qt::ControlModifier);
        settle();
    };
    QAction* bar = panel()->action(QStringLiteral("timelineDelete"));
    const auto counts = [this] {
        std::vector<int> out;
        for (const AnimationTrack& t : doc->animation().tracks)
            out.push_back(t.frameCount());
        return out;
    };
    const std::vector<int> before = counts();
    ASSERT_EQ(before, (std::vector<int>{2, 2, 1}));
    choose({{0, 0}, {0, 1}, {1, 0}, {1, 1}});
    const int step = doc->undoStack()->index();
    for (const bool pressed : {true, false}) {
        EXPECT_TRUE(bar->isEnabled());
        if (pressed)
            EXPECT_TRUE(key(strip(), Qt::Key_Delete));
        else
            bar->trigger();
        settle();
        EXPECT_EQ(counts(), (std::vector<int>{1, 1, 1})) << pressed;
        EXPECT_FALSE(block(0, 0).isBlock()) << pressed;
        EXPECT_FALSE(block(1, 0).isBlock()) << pressed;
        EXPECT_EQ(doc->undoStack()->index(), step + 1);
        ASSERT_TRUE(doc->undo());
        settle();
        EXPECT_EQ(counts(), before);
        choose({{0, 0}, {0, 1}, {1, 0}, {1, 1}});
    }
    choose({{0, 0}, {0, 1}, {2, 0}});
    EXPECT_FALSE(bar->isEnabled()) << "the third track has frames alone";
    window->animation()->deleteFrames();
    settle();
    EXPECT_EQ(counts(), before);
    EXPECT_EQ(toasts(), QStringList{QStringLiteral("An animation keeps at least one frame.")});
}

TEST_F(CompositesUiTest, ABlockHasItsOwnMenu) {
    const int id = composite(3, QStringLiteral("Walk"));
    const QPoint on = strip()->cellRect(0, 0).center();
    withMenu(
        "blockMenu", [&] { rightClick(strip(), on); },
        [&](QMenu* menu) {
            EXPECT_EQ(textsOf(menu), QStringList({"Open Composite", "Repeat …", "Break Apart", "Rename …", "Colour", "-", "Delete"}));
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
    // px more under 100 % UI size: the buttons' texts, rounded up, are wider there than their share, with none open too.
    const int rounded = test::px(100) < 100 ? 25 : 0;
    const int id = composite(2, QStringLiteral("A name far too long for a bar as narrow as this one can be"));
    TimelinePanel panel;
    panel.setDocument(doc);
    panel.show();
    for (const bool open : {false, true}) {
        if (open) {
            ASSERT_TRUE(doc->openComposite(id));
        }
        QStringList wrong;
        for (int width = test::px(kLeastWhole) + rounded; width <= test::px(900); width += test::px(10)) {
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
    EXPECT_FALSE(dragsRows()) << "no row is dragged";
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
            ASSERT_TRUE(dragsRows());
        }
        undoCopy();
        const int steps = doc->undoStack()->index();
        mouse(v, QEvent::MouseMove, end);
        EXPECT_FALSE(dragsRows()) << begun;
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
    EXPECT_TRUE(dragsRows()) << "a plain press drags the row";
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
    EXPECT_FALSE(dragsRows());
}

namespace {

QString dropLook(const QToolButton* b) {
    return b->property("drop").toString();
}

// Each channel within `within` of the other colour's.
bool nearly(const QColor& a, const QColor& b, int within) {
    return std::abs(a.red() - b.red()) <= within && std::abs(a.green() - b.green()) <= within && std::abs(a.blue() - b.blue()) <= within;
}

// The pen as the app gets it: its tablet events go to the window, which finds the widget under it, and the mouse events made from them
// follow, with the pen as their device: at once, by Qt, or `lag` events behind, by the platform (as in test_layer_panel.cpp).
struct ListPen {
    QWidget* onto;
    int lag = 0;
    QPointingDevice stylus{QStringLiteral("composites test pen"),
                           3,
                           QInputDevice::DeviceType::Stylus,
                           QPointingDevice::PointerType::Pen,
                           QInputDevice::Capability::Position | QInputDevice::Capability::Pressure,
                           1,
                           3};
    std::vector<std::pair<QEvent::Type, QPoint>> waiting = {};

    void mouse(QEvent::Type type, const QPoint& at, bool down) {
        const QPointF local = onto->mapTo(onto->window(), QPointF(at));
        QMouseEvent e(type, local, local, onto->mapToGlobal(QPointF(at)), type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                      down ? Qt::LeftButton : Qt::NoButton, Qt::NoModifier, Qt::MouseEventSynthesizedByQt, &stylus);
        QCoreApplication::sendEvent(onto->window()->windowHandle(), &e);
    }
    void tablet(QEvent::Type type, const QPoint& at, bool down) {
        const QPointF local = onto->mapTo(onto->window(), QPointF(at));
        QTabletEvent e(type, &stylus, local, onto->mapToGlobal(QPointF(at)), down ? 0.6 : 0.0, 0, 0, 0, 0, 0, Qt::NoModifier,
                       type == QEvent::TabletMove ? Qt::NoButton : Qt::LeftButton, down ? Qt::LeftButton : Qt::NoButton);
        QCoreApplication::sendEvent(onto->window()->windowHandle(), &e);
    }
    void send(QEvent::Type type, const QPoint& at) {
        tablet(type, at, type != QEvent::TabletRelease);
        waiting.emplace_back(type == QEvent::TabletPress     ? QEvent::MouseButtonPress
                             : type == QEvent::TabletRelease ? QEvent::MouseButtonRelease
                                                             : QEvent::MouseMove,
                             at);
        while (static_cast<int>(waiting.size()) > lag)
            next();
    }
    void next() {
        const auto [type, at] = waiting.front();
        waiting.erase(waiting.begin());
        mouse(type, at, type != QEvent::MouseButtonRelease);
    }
    void finish() {
        while (!waiting.empty())
            next();
    }
};

}

// The popup's rows dragged onto its buttons, with the mouse and with the pen.
class CompositeDragTest : public CompositesUiTest {
protected:
    static constexpr int kSteps = 8;  // of a move

    void SetUp() override {
        CompositesUiTest::SetUp();
        const int walk = composite(2, QStringLiteral("Walk"));
        more(walk, {QStringLiteral("Blink"), QStringLiteral("Clouds"), QStringLiteral("Rain")});
        popup();
        pen = std::make_unique<ListPen>(list()->viewport());
        pen->lag = 0;
    }
    QPoint in(QWidget* w, const QPoint& at) { return list()->viewport()->mapFromGlobal(w->mapToGlobal(at)); }
    QPoint on(const char* name) { return in(button(name), button(name)->rect().center()); }
    QPoint away() { return in(window->tabs()->currentCanvas(), QPoint(5, 5)); }
    // On the timeline's track, past its last frame.
    QPoint onTrack() {
        const QRect last = strip()->cellRect(0, doc->animation().tracks.front().frameCount() - 1);
        return in(strip(), QPoint(last.right() + strip()->beatWidth(), last.center().y()));
    }
    void choose(const QStringList& names) {
        std::vector<int> ids;
        for (const QString& name : names)
            ids.push_back(called(name));
        list()->choose(ids);
        settle();
    }
    void press(const QPoint& at) { withPen ? pen->send(QEvent::TabletPress, at) : mouse(list()->viewport(), QEvent::MouseButtonPress, at); }
    void move(const QPoint& from, const QPoint& to) {
        for (int i = 1; i <= kSteps; ++i) {
            const QPoint at = from + (to - from) * i / kSteps;
            withPen ? pen->send(QEvent::TabletMove, at) : mouse(list()->viewport(), QEvent::MouseMove, at);
        }
    }
    void release(const QPoint& at) {
        withPen ? pen->send(QEvent::TabletRelease, at) : mouse(list()->viewport(), QEvent::MouseButtonRelease, at);
        pen->finish();
        settle();
    }
    // Pressed on the row and moved to `to`, not let go.
    void hold(const QString& name, const QPoint& to) {
        press(row(name));
        move(row(name), to);
    }
    void dropOn(const QString& name, const QPoint& to) {
        hold(name, to);
        release(to);
    }
    int steps() const { return doc->undoStack()->index(); }
    QStringList names() const { return namesOf(CompositeList::alphabetical(*doc)); }
    // A grab leaves the cursor out: drawn in with its hot spot at `at`.
    bool save(const QPoint& at, const QString& name) {
        QPixmap picture = window->grab();
        const QCursor cursor = list()->viewport()->cursor();
        QPainter(&picture).drawPixmap(list()->viewport()->mapTo(window.get(), at) - cursor.hotSpot(), cursor.pixmap());
        return test::saveScreenshot(picture, name);
    }
    // Both ways of dragging, each named in a failure.
    void eachWay(const std::function<void()>& test) {
        for (const bool way : {false, true}) {
            SCOPED_TRACE(way ? "pen" : "mouse");
            withPen = way;
            test();
        }
    }

    bool withPen = false;
    std::unique_ptr<ListPen> pen;
};

// Dropped on a button, the composite dragged has done to it what a click would, though another was chosen before.
TEST_F(CompositeDragTest, ButtonsTakeOneDragged) {
    eachWay([&] {
        const QStringList before = names();
        const int undone = steps();
        choose({QStringLiteral("Walk")});
        dropOn(QStringLiteral("Clouds"), on("compositeCopy"));
        EXPECT_EQ(steps(), undone);
        ASSERT_TRUE(button("compositePaste")->isEnabled()) << "copied";
        button("compositePaste")->click();
        EXPECT_EQ(names().size(), before.size() + 1);
        EXPECT_TRUE(namesOf(popup()->chosen()).front().startsWith(QStringLiteral("Clouds")));
        doc->undoStack()->undo();

        dropOn(QStringLiteral("Clouds"), on("compositeDuplicate"));
        EXPECT_EQ(steps(), undone + 1);
        EXPECT_EQ(names().size(), before.size() + 1);
        doc->undoStack()->undo();

        dropOn(QStringLiteral("Clouds"), on("compositeDelete"));
        EXPECT_EQ(steps(), undone + 1);
        EXPECT_EQ(names(), QStringList({"Blink", "Rain", "Walk"}));
        doc->undoStack()->undo();
        EXPECT_EQ(names(), before);

        dropOn(QStringLiteral("Clouds"), on("compositeOpen"));
        EXPECT_EQ(doc->animation().openComposite(), called("Clouds"));
        EXPECT_TRUE(doc->closeComposite());
        settle();
        while (steps() > undone)
            doc->undoStack()->undo();
        settle();
    });
}

// Several go together, each as one undo step; Open takes one only.
TEST_F(CompositeDragTest, ButtonsTakeSeveralDragged) {
    eachWay([&] {
        const QStringList several{QStringLiteral("Clouds"), QStringLiteral("Rain")};
        const QStringList before = names();
        const int undone = steps();
        choose(several);
        dropOn(QStringLiteral("Rain"), on("compositeCopy"));
        button("compositePaste")->click();
        EXPECT_EQ(names().size(), before.size() + 2);
        doc->undoStack()->undo();

        choose(several);
        dropOn(QStringLiteral("Rain"), on("compositeDuplicate"));
        EXPECT_EQ(steps(), undone + 1);
        EXPECT_EQ(names().size(), before.size() + 2);
        doc->undoStack()->undo();

        choose(several);
        hold(QStringLiteral("Rain"), on("compositeOpen"));
        EXPECT_EQ(dropLook(button("compositeOpen")), QString());
        EXPECT_FALSE(button("compositeOpen")->isEnabled());
        release(on("compositeOpen"));
        EXPECT_EQ(doc->animation().openComposite(), 0);
        EXPECT_EQ(steps(), undone);

        dropOn(QStringLiteral("Rain"), on("compositeDelete"));
        EXPECT_EQ(names(), QStringList({"Blink", "Walk"}));
        EXPECT_EQ(steps(), undone + 1);
        doc->undoStack()->undo();
        settle();
    });
}

// One in use is asked about first, the drag over by then: its cursor and looks are gone while the dialog is open.
TEST_F(CompositeDragTest, DroppedOnDeleteAsks) {
    const int before = steps();
    for (const bool agreed : {false, true}) {
        hold(QStringLiteral("Walk"), on("compositeDelete"));
        const auto letGo = [this] { release(on("compositeDelete")); };
        withDeleteDialog(letGo, [&](DeleteCompositesDialog* dialog) {
            EXPECT_FALSE(list()->isDragging());
            EXPECT_EQ(list()->viewport()->cursor().shape(), Qt::ArrowCursor);
            EXPECT_EQ(dropLook(button("compositeDelete")), QString());
            EXPECT_TRUE(button("compositeNew")->isEnabled());
            agreed ? dialog->accept() : dialog->reject();
        });
        EXPECT_EQ(names().contains(QStringLiteral("Walk")), !agreed);
        EXPECT_EQ(steps(), before + (agreed ? 1 : 0));
    }
}

// The plus icon and Paste take nothing and are greyed meanwhile; after it Paste is as it was, on or off.
TEST_F(CompositeDragTest, PlusAndPasteTakeNoDrop) {
    for (const bool copied : {false, true}) {
        SCOPED_TRACE(copied ? "with one copied" : "with none copied");
        if (copied) {
            choose({QStringLiteral("Rain")});
            button("compositeCopy")->click();
        }
        const int before = steps();
        for (const QStringList& chosen :
             {QStringList{QStringLiteral("Clouds")}, QStringList{QStringLiteral("Clouds"), QStringLiteral("Rain")}})
            for (const char* name : {"compositeNew", "compositePaste"}) {
                choose(chosen);
                hold(QStringLiteral("Clouds"), on(name));
                EXPECT_FALSE(button("compositeNew")->isEnabled());
                EXPECT_FALSE(button("compositePaste")->isEnabled());
                EXPECT_EQ(dropLook(button(name)), QString());
                release(on(name));
                EXPECT_EQ(steps(), before) << name;
                EXPECT_TRUE(button("compositeNew")->isEnabled());
                EXPECT_EQ(button("compositePaste")->isEnabled(), copied);
            }
    }
}

// The buttons that take the drop are outlined, the one under the pointer filled with the accent, as the Layers panel's. Nothing follows
// the pointer but the cursor.
TEST_F(CompositeDragTest, DragShowsOnTheButtons) {
    // Just inside the button's top-left corner, clear of its icon.
    const auto fillOf = [&](const char* name) {
        const QPoint corner = button(name)->mapTo(popup(), QPoint(test::px(4), test::px(4)));
        return popup()->grab().toImage().pixelColor(corner * popup()->devicePixelRatioF());
    };
    const QColor accent = Theme::color(Theme::Token::Accent);
    const char* const takes[] = {"compositeOpen", "compositeCopy", "compositeDuplicate", "compositeDelete"};
    const auto labels = [&] { return window->findChildren<QLabel*>(QString(), Qt::FindDirectChildrenOnly).size(); };
    const auto before = labels();
    hold(QStringLiteral("Clouds"), away());
    EXPECT_EQ(labels(), before) << "no name follows the pointer";
    for (const char* name : takes) {
        EXPECT_EQ(dropLook(button(name)), QStringLiteral("ready")) << name;
        EXPECT_NE(fillOf(name), accent) << name;
    }
    QPoint from = away();
    for (const char* name : takes) {
        move(from, on(name));
        from = on(name);
        for (const char* other : takes) {
            EXPECT_EQ(dropLook(button(other)), other == name ? QStringLiteral("over") : QStringLiteral("ready")) << name << other;
            EXPECT_EQ(fillOf(other) == accent, other == name) << name << other;
        }
    }
    waitFor([] { return false; }, 1000);  // the thumbnails, for the picture
    EXPECT_TRUE(save(from, QStringLiteral("composites_drag_onto_button")));
    move(from, onTrack());
    EXPECT_EQ(dropLook(button("compositeDelete")), QStringLiteral("ready"));
    EXPECT_TRUE(save(onTrack(), QStringLiteral("composites_drag_over_timeline")));
    release(away());
    for (const char* name : takes)
        EXPECT_EQ(dropLook(button(name)), QString()) << name;
}

// The dragged rows stay in their places, chosen, at half strength over the popup; the others are as they were, none looking hovered.
TEST_F(CompositeDragTest, DraggedRowsHalfStrength) {
    constexpr int kRounding = 2;  // of 255: two blends' rounding
    waitFor([] { return false; }, 1000);  // the thumbnails
    choose({QStringLiteral("Clouds"), QStringLiteral("Rain")});
    const auto shot = [&](const QString& name) {
        const QPoint corner = list()->viewport()->mapTo(popup(), QPoint(0, row(name).y() - CompositeList::kRowHeight / 2));
        return popup()->grab(QRect(corner, QSize(list()->viewport()->width(), CompositeList::kRowHeight))).toImage();
    };
    std::map<QString, QImage> still;
    for (const QString& name : names())
        still[name] = shot(name);
    hold(QStringLiteral("Rain"), row(QStringLiteral("Blink")));
    const QColor ground = Theme::color(Theme::Token::Surface);
    for (const QString& name : names()) {
        const bool dragged = name == QStringLiteral("Clouds") || name == QStringLiteral("Rain");
        const QImage now = shot(name);
        int off = 0;
        for (int y = 0; y < now.height(); ++y)
            for (int x = 0; x < now.width(); ++x) {
                const QColor was = still[name].pixelColor(x, y);
                const QColor half((was.red() + ground.red()) / 2, (was.green() + ground.green()) / 2, (was.blue() + ground.blue()) / 2);
                off += !nearly(now.pixelColor(x, y), dragged ? half : was, dragged ? kRounding : 0);
            }
        EXPECT_EQ(off, 0) << name.toStdString();
    }
    EXPECT_EQ(namesOf(popup()->chosen()), QStringList({"Clouds", "Rain"}));
    release(away());
    EXPECT_EQ(shot(QStringLiteral("Rain")), still[QStringLiteral("Rain")]);
}

// The arrow with a file, the same for one and for several, over the list, the buttons and the timeline.
TEST_F(CompositeDragTest, TheCursorIsTheLayersOne) {
    const double scale = list()->viewport()->devicePixelRatioF();
    const QImage arrow = QIcon(QStringLiteral(":/icons/cursor-layer-drag.svg")).pixmap(QSize(28, 28), scale).toImage();
    for (const QStringList& chosen :
         {QStringList{QStringLiteral("Clouds")}, QStringList{QStringLiteral("Clouds"), QStringLiteral("Rain")}}) {
        choose(chosen);
        QPoint from = row(QStringLiteral("Clouds"));
        press(from);
        EXPECT_EQ(list()->viewport()->cursor().shape(), Qt::ArrowCursor) << "only pressed";
        for (const QPoint& to : {row(QStringLiteral("Walk")), on("compositeDelete"), on("compositePaste"), onTrack(), away()}) {
            move(from, to);
            from = to;
            const QCursor cursor = list()->viewport()->cursor();
            ASSERT_EQ(cursor.shape(), Qt::BitmapCursor);
            EXPECT_EQ(cursor.pixmap().toImage(), arrow);
            EXPECT_EQ(cursor.hotSpot(), QPoint(1, 1));
        }
        release(from);
        EXPECT_EQ(list()->viewport()->cursor().shape(), Qt::ArrowCursor);
    }
}

// However a drag ends, the cursor, the rows and the buttons are as before it, nothing changes, and the next drag is a drag.
TEST_F(CompositeDragTest, EveryEndPutsThePopupBack) {
    Document other(QSize(64, 64), QColor(Qt::white));
    QWidget elsewhere;
    elsewhere.show();
    window->activateWindow();
    settle();
    // Moved with nothing pressed: the pen above the tablet, or the mouse's button up.
    const auto hover = [&](const QPoint& at, bool byPen) {
        if (byPen) {
            pen->tablet(QEvent::TabletMove, at, false);
            return;
        }
        QWidget* v = list()->viewport();
        QMouseEvent e(QEvent::MouseMove, QPointF(at), v->mapToGlobal(QPointF(at)), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(v, &e);
    };
    struct End {
        const char* how;
        std::function<void()> end;
    };
    const End ends[] = {
        {"let go outside", [&] { release(away()); }},
        {"Escape", [&] { EXPECT_TRUE(key(list(), Qt::Key_Escape)); }},
        {"Escape, the keyboard in the search",
         [&] {
             auto* search = popup()->findChild<QLineEdit*>(QStringLiteral("compositeSearch"));
             search->setFocus();
             EXPECT_TRUE(key(search, Qt::Key_Escape));
         }},
        {"its release lost, then a move", [&] { hover(row(QStringLiteral("Blink")), withPen); }},
        {"its release lost, then a press", [&] { press(row(QStringLiteral("Clouds"))); }},
        {"the popup hidden", [&] { popup()->hide(); }},
        {"another window in front",
         [&] {
             ASSERT_TRUE(window->isActiveWindow());
             elsewhere.activateWindow();
             settle();
             EXPECT_FALSE(window->isActiveWindow());
             EXPECT_FALSE(list()->isDragging());
             EXPECT_EQ(list()->viewport()->cursor().shape(), Qt::ArrowCursor);
             release(on("compositeDuplicate"));  // where a drop would copy it
             window->activateWindow();
             settle();
         }},
        {"another canvas",
         [&] {
             CompositeList* l = list();
             l->setDocument(&other);
             EXPECT_EQ(l->viewport()->cursor().shape(), Qt::ArrowCursor);
             l->setDocument(doc);
         }},
    };
    eachWay([&] {
        for (const End& e : ends) {
            SCOPED_TRACE(e.how);
            const QStringList before = names();
            const int undone = steps();
            choose({QStringLiteral("Clouds")});
            hold(QStringLiteral("Clouds"), on("compositeCopy"));
            ASSERT_TRUE(dragsRows());
            if (withPen) {  // some desktops move the mouse with the pen, its button up
                hover(on("compositeCopy"), false);
                EXPECT_TRUE(dragsRows());
            }
            QWidget* v = window->animation()->compositesPopup()->list()->viewport();
            e.end();
            EXPECT_EQ(v->cursor().shape(), Qt::ArrowCursor);
            EXPECT_EQ(dropLook(button("compositeCopy")), QString());
            EXPECT_TRUE(button("compositeNew")->isEnabled());
            release(away());  // the one it had left
            EXPECT_TRUE(popup()->isVisible());
            EXPECT_FALSE(list()->isDragging());
            EXPECT_EQ(names(), before);
            EXPECT_EQ(steps(), undone);

            dropOn(QStringLiteral("Clouds"), on("compositeDuplicate"));
            EXPECT_EQ(steps(), undone + 1) << "the next drag";
            doc->undoStack()->undo();
            settle();
        }
    });
}

// The pen's mouse events made at once or late, all of them after it has left the tablet and hovers too: each drop deletes its own.
TEST_F(CompositeDragTest, APensLateEventsDrop) {
    withPen = true;
    for (const int lag : {0, 1, 3, 1000}) {
        SCOPED_TRACE(lag);
        pen->lag = lag;
        const QPoint bin = on("compositeDelete");
        hold(QStringLiteral("Clouds"), bin);
        pen->send(QEvent::TabletRelease, bin);
        pen->tablet(QEvent::TabletMove, bin, false);
        pen->finish();
        settle();
        EXPECT_EQ(names(), QStringList({"Blink", "Rain", "Walk"}));
        EXPECT_FALSE(list()->isDragging());
        doc->undoStack()->undo();
        settle();
    }
}

// In a low window the popup lies over the timeline: what is let go on it doesn't land on the track beneath.
TEST_F(CompositeDragTest, NothingLandsUnderThePopup) {
    CompositesPopup* p = popup();
    p->move(p->x(), strip()->mapTo(window.get(), QPoint(0, strip()->cellRect(0, 0).top())).y() - test::px(20));
    const int before = steps();
    const QPoint paste = on("compositePaste");
    const QWidget* lanes = strip()->parentWidget();
    ASSERT_TRUE(lanes->rect().contains(lanes->mapFromGlobal(list()->viewport()->mapToGlobal(paste))));
    dropOn(QStringLiteral("Clouds"), paste);
    EXPECT_EQ(steps(), before);
    dropOn(QStringLiteral("Clouds"), row(QStringLiteral("Blink")));
    EXPECT_EQ(steps(), before);
}

// Unused ones go at once; one in use after the dialog, with its blocks; Cancel, or Escape, leaves everything.
TEST_F(CompositesUiTest, DeletingOneInUseAsks) {
    const int walk = composite(3, QStringLiteral("Walk"));
    more(walk, {QStringLiteral("Rain"), QStringLiteral("Run")});
    ASSERT_TRUE(doc->placeComposite(walk, 0, 1));
    ASSERT_TRUE(doc->addTrack());
    ASSERT_TRUE(doc->placeComposite(walk, 1, 0));
    ASSERT_TRUE(doc->renameTrack(1, QStringLiteral("Sky")));
    settle();
    list()->setFocus();
    list()->choose({called("Rain")});
    EXPECT_TRUE(key(list(), Qt::Key_Delete));
    settle();
    EXPECT_EQ(namesOf(list()->shown()), QStringList({"Run", "Walk"}));
    EXPECT_EQ(window->statusBar()->currentMessage(), QStringLiteral("Deleted “Rain”."));

    list()->choose({walk});
    const int steps = doc->undoStack()->index();
    const auto press = [this] { (void)key(list(), Qt::Key_Delete); };
    withDeleteDialog(press, [&](DeleteCompositesDialog* dialog) {
        EXPECT_EQ(dialog->windowTitle(), QStringLiteral("Delete Composite"));
        EXPECT_EQ(rowsOf(dialog), QStringList({"Sky: 1 time", "Track 1: 2 times, nothing else on it"}));
        const QStringList words = wordsOf(dialog);
        EXPECT_TRUE(words.contains(QStringLiteral("“Walk” is used by the following tracks:")));
        EXPECT_TRUE(words.contains(QStringLiteral("Do you still want to delete this composite?")));
        EXPECT_TRUE(words.contains(QStringLiteral("It is taken out of these tracks. A track left with nothing gets an empty frame. "
                                                  "You can undo it in one step.")));
        for (const QPushButton* b : dialog->findChildren<QPushButton*>())
            EXPECT_FALSE(b->isDefault() || b->autoDefault()) << "Enter doesn't delete";
        EXPECT_TRUE(test::saveScreenshot(dialog->grab(), QStringLiteral("composites_delete_one")));
        QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier), escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QCoreApplication::sendEvent(dialog->focusWidget(), &enter);
        EXPECT_TRUE(dialog->isVisible());
        QCoreApplication::sendEvent(dialog, &escape);
    });
    EXPECT_EQ(doc->undoStack()->index(), steps);
    EXPECT_EQ(namesOf(list()->chosen()), QStringList{"Walk"});
    withDeleteDialog(
        press, [](DeleteCompositesDialog* dialog) { dialog->findChild<QPushButton*>(QStringLiteral("deleteCompositesGo"))->click(); });
    EXPECT_EQ(doc->undoStack()->index(), steps + 1);
    EXPECT_EQ(namesOf(list()->shown()), QStringList{"Run"});
    EXPECT_EQ(window->statusBar()->currentMessage(), QStringLiteral("Deleted “Walk”."));
    EXPECT_EQ(doc->animation().tracks[0].frameCount(), 1);
    EXPECT_FALSE(block(0, 0).isBlock());
    doc->undoStack()->undo();
    settle();
    EXPECT_EQ(doc->animation().tracks[0].frameCount(), 2);
}

// Several: a row for each on each track; the list scrolls and the dialog fits the screen however many there are.
TEST_F(CompositesUiTest, DeletingSeveralListsThemAll) {
    const int walk = composite(3, QStringLiteral("Walk"));
    more(walk, {QStringLiteral("A name longer than the dialog has room for on one line, and then some"), QStringLiteral("Rain")});
    std::vector<int> all = list()->shown();
    ASSERT_TRUE(doc->placeComposites({all[0], called("Rain")}, 0, 1));
    settle();
    const auto deletion = [&] { return animation_ops::deletionOf(doc->animation(), all); };
    DeleteCompositesDialog dialog(deletion(), doc->animation());
    dialog.show();
    settle();
    EXPECT_EQ(dialog.windowTitle(), QStringLiteral("Delete Composites"));
    EXPECT_EQ(rowsOf(&dialog).last(), QStringLiteral("Walk · Track 1: 1 time, nothing else on it"));
    const QStringList words = wordsOf(&dialog);
    EXPECT_TRUE(words.contains(QStringLiteral("These composites are used by the following tracks:")));
    EXPECT_TRUE(words.contains(QStringLiteral("Do you still want to delete these composites?")));
    EXPECT_TRUE(test::saveScreenshot(dialog.grab(), QStringLiteral("composites_delete_several")));
    EXPECT_TRUE(rowsOf(&dialog).first().endsWith(QStringLiteral("… · Track 1: 1 time, nothing else on it"))) << "the track is seen too";
    const auto* scroll = dialog.findChild<QScrollArea*>(QStringLiteral("compositeUses"));
    EXPECT_EQ(scroll->widget()->height(), scroll->widget()->sizeHint().height()) << "its rows stand close";
    if (dialog.sizeHint().height() < dialog.screen()->availableGeometry().height()) {
        EXPECT_EQ(scroll->verticalScrollBar()->maximum(), 0) << "three rows need no scrolling";
    }
    EXPECT_EQ(scroll->widget()->width(), scroll->viewport()->width()) << "nothing is cut at the side";

    for (int i = 0; i < 30; ++i) {
        ASSERT_TRUE(doc->placeComposite(walk, -1, 0));
    }
    settle();
    DeleteCompositesDialog full(deletion(), doc->animation());
    full.show();
    settle();
    EXPECT_LE(full.height(), full.screen()->availableGeometry().height());
    EXPECT_GT(full.findChild<QScrollArea*>(QStringLiteral("compositeUses"))->verticalScrollBar()->maximum(), 0);
    const auto* go = full.findChild<QPushButton*>(QStringLiteral("deleteCompositesGo"));
    EXPECT_TRUE(full.rect().contains(QRect(go->mapTo(&full, QPoint(0, 0)), go->size())));
    EXPECT_TRUE(test::saveScreenshot(full.grab(), QStringLiteral("composites_delete_many")));
}

// The open one and those on locked tracks stay, chosen, and the message says why; the rest go.
TEST_F(CompositesUiTest, DeletingSaysWhatWasKept) {
    const int walk = composite(3, QStringLiteral("Walk"));
    more(walk, {QStringLiteral("Rain"), QStringLiteral("Run"), QStringLiteral("Sun")});
    ASSERT_TRUE(doc->addTrack());
    ASSERT_TRUE(doc->placeComposite(called("Run"), 1, 0));
    ASSERT_TRUE(doc->setTrackLocked(0, true));
    settle();
    const auto remove = [this](const std::vector<int>& ids) {
        list()->setFocus();
        list()->choose(ids);
        (void)key(list(), Qt::Key_Delete);
        settle();
        return toasts().isEmpty() ? QString() : toasts().last();
    };
    EXPECT_EQ(remove({walk}), QStringLiteral("“Walk” is used on the locked track “Track 1”, so it was kept."));
    EXPECT_EQ(remove({walk, called("Rain")}),
              QStringLiteral("Deleted “Rain”. “Walk” is used on the locked track “Track 1”, so it was kept."));
    EXPECT_EQ(namesOf(list()->chosen()), QStringList{"Walk"});
    ASSERT_TRUE(doc->setTrackLocked(1, true));
    EXPECT_EQ(remove({walk, called("Run")}), QStringLiteral("2 composites are used on locked tracks, so they were kept."));
    ASSERT_TRUE(doc->setTrackLocked(1, false));
    ASSERT_TRUE(doc->placeComposite(walk, 1, 0));
    EXPECT_EQ(remove({walk}), QStringLiteral("“Walk” is used on the locked track “Track 1”, so it was kept."));
    EXPECT_EQ(animation_ops::blocksOf(doc->animation(), walk), 2) << "whole, its block on the unlocked track too";
    ASSERT_TRUE(doc->setTrackLocked(1, true));
    EXPECT_EQ(remove({walk}), QStringLiteral("“Walk” is used on locked tracks, so it was kept."));
    ASSERT_TRUE(doc->openComposite(called("Sun")));
    settle();
    EXPECT_EQ(remove({called("Sun")}), QStringLiteral("“Sun” is open, so it was kept."));
    EXPECT_EQ(remove({walk, called("Sun")}),
              QStringLiteral("“Sun” is open, so it was kept. “Walk” is used on locked tracks, so it was kept."));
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

// The frames chosen stay chosen while the popup is clicked, and its keys never reach them.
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
    EXPECT_EQ(strip()->selectedFrames(), std::vector<int>({1, 2}));
}

// + adds a blank one to the list and chooses it; the timeline and what is chosen there stay as they are, whatever that is.
TEST_F(CompositesUiTest, PlusAddsABlankOne) {
    composite(2, QStringLiteral("Walk"));
    popup();
    auto* plus = button("compositeNew");
    ASSERT_TRUE(plus->isEnabled()) << "with a block chosen";
    EXPECT_TRUE(plus->toolTip().contains(QStringLiteral("New composite")));
    window->findChild<QLineEdit*>(QStringLiteral("compositeSearch"))->setText(QStringLiteral("Walk"));
    const std::vector<int> chosen = strip()->selectedFrames();
    plus->click();
    settle();
    EXPECT_EQ(namesOf(list()->shown()), QStringList({"Composite 2", "Walk"}));
    EXPECT_EQ(namesOf(popup()->chosen()), QStringList({"Composite 2"}));
    EXPECT_EQ(doc->animation().track()->frameCount(), 1);
    EXPECT_EQ(strip()->selectedFrames(), chosen);
    EXPECT_EQ(doc->undoStack()->undoText(), QStringLiteral("New Composite"));
    ASSERT_TRUE(doc->openComposite(called("Composite 2"), 0));
    settle();
    popup();
    ASSERT_TRUE(plus->isEnabled()) << "inside one";
    plus->click();
    settle();
    EXPECT_EQ(doc->animation().composites.size(), 3U);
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
    const QStringList all{"Open Composite", "Rename …", "Colour", "-", "Copy", "Paste", "Duplicate", "-", "Delete"};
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

// ---- Which composite you are on: the pill over the canvas, and the timeline's colour ----

// On a block of the current track the pill says where in it the playhead is; on any other track there is none.
TEST_F(CompositesUiTest, ThePillFollowsThePlayhead) {
    const int id = composite(3, QStringLiteral("Walk"));
    ASSERT_TRUE(doc->setFrameHold(0, 8));
    settle();
    ASSERT_TRUE(pill()->isVisible());
    EXPECT_EQ(pill()->text(), QStringLiteral("Walk · Frame 1 of 3 · Repeat 1 of 3"));
    EXPECT_EQ(pill()->button()->text(), QStringLiteral("Open"));
    const QRect place = pill()->geometry();
    for (int beat = 1; beat < 8; ++beat) {
        ASSERT_TRUE(doc->goToBeat(beat));
        EXPECT_EQ(pill()->text(), QStringLiteral("Walk · Frame %1 of 3 · Repeat %2 of 3").arg(beat % 3 + 1).arg(beat / 3 + 1));
        EXPECT_EQ(pill()->geometry(), place) << "the numbers don't shift it";
    }
    const QRect canvas = window->tabs()->currentCanvas()->geometry();
    EXPECT_EQ(place.top(), canvas.top() + Theme::kSpace2);
    EXPECT_NEAR(place.center().x(), canvas.center().x(), 1);
    ASSERT_TRUE(doc->addTrack());
    settle();
    EXPECT_FALSE(pill()->isVisible()) << "the new track, now the current one, has no block";
    ASSERT_TRUE(doc->openComposite(id));
    settle();
    EXPECT_EQ(pill()->text(), QStringLiteral("Editing Walk · Frame 1 of 3"));
    EXPECT_EQ(pill()->button()->text(), QStringLiteral("Back to Timeline"));
    ASSERT_TRUE(doc->renameComposite(id, QStringLiteral("Run")));
    EXPECT_EQ(pill()->text(), QStringLiteral("Editing Run · Frame 1 of 3"));
}

// While it plays, the pill's numbers are those of the frame the canvas shows.
TEST_F(CompositesUiTest, ThePillFollowsPlayback) {
    composite(3, QStringLiteral("Walk"));
    ASSERT_TRUE(doc->setFrameHold(0, 8));
    settle();
    QSet<QString> seen;
    QObject::connect(doc, &Document::currentFrameChanged, pill(), [&] {
        const int beat = doc->shownBeat();
        EXPECT_EQ(pill()->text(), QStringLiteral("Walk · Frame %1 of 3 · Repeat %2 of 3").arg(beat % 3 + 1).arg(beat / 3 + 1));
        seen.insert(pill()->text());
    });
    window->animation()->togglePlay();
    waitFor([&] { return seen.size() >= 5; }, 5000);
    window->animation()->togglePlay();
    EXPECT_GE(seen.size(), 5);
}

TEST_F(CompositesUiTest, AnOrdinaryCanvasHasNoPill) {
    EXPECT_FALSE(pill()->isVisible());
    frames(3);
    EXPECT_FALSE(pill()->isVisible());
}

// Open goes to the frame the canvas shows; Back to Timeline returns to the block.
TEST_F(CompositesUiTest, ThePillOpensAndGoesBack) {
    const int id = composite(3, QStringLiteral("Walk"));
    ASSERT_TRUE(doc->setFrameHold(0, 8));
    ASSERT_TRUE(doc->goToBeat(4));
    settle();
    EXPECT_TRUE(test::saveScreenshot(window->grab(), QStringLiteral("composites_pill_quiet")));
    pressOn(pill()->button());
    EXPECT_EQ(doc->openCompositeId(), id);
    EXPECT_EQ(doc->beat(), 1);
    EXPECT_TRUE(test::saveScreenshot(window->grab(), QStringLiteral("composites_pill_editing")));
    pressOn(pill()->button());
    EXPECT_EQ(doc->openCompositeId(), 0);
    EXPECT_EQ(doc->beat(), 4);
}

// The pen and the mouse, sent where Qt sends them: to the widget under them. On the pill they don't paint, beside it they do.
TEST_F(CompositesUiTest, PressesOnThePillDontPaint) {
    const int id = composite(2, QStringLiteral("Walk"));
    ASSERT_TRUE(doc->openComposite(id));
    settle();
    QWidget* canvasWindow = pill()->parentWidget();
    const QPoint on = pill()->pos() + QPoint(test::px(20), pill()->height() / 2);
    const QPoint beside(on.x(), pill()->geometry().bottom() + test::px(20));
    ASSERT_EQ(canvasWindow->childAt(on), pill());
    ASSERT_EQ(canvasWindow->childAt(beside), window->tabs()->currentCanvas());
    for (const bool pen : {true, false}) {
        const int steps = doc->undoStack()->count();
        stroke(canvasWindow, on, pen);
        EXPECT_EQ(doc->undoStack()->count(), steps) << (pen ? "pen" : "mouse");
        EXPECT_EQ(doc->openCompositeId(), id);
        stroke(canvasWindow, beside, pen);
        EXPECT_EQ(doc->undoStack()->count(), steps + 1) << (pen ? "pen" : "mouse");
    }
}

// A stroke draws nothing of the pill again, and the pill nothing of the canvas: not as its numbers change, nor under the pointer.
// Without OpenGL Qt draws the canvas again with whatever lies over it.
TEST_F(CompositesUiTest, ThePillPaintsOnlyItselfOnGl) {
    DOODLEBOLD_NEEDS_SHOWN_FRAMES();
    const int id = composite(3, QStringLiteral("Walk"));
    ASSERT_TRUE(doc->openComposite(id));
    settle();
    waitFor([] { return false; }, Theme::kMotionSlow);  // whatever opening still moves
    CanvasView* canvas = window->tabs()->currentCanvas();
    ASSERT_TRUE(canvas->isValid());
    PaintCounter onPill(pill()), onButton(pill()->button()), onWindow(pill()->parentWidget()), stroked(canvas);
    const QPoint beside(canvas->geometry().center().x(), pill()->geometry().bottom() + test::px(40));
    stroke(pill()->parentWidget(), beside, true);
    waitFor([] { return false; }, Theme::kMotionSlow);
    EXPECT_GT(stroked.count(), 0);
    EXPECT_EQ(onPill.count() + onButton.count(), 0);
    EXPECT_EQ(onWindow.count(), 0) << "the canvas's parent";
    PaintCounter onCanvas(canvas);
    pill()->update();
    pill()->button()->update();
    settle();
    EXPECT_GT(onPill.count(), 0);
    EXPECT_EQ(onCanvas.count(), 0);
}

// The program's messages lie over it, at the canvas's top right: it never covers one.
TEST_F(CompositesUiTest, MessagesLieOverThePill) {
    composite(3, QStringLiteral("Walk"));
    QMdiSubWindow* canvas = window->tabs()->windowAt(window->tabs()->currentIndex());
    canvas->showNormal();
    canvas->resize(test::px(420), test::px(300));  // so narrow that the two meet
    settle();
    ToastStack stack(window.get(), window->tabs());
    stack.showMessage(QStringLiteral("asks"), QStringLiteral("Open"), [] {});
    waitFor([] { return false; }, 2 * Theme::kMotionBase);  // it slides in
    Toast* message = stack.toasts().front();
    message->move(pill()->mapTo(window.get(), QPoint(0, 0)));
    const QPoint both = message->geometry().topLeft() + QPoint(test::px(8), test::px(8));
    ASSERT_TRUE(QRect(pill()->mapTo(window.get(), QPoint(0, 0)), pill()->size()).contains(both));
    pill()->raise();
    ASSERT_TRUE(doc->goToBeat(1));
    settle();
    EXPECT_EQ(window->childAt(both), message);
}

// Each canvas has its own: a press on another one's makes that canvas the current one first.
TEST_F(CompositesUiTest, AnotherCanvassPillIsItsOwn) {
    const int id = composite(2, QStringLiteral("Walk"));
    window->newDocument();
    settle();
    Document* second = window->tabs()->currentDocument();
    ASSERT_NE(second, doc);
    EXPECT_FALSE(window->tabs()->compositePillOf(second)->isVisible());
    window->tabs()->compositePillOf(doc)->button()->click();
    settle();
    EXPECT_EQ(window->tabs()->currentDocument(), doc);
    EXPECT_EQ(doc->openCompositeId(), id);
    EXPECT_EQ(second->openCompositeId(), 0);
}

// A replay covers the canvas and has a bar of its own; after it the pill is back.
TEST_F(CompositesUiTest, AReplayHidesThePill) {
    composite(2, QStringLiteral("Walk"));
    doc->startRecording();
    ASSERT_TRUE(pill()->isVisible());
    ASSERT_TRUE(window->tabs()->showReplay(doc, doc->timelapse()));
    EXPECT_FALSE(pill()->isVisible());
    window->tabs()->endReplay(doc);
    EXPECT_TRUE(pill()->isVisible());
}

// Inside a composite the timeline's edge, its name tag, each row's strip and lane are in its colour; a labelled row's lane keeps
// its own, and no other card changes.
TEST_F(CompositesUiTest, TheTimelineTakesItsColour) {
    const int id = composite(2, QStringLiteral("Walk"));
    auto* card = window->findChild<PanelCard*>(QStringLiteral("timelineCard"));
    const auto edge = [card] {
        const QRect r = card->cardRect();
        return at(card, QPoint(r.left(), r.center().y()));
    };
    const auto lane = [this](int track) {
        const QRect slot = strip()->slotRect(track);
        return at(strip(), QPoint(strip()->width() - test::px(4), slot.center().y()));
    };
    const auto rowEdge = [this](int track) { return at(headers(), headers()->trackRow(track).topLeft() + QPoint(1, test::px(20))); };
    const QColor usual = edge(), plainLane = lane(0), plainRow = rowEdge(0);
    EXPECT_EQ(usual, Theme::color(Theme::Token::Border));
    std::vector<QImage> others;
    for (const PanelCard* c : window->findChildren<PanelCard*>())
        if (c != card)
            others.push_back(const_cast<PanelCard*>(c)->grab(QRect(0, 0, c->width(), Theme::kSpace2)).toImage());

    ASSERT_TRUE(doc->openComposite(id));
    ASSERT_TRUE(doc->addTrack());
    ASSERT_TRUE(doc->setTrackLabel(1, 3));
    settle();
    const QColor colour = track_labels::colour(doc->animation().composite(id)->label);
    EXPECT_EQ(edge(), colour);
    EXPECT_EQ(rowEdge(0), colour);
    EXPECT_EQ(rowEdge(1), colour);
    EXPECT_NE(lane(0), plainLane);
    EXPECT_NE(lane(1), lane(0)) << "the labelled track's own colour";
    auto* tag = window->findChild<QLabel*>(QStringLiteral("timelineCompositeName"));
    EXPECT_EQ(at(tag, QPoint(Theme::kSpace2 / 2, tag->height() / 2)), colour);
    int i = 0;
    for (const PanelCard* c : window->findChildren<PanelCard*>()) {
        if (c != card)
            EXPECT_EQ(others[static_cast<std::size_t>(i++)],
                      const_cast<PanelCard*>(c)->grab(QRect(0, 0, c->width(), Theme::kSpace2)).toImage());
    }

    ASSERT_TRUE(doc->closeComposite());
    settle();
    EXPECT_EQ(edge(), usual);
    EXPECT_EQ(lane(0), plainLane);
    EXPECT_EQ(rowEdge(0), plainRow);
}

// The seven colours and Custom …, the one it has ticked, from the block's menu and the popup's, there for all that are chosen.
TEST_F(CompositesUiTest, TheColourMenusColourThem) {
    const QStringList names{"Red", "Yellow", "Sea Foam", "Aqua", "Blue", "Lavender", "Pink", "-", "Custom …"};
    const auto ticked = [&names](int at) {
        QStringList out = names;
        if (at >= 0)
            out[at] += QStringLiteral("  ✓");
        return out;
    };
    const int walk = composite(2, QStringLiteral("Walk"));
    more(walk, {QStringLiteral("Rain")});
    const int rain = called("Rain");
    const QPoint on = strip()->cellRect(0, 0).center();
    withMenu(
        "blockMenu", [&] { rightClick(strip(), on); },
        [&](QMenu* menu) {
            EXPECT_EQ(coloursOf(menu), ticked(0));
            pickColour(menu, QStringLiteral("Blue"));
        });
    EXPECT_EQ(of(walk).label, 5);
    EXPECT_EQ(doc->undoStack()->undoText(), QStringLiteral("Composite Colour"));
    QWidget* v = list()->viewport();
    const QPoint first = row("Rain");
    list()->choose({walk, rain});
    const int steps = doc->undoStack()->index();
    withMenu(
        "compositeMenu", [&] { rightClick(v, first); },
        [&](QMenu* menu) {
            EXPECT_EQ(coloursOf(menu), ticked(-1)) << "Blue and Yellow";
            pickColour(menu, QStringLiteral("Pink"));
        });
    EXPECT_EQ(of(walk).label, 7);
    EXPECT_EQ(of(rain).label, 7);
    EXPECT_EQ(doc->undoStack()->index(), steps + 1);
    EXPECT_EQ(namesOf(list()->chosen()), QStringList({"Rain", "Walk"}));
    withMenu("compositeMenu", [&] { rightClick(v, first); }, [&](QMenu* menu) { EXPECT_EQ(coloursOf(menu), ticked(6)); });
    ASSERT_TRUE(doc->colourComposites({walk, rain}, qRgb(75, 31, 111)));
    settle();
    withMenu("compositeMenu", [&] { rightClick(v, first); }, [&](QMenu* menu) { EXPECT_EQ(coloursOf(menu), ticked(8)); });
    ASSERT_TRUE(doc->labelComposites({walk, rain}, AnimationTrack::kLabels));  // as a file from before may have it
    settle();
    withMenu("compositeMenu", [&] { rightClick(v, first); }, [&](QMenu* menu) { EXPECT_EQ(coloursOf(menu), ticked(-1)) << "Peach"; });
    EXPECT_TRUE(shows(grabbed(), track_labels::colour(8)));
}

// Custom … starts from the colour it has and offers no transparency; Cancel changes nothing; every place then has the colour.
TEST_F(CompositesUiTest, ACustomColourShowsEverywhere) {
    const int id = composite(3, QStringLiteral("Walk"));
    const QColor custom(75, 31, 111);
    const int steps = doc->undoStack()->index();
    const auto pickCustom = [&] {
        withMenu(
            "blockMenu", [&] { rightClick(strip(), strip()->cellRect(0, 0).center()); },
            [&](QMenu* menu) { pickColour(menu, QStringLiteral("Custom …")); });
    };
    withPicker(pickCustom, [&](QColorDialog* picker) {
        EXPECT_EQ(picker->currentColor(), track_labels::colour(1));
        EXPECT_EQ(picker->windowTitle(), QStringLiteral("Composite Colour"));
        EXPECT_FALSE(picker->testOption(QColorDialog::ShowAlphaChannel));
        picker->setCurrentColor(custom);
        picker->reject();
    });
    EXPECT_EQ(doc->undoStack()->index(), steps);
    EXPECT_FALSE(of(id).colour);
    withPicker(pickCustom, [&](QColorDialog* picker) {
        picker->setCurrentColor(custom);
        picker->accept();
    });
    EXPECT_EQ(doc->undoStack()->index(), steps + 1);
    EXPECT_EQ(of(id).colour, custom.rgb());
    EXPECT_TRUE(shows(grabbed(), custom)) << "the block";
    EXPECT_TRUE(shows(pill()->grab().toImage(), custom)) << "the quiet pill's dot";
    const QRect row = list()->rowRect(0);
    EXPECT_EQ(at(list()->viewport(), QPoint(row.left() + 1, row.center().y())), custom);
    ASSERT_TRUE(doc->openComposite(id));
    settle();
    EXPECT_TRUE(shows(pill()->grab().toImage(), custom)) << "the pill";
    auto* tag = window->findChild<QLabel*>(QStringLiteral("timelineCompositeName"));
    EXPECT_TRUE(shows(tag->grab().toImage(), custom)) << "the timeline's bar";
    EXPECT_EQ(at(headers(), headers()->trackRow(0).topLeft() + QPoint(1, test::px(20))), custom);
    auto* card = window->findChild<PanelCard*>(QStringLiteral("timelineCard"));
    EXPECT_EQ(at(card, QPoint(card->cardRect().left(), card->cardRect().center().y())), custom) << "the timeline's edge";
    QMdiSubWindow* canvas = window->tabs()->windowAt(window->tabs()->currentIndex());
    const QImage title = canvas->grab(QRect(0, 0, canvas->width(), DoodleboldStyle::kTitleBarHeight)).toImage();
    if (test::px(2) >= 2) {  // smaller, its letters are too thin for a pixel of the whole colour
        EXPECT_TRUE(shows(title, composite_ink::nameColour(custom))) << "its name in the title, lighter";
    }
}

// A track's Label Colour: None and the same menu, Custom … with the same picker, shown on the row, the folded chip and the lane.
TEST_F(CompositesUiTest, TracksTakeCustomColours) {
    const QStringList names{"None", "Red", "Yellow", "Sea Foam", "Aqua", "Blue", "Lavender", "Pink", "-", "Custom …"};
    const auto ticked = [&names](int at) {
        QStringList out = names;
        if (at >= 0)
            out[at] += QStringLiteral("  ✓");
        return out;
    };
    frames(2);
    const QColor custom(20, 200, 60);
    const auto track = [this]() -> const AnimationTrack& { return doc->animation().tracks[0]; };
    const auto withTrackMenu = [&](const std::function<void(QMenu*)>& use) {
        withMenu("trackMenu", [&] { rightClick(headers(), headers()->trackRow(0).center()); }, use);
    };
    const auto picks = [&](const char* text) {
        return [&, text] { withTrackMenu([&](QMenu* menu) { pickColour(menu, QString::fromUtf8(text)); }); };
    };
    const auto expectTicked = [&](int at, const char* what) {
        withTrackMenu([&](QMenu* menu) {
            EXPECT_EQ(menu->findChild<QMenu*>()->title(), QStringLiteral("Label Colour"));
            EXPECT_EQ(coloursOf(menu), ticked(at)) << what;
        });
    };
    expectTicked(0, "None");
    const int steps = doc->undoStack()->index();
    withPicker(picks("Custom …"), [&](QColorDialog* picker) {
        EXPECT_EQ(picker->windowTitle(), QStringLiteral("Label Colour"));
        EXPECT_FALSE(picker->testOption(QColorDialog::ShowAlphaChannel));
        EXPECT_EQ(picker->currentColor(), QColor(Qt::white)) << "it has none";
        picker->setCurrentColor(custom);
        picker->reject();
    });
    EXPECT_EQ(doc->undoStack()->index(), steps);
    picks("Blue")();
    EXPECT_EQ(track().label, 5);
    expectTicked(5, "Blue");
    withPicker(picks("Custom …"), [&](QColorDialog* picker) {
        EXPECT_EQ(picker->currentColor(), track_labels::colour(5));
        picker->setCurrentColor(custom);
        picker->accept();
    });
    EXPECT_EQ(track().colour, custom.rgb());
    EXPECT_EQ(doc->undoStack()->index(), steps + 2);
    EXPECT_EQ(doc->undoStack()->undoText(), QStringLiteral("Track Colour"));
    expectTicked(9, "its own");
    const QPoint inRow(headers()->trackRow(0).center().x(), headers()->trackRow(0).top() + test::px(3));
    EXPECT_EQ(at(headers(), inRow).rgb(), TrackHeaders::labelGround(track(), true).rgb());
    picks("None")();
    EXPECT_EQ(track().label, 0);
    EXPECT_FALSE(track().colour);
    ASSERT_TRUE(doc->setTrackLabel(0, AnimationTrack::kLabels));
    settle();
    expectTicked(-1, "Peach");
    EXPECT_EQ(at(headers(), inRow).rgb(), TrackHeaders::labelGround(track(), true).rgb());
}

// The light text and icons read on a track's row and chip whatever its own colour; the labels' rows are as they were.
TEST_F(CompositesUiTest, TrackRowsReadInAnyColour) {
    constexpr double kLeast = 3.0;
    const QColor text = Theme::color(Theme::Token::Text), window = Theme::color(Theme::Token::Window);
    AnimationTrack track;
    EXPECT_FALSE(TrackHeaders::labelGround(track, true).isValid());
    for (track.label = 1; track.label <= AnimationTrack::kLabels; ++track.label)
        for (const bool current : {true, false}) {
            const QColor ground = TrackHeaders::labelGround(track, current), label = track_labels::colour(track.label);
            const double share = current ? 0.7 : 0.5;
            EXPECT_NEAR(ground.red(), window.red() + (label.red() - window.red()) * share, 1) << track.label;
            EXPECT_NEAR(ground.green(), window.green() + (label.green() - window.green()) * share, 1) << track.label;
            EXPECT_NEAR(ground.blue(), window.blue() + (label.blue() - window.blue()) * share, 1) << track.label;
        }
    track.label = 0;
    constexpr int kStep = 51;  // six values a channel
    for (int r = 0; r <= 255; r += kStep)
        for (int g = 0; g <= 255; g += kStep)
            for (int b = 0; b <= 255; b += kStep)
                for (const bool current : {true, false}) {
                    track.colour = qRgb(r, g, b);
                    EXPECT_GE(contrast(text, TrackHeaders::labelGround(track, current)), kLeast) << r << ' ' << g << ' ' << b;
                }
}

// A lane is tinted in the track's own colour, faintly, under its frames: their pictures are the same to the pixel.
TEST_F(CompositesUiTest, ALanesTintIsUnderFrames) {
    frames(2);
    waitFor([this] { return shows(strip()->grab(strip()->cellRect(0, 1)).toImage(), QColor::fromHsv(40, 200, 200)); });
    const QRect picture = strip()->cellRect(0, 1).adjusted(test::px(4), test::px(4), -test::px(4), -test::px(4));
    const QPoint lane(strip()->width() - test::px(4), strip()->slotRect(0).center().y());
    const QImage plain = strip()->grab(picture).toImage();
    const QColor empty = at(strip(), lane);
    for (const QRgb colour : {qRgb(255, 255, 255), qRgb(0, 0, 0), qRgb(0, 255, 0)}) {
        ASSERT_TRUE(doc->setTrackColour(0, colour));
        settle();
        EXPECT_EQ(strip()->grab(picture).toImage(), plain) << colour;
        const QColor now = at(strip(), lane);
        EXPECT_NE(now, empty) << colour;
        EXPECT_LE(std::abs(now.green() - empty.green()), 30) << colour << ": faint";
    }
}

// What is written on a composite's colour is white where that has a contrast of 3, else dark, which has 4.5 then; its name in the
// canvas's title has 4.5 whatever its colour, and on the eight labels' is the colour with 12 % of the text's in it, as it was.
TEST_F(CompositesUiTest, TextReadsOnEveryColour) {
    constexpr double kLeastContrast = 4.5, kLeastWhite = 3.0, kNear = 0.005;  // WCAG's for text, and for large text
    const QColor white(Qt::white), bar = Theme::color(Theme::Token::Surface), text = Theme::color(Theme::Token::Text);
    EXPECT_NEAR(contrast(white, track_labels::colour(1)), 3.83, kNear) << "Red";
    EXPECT_NEAR(contrast(white, track_labels::colour(5)), 3.96, kNear) << "Blue";
    EXPECT_NEAR(contrast(white, track_labels::colour(6)), 2.85, kNear) << "Lavender";
    for (int label = 1; label <= AnimationTrack::kLabels; ++label) {
        const QColor colour = track_labels::colour(label), name = composite_ink::nameColour(colour);
        EXPECT_EQ(composite_ink::inkOn(colour), label == 1 || label == 5 ? white : composite_ink::dark()) << label;
        EXPECT_NEAR(name.redF(), colour.redF() + (text.redF() - colour.redF()) * 0.12, 1e-3) << label;
        EXPECT_NEAR(name.blueF(), colour.blueF() + (text.blueF() - colour.blueF()) * 0.12, 1e-3) << label;
    }
    constexpr int kStep = 51;  // six values a channel
    for (int r = 0; r <= 255; r += kStep)
        for (int g = 0; g <= 255; g += kStep)
            for (int b = 0; b <= 255; b += kStep) {
                const QColor colour(r, g, b), ink = composite_ink::inkOn(colour);
                EXPECT_GE(contrast(ink, colour), ink == white ? kLeastWhite : kLeastContrast) << qPrintable(colour.name());
                EXPECT_GE(contrast(composite_ink::nameColour(colour), bar), kLeastContrast) << qPrintable(colour.name());
            }
    EXPECT_GE(contrast(Theme::color(Theme::Token::TextMuted), Theme::color(Theme::Token::Base)), kLeastContrast) << "the quiet pill";
}

// Its icon and text both: on the block, the timeline's bar, the pill and the list's "Open now", from one composite to the next.
TEST_F(CompositesUiTest, TheIconFollowsTheInk) {
    const int red = composite(3, QStringLiteral("Red")), yellow = doc->newComposite().value();
    ASSERT_TRUE(doc->placeComposite(yellow, 0, 1));
    ASSERT_TRUE(doc->setFrameHold(1, 3));
    settle();
    const auto expectInk = [&](const QImage& on, bool light, const char* where) {
        EXPECT_EQ(isLightOn(on, track_labels::colour(light ? 1 : 2)), light) << where;
    };
    // The icon's part of a strip, and the text's, inside the cell's edge.
    const auto name = [this](int frame, bool text) {
        const QRect cell = strip()->cellRect(0, frame);
        const int split = test::px(5) + Theme::kIconSm;
        const QRect at(cell.left() + (text ? split : test::px(5)), cell.top() + test::px(3), text ? test::px(30) : +Theme::kIconSm,
                       FrameStrip::kBlockStrip - test::px(5));
        return strip()->grab(at).toImage();
    };
    for (const bool text : {false, true}) {
        expectInk(name(0, text), true, text ? "Red's block, its name" : "Red's block, its icon");
        expectInk(name(1, text), false, text ? "Yellow's block, its name" : "Yellow's block, its icon");
    }
    auto* tag = window->findChild<QLabel*>(QStringLiteral("timelineCompositeName"));
    for (const int id : {red, yellow, red}) {
        ASSERT_TRUE(doc->openComposite(id));
        settle();
        const bool light = id == red;
        const int icon = Theme::kSpace2 + Theme::kIconMd;  // where it ends
        const QRect in = tag->rect().adjusted(0, test::px(4), 0, -test::px(4));
        expectInk(tag->grab(QRect(Theme::kSpace2, in.top(), Theme::kIconMd, in.height())).toImage(), light, "the bar's icon");
        expectInk(tag->grab(in.adjusted(icon, 0, -test::px(4), 0)).toImage(), light, "the bar's name");
        const QRect pencil(Theme::kSpace3, (pill()->height() - Theme::kIconMd) / 2, Theme::kIconMd, Theme::kIconMd);
        expectInk(pill()->grab(pencil).toImage(), light, "the pill's pencil");
        expectInk(pill()->grab(pencil.translated(Theme::kIconMd + Theme::kSpace2, 0)).toImage(), light, "the pill's text");
    }
    popup();
    QRect half = list()->rowRect(0);
    half.moveCenter(row("Red"));
    half.setLeft(half.center().x());
    const QImage shown = list()->viewport()->grab(half).toImage();
    QRect openNow;
    for (int y = 0; y < shown.height(); ++y)
        for (int x = 0; x < shown.width(); ++x)
            if (shown.pixelColor(x, y).rgb() == track_labels::colour(1).rgb())
                openNow |= QRect(x, y, 1, 1);
    ASSERT_FALSE(openNow.isEmpty());
    const int corner = Theme::kRadiusSm / 2;
    expectInk(shown.copy(openNow.adjusted(corner, corner, -corner, -corner)), true, "Open now");
}

// The rows of the screen's pixels in which something is drawn on `ground`: the first and the last.
std::pair<int, int> drawnRows(const QImage& on, const QColor& ground) {
    std::pair<int, int> rows{on.height(), -1};
    for (int y = 0; y < on.height(); ++y)
        for (int x = 0; x < on.width(); ++x)
            if (on.pixelColor(x, y).rgb() != ground.rgb()) {
                rows.first = std::min(rows.first, y);
                rows.second = y;
            }
    return rows;
}

// What a cell's rounded shape, half a border in, cuts off a strip's top: the rows outside it, or half so and dim.
int rowsCut(qreal ratio) {
    return int(std::ceil(Theme::kBorder / 2.0 * ratio));
}

const QString kHighAndLow = QStringLiteral("ÅÉÑ gjpqy (Ç)");

// Every letter of a title is whole in its strip, high accents and low tails too, at each scale of the screen and wherever between its
// pixels the strip starts; the size is Body Strong's, or the largest under it that fits.
TEST_F(CompositesUiTest, TitlesFitTheirStrip) {
    const QFont whole = Theme::font(Theme::TextRole::BodyStrong);
    constexpr double kLower = 0.7;  // of the strip: there Body Strong has to be made smaller
    for (const double share : {1.0, kLower})
        for (const qreal ratio : {1.0, 1.25, 1.5, 2.0}) {
            const double height = FrameStrip::kBlockStrip * share - rowsCut(ratio) / ratio;
            const composite_ink::TitleFit fit = composite_ink::titleFit(height, ratio);
            const auto rowsIn = [&](const QFont& font, double top) {
                const QSizeF size(QFontMetrics(font).horizontalAdvance(kHighAndLow) + 1, 4 * height + 4);
                QImage out((size * ratio).toSize(), QImage::Format_RGB32);
                out.setDevicePixelRatio(ratio);
                out.fill(Qt::black);
                QPainter p(&out);
                p.setFont(font);
                p.setPen(Qt::white);
                p.drawText(QPointF(0, top + fit.baseline), kHighAndLow);
                p.end();
                return drawnRows(out, Qt::black);
            };
            const int start = FrameStrip::kBlockStrip;
            for (int top = start; top < start + 4; ++top) {
                const auto [first, last] = rowsIn(fit.font, top);
                EXPECT_GE(first, qRound(top * ratio)) << ratio << " from " << top;
                EXPECT_LT(last, qRound((top + height) * ratio)) << ratio << " from " << top;
            }
            EXPECT_EQ(fit.font.weight(), whole.weight());
            EXPECT_LE(fit.font.pointSizeF(), whole.pointSizeF());
            if (share < 1.0)
                EXPECT_LT(fit.font.pointSizeF(), whole.pointSizeF());
            if (fit.font.pointSizeF() < whole.pointSizeF()) {
                QFont larger = fit.font;
                larger.setPointSizeF(fit.font.pointSizeF() + 0.25);
                const auto [first, last] = rowsIn(larger, start);
                EXPECT_GT(last - first + 1, int(height * ratio)) << ratio << ": a larger one would fit";
            }
        }
}

// So it is on the blocks themselves: all the rows of the letters, none cut, and the same for two side by side.
TEST_F(CompositesUiTest, ABlocksTitleIsWhole) {
    const int id = composite(6, kHighAndLow);
    more(id, {QStringLiteral("Mm")});
    ASSERT_TRUE(doc->placeComposite(called("Mm"), 0, 1));
    ASSERT_TRUE(doc->newFrame());  // the current frame, whose outline is then on neither block
    settle();
    const qreal ratio = strip()->devicePixelRatioF();
    const composite_ink::TitleFit fit = composite_ink::titleFit(FrameStrip::kBlockStrip - rowsCut(ratio) / ratio, ratio);
    const auto shown = [&](int frame) {
        const QRect cell = strip()->cellRect(0, frame);
        const int left = test::px(5) + Theme::kIconSm + Theme::kSpace1;
        const QImage all = strip()->grab(cell).toImage();  // whole, or its rounded edge isn't drawn as it is on the screen
        const int from = rowsCut(ratio), at = int(left * ratio);
        return drawnRows(all.copy(at, from, all.width() - 2 * at, int(FrameStrip::kBlockStrip * ratio) - from),
                         track_labels::colour(doc->animation().composites[std::size_t(frame)]->label));
    };
    const auto expected = [&](const QString& name) {
        const int above = FrameStrip::kBlockStrip;
        QImage out(QSize(QFontMetrics(fit.font).horizontalAdvance(name) + 1, 3 * above) * ratio, QImage::Format_RGB32);
        out.setDevicePixelRatio(ratio);
        out.fill(Qt::black);
        QPainter p(&out);
        p.setFont(fit.font);
        p.setPen(Qt::white);
        p.drawText(QPointF(0, above + fit.baseline), name);
        p.end();
        const auto [first, last] = drawnRows(out, Qt::black);
        return last - first;
    };
    const auto accents = shown(0), plain = shown(1);
    EXPECT_EQ(accents.second - accents.first, expected(kHighAndLow));
    EXPECT_EQ(plain.second - plain.first, expected(QStringLiteral("Mm")));
    EXPECT_GT(plain.first, accents.first) << "an M is lower than an Å";
    EXPECT_LT(plain.second, accents.second) << "and ends on the line";
}

// "Untitled-1 (*) › Walk (40.7%) (…)", the name in its colour; the title is as before once it is closed.
TEST_F(CompositesUiTest, TheTitleNamesTheComposite) {
    const int id = composite(2, QStringLiteral("Walk"));
    QMdiSubWindow* canvas = window->tabs()->windowAt(window->tabs()->currentIndex());
    const auto bar = [canvas] { return canvas->grab(QRect(0, 0, canvas->width(), DoodleboldStyle::kTitleBarHeight)).toImage(); };
    const QColor ink = composite_ink::nameColour(track_labels::colour(doc->animation().composite(id)->label));
    const QString before = canvas->windowTitle();
    const QImage plain = bar();
    EXPECT_FALSE(shows(plain, ink));
    ASSERT_TRUE(doc->openComposite(id));
    settle();
    const QString name = QStringLiteral("%1 (*)").arg(doc->displayName());
    EXPECT_TRUE(canvas->windowTitle().startsWith(name + QStringLiteral(" › Walk (")));
    if (test::px(2) >= 2) {  // smaller, its letters are too thin for a pixel of the whole colour
        EXPECT_TRUE(shows(bar(), ink));
    }
    ASSERT_TRUE(doc->renameComposite(id, QStringLiteral("Run")));
    settle();
    EXPECT_TRUE(canvas->windowTitle().startsWith(name + QStringLiteral(" › Run (")));
    canvas->showNormal();
    canvas->resize(canvas->minimumSize());  // cut before the name: nothing of it is left to colour
    settle();
    EXPECT_FALSE(bar().isNull());
    canvas->showMaximized();
    canvas->showNormal();
    ASSERT_TRUE(doc->closeComposite());
    settle();
    EXPECT_EQ(canvas->windowTitle(), before);
    EXPECT_FALSE(shows(bar(), ink));
}

// The titles of canvases without an open composite are drawn as ever: another canvas's meanwhile, and its own once it is closed.
TEST_F(CompositesUiTest, OtherTitlesStayAsTheyWere) {
    const int id = composite(2, QStringLiteral("Walk"));
    window->newDocument();
    settle();
    const auto bar = [this](int index) {
        QMdiSubWindow* canvas = window->tabs()->windowAt(index);
        return canvas->grab(QRect(0, 0, canvas->width(), DoodleboldStyle::kTitleBarHeight)).toImage();
    };
    const QImage own = bar(0), other = bar(1);
    ASSERT_TRUE(doc->openComposite(id));
    settle();
    EXPECT_NE(bar(0), own);
    EXPECT_EQ(bar(1), other);
    ASSERT_TRUE(doc->closeComposite());
    settle();
    EXPECT_EQ(bar(0), own);
}

// "Open now" is on the open composite's row alone, at the right of its name, which ends before it.
TEST_F(CompositesUiTest, TheOpenOneIsMarkedInThePopup) {
    const QString longName = QStringLiteral("A waiting pose with the red cape blowing in the wind");
    const int id = composite(2, longName);
    more(id, {QStringLiteral("Blink")});
    const QFontMetrics metrics(Theme::font(Theme::TextRole::Caption));
    const int wide = metrics.horizontalAdvance(QStringLiteral("Open now")) + 2 * Theme::kSpace2;
    // The tag's left padding, and the gap before it, on the name's line.
    const auto colours = [&](const QString& name) {
        QWidget* v = list()->viewport();
        const std::vector<int> ids = list()->shown();
        const QRect r = list()->rowRect(static_cast<int>(std::ranges::find(ids, called(name)) - ids.begin()));
        const int left = r.right() + 1 - Theme::kSpace2 - wide;
        const int y = r.top() + Theme::kSpace1 + Theme::compact::kControlSm / 2;
        const QImage gap = v->grab(QRect(left - Theme::kSpace2, r.top() + Theme::kSpace1, Theme::kSpace2 - 1, test::px(14))).toImage();
        bool plain = true;
        for (int gy = 0; gy < gap.height(); ++gy)
            for (int gx = 0; gx < gap.width(); ++gx)
                plain = plain && gap.pixelColor(gx, gy) == gap.pixelColor(0, 0);
        return std::pair{at(v, QPoint(left + Theme::kSpace2 / 2, y)), plain};
    };
    const QColor colour = track_labels::colour(doc->animation().composite(id)->label);
    popup();
    EXPECT_NE(colours(longName).first, colour);
    ASSERT_TRUE(doc->openComposite(id));
    settle();
    EXPECT_EQ(colours(longName).first, colour);
    EXPECT_TRUE(colours(longName).second) << "the name is cut before the tag";
    EXPECT_NE(colours(QStringLiteral("Blink")).first, track_labels::colour(doc->animation().composite(called("Blink"))->label));
    EXPECT_TRUE(test::saveScreenshot(window->grab(), QStringLiteral("composites_open_now")));
    ASSERT_TRUE(doc->closeComposite());
    settle();
    EXPECT_NE(colours(longName).first, colour);
}

// While a quick shape is adjusted its own pill has the place; kept or cancelled, the composite's is back.
TEST_F(CompositesUiTest, AQuickShapeHidesThePill) {
    const int id = composite(2, QStringLiteral("Walk"));
    ASSERT_TRUE(doc->openComposite(id));
    settle();
    CanvasView* canvas = window->tabs()->currentCanvas();
    for (const bool keep : {true, false}) {
        ASSERT_TRUE(pill()->isVisible());
        const QPointF end = drawCircle(canvas);
        ASSERT_TRUE(canvas->snapHeldStroke());
        mouse(canvas, QEvent::MouseButtonRelease, end.toPoint());
        ASSERT_TRUE(canvas->shapePillShown());
        EXPECT_FALSE(pill()->isVisible());
        if (keep)
            canvas->acceptShape();
        else
            canvas->cancelShape();
        EXPECT_TRUE(pill()->isVisible());
    }
}

// The name takes at most its share. With less room than the rest needs, the numbers go, then the name is cut, then it goes too;
// the button is always there, on the smallest canvas window as well.
TEST_F(CompositesUiTest, ThePillFitsANarrowCanvas) {
    const QString longName = QStringLiteral("A waiting pose with the red cape blowing in the wind");
    const int id = composite(3, longName);
    ASSERT_TRUE(doc->goToBeat(1));
    const QFontMetrics strong(Theme::font(Theme::TextRole::BodyStrong));
    const QString cut = strong.elidedText(longName, Qt::ElideRight, composite_ink::kNameWidth);
    EXPECT_EQ(pill()->text(), cut + QStringLiteral(" · Frame 2 of 3 · Repeat 1 of 1"));
    for (const bool editing : {false, true}) {
        if (editing)
            ASSERT_TRUE(doc->openComposite(id));
        settle();
        CompositePill* p = pill();
        const QString named = editing ? QStringLiteral("Editing ") + cut : cut;
        p->setRoom(QWIDGETSIZE_MAX);
        const int full = p->width();
        QStringList said{p->text()};
        for (int room = full; room >= p->button()->width() + test::px(40); --room) {
            p->setRoom(room);
            ASSERT_LE(p->width(), room);
            ASSERT_TRUE(p->rect().contains(p->button()->geometry()));
            if (p->text() != said.last())
                said << p->text();
        }
        ASSERT_GT(said.size(), 3);
        EXPECT_TRUE(said[0].startsWith(named + QStringLiteral(" · Frame ")));
        EXPECT_EQ(said[1], named) << "the numbers go first, all of them";
        EXPECT_TRUE(said[2].startsWith(editing ? QStringLiteral("Editing A") : QStringLiteral("A")));
        EXPECT_TRUE(said[2].endsWith(QChar(0x2026)));
        EXPECT_LT(said[2].size(), said[1].size());
        EXPECT_EQ(said.last(), QString());
        p->setRoom(QWIDGETSIZE_MAX);
    }
    QMdiSubWindow* canvas = window->tabs()->windowAt(window->tabs()->currentIndex());
    canvas->showNormal();
    canvas->resize(canvas->minimumSize());
    settle();
    EXPECT_TRUE(test::saveScreenshot(window->grab(), QStringLiteral("composites_pill_smallest")));
    EXPECT_TRUE(window->tabs()->currentCanvas()->geometry().contains(pill()->geometry()));
    EXPECT_TRUE(pill()->isVisible());
    canvas->resize(test::px(420), test::px(300));
    settle();
    EXPECT_TRUE(test::saveScreenshot(window->grab(), QStringLiteral("composites_pill_narrow")));
    EXPECT_TRUE(window->tabs()->currentCanvas()->geometry().contains(pill()->geometry()));
}

// ---- The Layers panel on a block ----

namespace {

// Frame 1 a drawing of two layers, frame 2 a block of "Walk", frame 3 a drawing; the playhead on frame 1.
class LayersOnABlockTest : public CompositesUiTest {
protected:
    static constexpr int kBlock = 1, kLast = 2;  // frames, from 0

    void SetUp() override {
        CompositesUiTest::SetUp();
        drawings();
        ASSERT_FALSE(greyed());
    }
    void drawings() {
        frames(kLast + 1);
        const auto made = doc->makeComposite({{0, kBlock}}, QStringLiteral("Walk"));
        ASSERT_TRUE(made);
        walk = made.value();
        goTo(0);
        ASSERT_TRUE(doc->addLayer());
        doc->undoStack()->clear();
        settle();
        ASSERT_TRUE(block(0, kBlock).isBlock());
    }
    void goTo(int frame) {
        const auto went = doc->goToFrame(frame);
        ASSERT_TRUE(went || went.error() == EditError::NoChange);
        settle();
    }
    LayerPanel* layers() { return window->findChild<LayerPanel*>(); }
    template <typename T> T* part(const char* name) { return layers()->findChild<T*>(QLatin1String(name)); }
    QTreeView* tree() { return part<QTreeView>("layerTree"); }
    ValueBar* opacity() { return part<ValueBar>("opacityBar"); }
    QLabel* emptyText() { return part<QLabel>("compositeSelectedNote"); }
    // What is drawn on the picture's ground, its first pixel's colour.
    static QRect inkOf(const QImage& picture) {
        QRect out;
        for (int y = 0; y < picture.height(); ++y)
            for (int x = 0; x < picture.width(); ++x)
                if (std::abs(qGray(picture.pixel(x, y)) - qGray(picture.pixel(0, 0))) > 20)
                    out |= QRect(x, y, 1, 1);
        return out;
    }
    // The settings, the buttons and the list, which go together.
    bool greyed() {
        const bool grey = !tree()->isEnabled();
        for (const char* name : {"opacityBar", "blendModeCombo", "lockCheck", "newLayerButton"})
            EXPECT_EQ(part<QWidget>(name)->isEnabled(), !grey) << name;
        return grey;
    }
    // Where a layer's row is, on its name.
    QPoint onRow(int row) {
        const QRect r = tree()->visualRect(tree()->model()->index(row, 0));
        return {r.left() + test::px(120), r.center().y()};
    }
    QStringList layerNames() {
        QStringList out;
        for (int row = 0; row < tree()->model()->rowCount(); ++row)
            out << tree()->model()->index(row, 0).data(Qt::DisplayRole).toString();
        return out;
    }
    bool save(const char* name) { return test::saveScreenshot(window->grab(), QLatin1String(name)); }

    int walk = 0;
};

}

// The settings and buttons are greyed on a block and no layers are listed: "Composite selected" stands in the middle of the list's
// place. On a drawing they are back. No line comes above them, so nothing in the panel moves.
TEST_F(LayersOnABlockTest, LayersAreGreyOnABlock) {
    const QColor accent = Theme::color(Theme::Token::Accent);
    const QRect list = tree()->geometry(), buttons = part<QWidget>("newLayerButton")->geometry();
    EXPECT_TRUE(emptyText()->isHidden());
    EXPECT_TRUE(shows(layers()->grab(list).toImage(), accent));
    EXPECT_TRUE(save("layers_on_a_drawing"));
    const QPoint row = tree()->visualRect(tree()->model()->index(0, 0)).center();
    goTo(kBlock);
    EXPECT_TRUE(greyed());
    EXPECT_TRUE(part<QLabel>("multipleFramesNote")->isHidden());
    EXPECT_FALSE(tree()->isVisible());
    ASSERT_TRUE(emptyText()->isVisible());
    EXPECT_EQ(emptyText()->text(), QStringLiteral("Composite selected"));
    EXPECT_EQ(emptyText()->geometry(), list);
    EXPECT_EQ(part<QWidget>("newLayerButton")->geometry(), buttons);
    const QSize least = tree()->minimumSizeHint().expandedTo(tree()->minimumSize());
    const QSize text(emptyText()->minimumSizeHint().width(), emptyText()->heightForWidth(least.width()));
    EXPECT_EQ(text.expandedTo(least), least) << "the panel can be made as small as before";
    EXPECT_TRUE(save("layers_on_a_block"));

    const QImage shown = layers()->grab(list).toImage();
    EXPECT_FALSE(shows(shown, accent)) << "no row is highlighted";
    const QRect ink = inkOf(shown);
    const int slack = test::px(3);  // letters' side bearings, and the room under the line for descenders
    EXPECT_NEAR(ink.center().x(), shown.rect().center().x(), slack);
    EXPECT_NEAR(ink.center().y(), shown.rect().center().y(), slack);
    EXPECT_LT(ink.height(), QFontMetrics(emptyText()->font()).height()) << "one line, and nothing else drawn";

    click(layers()->childAt(list.topLeft() + row), row);
    click(part<QWidget>("lockCheck"), QPoint(4, 4));
    pressOn(part<QWidget>("newLayerButton"));
    EXPECT_EQ(doc->undoStack()->count(), 0);
    EXPECT_EQ(toasts(), QStringList()) << "nothing was even refused";
    goTo(kLast);
    EXPECT_FALSE(greyed());
    EXPECT_TRUE(tree()->isVisible());
    EXPECT_TRUE(emptyText()->isHidden());
    EXPECT_EQ(tree()->geometry(), list);
    EXPECT_TRUE(shows(layers()->grab(list).toImage(), accent));
}

// Back on the drawing left for a block, its rows are as they were: those chosen, the folders open and shut, and the list's place, though
// the current layer is scrolled out of sight. Choosing a layer after that shows its row as ever.
TEST_F(LayersOnABlockTest, RowsComeBackAsTheyWere) {
    for (int i = 0; i < 20; ++i)
        ASSERT_TRUE(doc->addLayer());
    ASSERT_TRUE(doc->addFolder());
    const LayerId open = doc->currentLayerId();
    ASSERT_TRUE(doc->addFolder());
    const LayerId shut = doc->currentLayerId();
    settle();
    const auto* model = layers()->findChild<LayerTreeModel*>();
    const auto isOpen = [&](LayerId id) { return tree()->isExpanded(model->indexOf(id)); };
    tree()->setExpanded(model->indexOf(open), true);
    tree()->setExpanded(model->indexOf(shut), false);
    const LayerId current = model->layerAt(model->index(3, 0)), other = model->layerAt(model->index(5, 0));
    doc->setCurrentLayer(current);
    layers()->selectLayers({current, other});
    QScrollBar* bar = tree()->verticalScrollBar();
    ASSERT_GT(bar->maximum(), 0);
    bar->setValue(bar->maximum() - 1);
    settle();
    const int place = bar->value();
    ASSERT_FALSE(tree()->visualRect(model->indexOf(current)).intersects(tree()->viewport()->rect()));

    const auto check = [&](const char* how) {
        SCOPED_TRACE(how);
        ASSERT_TRUE(tree()->isVisible() && tree()->isEnabled());
        EXPECT_EQ(layers()->selectedLayers(), std::vector<LayerId>({current, other}));
        EXPECT_EQ(tree()->selectionModel()->selectedRows().size(), 2);
        EXPECT_EQ(doc->currentLayerId(), current);
        EXPECT_TRUE(isOpen(open));
        EXPECT_FALSE(isOpen(shut));
        EXPECT_EQ(bar->value(), place);
    };
    goTo(kBlock);
    ASSERT_FALSE(tree()->isVisible());
    goTo(0);
    check("stepped there and back");
    goTo(kBlock);
    ASSERT_TRUE(doc->openComposite(walk));
    settle();
    ASSERT_TRUE(doc->closeComposite());
    settle();
    goTo(kLast);
    goTo(kBlock);
    goTo(0);
    EXPECT_EQ(layers()->selectedLayers(), std::vector<LayerId>({current})) << "by way of another drawing, as from one drawing to another";

    layers()->selectLayers({current, other});
    bar->setValue(place);
    goTo(kBlock);
    goTo(0);
    check("once more");
    doc->setCurrentLayer(model->layerAt(model->index(2, 0)));
    settle();
    EXPECT_TRUE(tree()->visualRect(model->index(2, 0)).intersects(tree()->viewport()->rect()));
}

// Two canvases number their layers alike: the rows left on one aren't put back on the other's drawing.
TEST_F(LayersOnABlockTest, EachCanvasHasItsOwnRows) {
    window->newDocument();
    settle();
    doc = window->tabs()->currentDocument();
    drawings();
    const LayerId top = doc->currentLayerId(), under = doc->frameLayers().front();
    ASSERT_NE(top, under);
    goTo(kBlock);
    window->tabs()->selectPreviousTab();
    settle();
    Document* first = window->tabs()->currentDocument();
    ASSERT_NE(first, doc);
    ASSERT_EQ(first->currentLayerId(), top);
    layers()->selectLayers({top, under});
    ASSERT_EQ(layers()->selectedLayers().size(), 2u);
    ASSERT_TRUE(first->goToFrame(kBlock));
    settle();
    window->tabs()->selectNextTab();
    settle();
    ASSERT_EQ(window->tabs()->currentDocument(), doc);
    goTo(0);
    ASSERT_EQ(doc->currentLayerId(), top);
    EXPECT_EQ(layers()->selectedLayers(), std::vector<LayerId>({top}));
}

// "Multiple frames selected" is for several selected frames alone, a block among them or not, and stands in place of a block's note.
TEST_F(LayersOnABlockTest, SeveralFramesKeepTheirNote) {
    auto* note = part<QLabel>("multipleFramesNote");
    const auto choose = [&](int first, int last) {
        click(strip(), strip()->cellRect(0, first).center());
        if (last != first)
            click(strip(), strip()->cellRect(0, last).center(), Qt::ShiftModifier);
        settle();
    };
    choose(kBlock, kBlock);
    EXPECT_TRUE(greyed());
    EXPECT_TRUE(note->isHidden());
    EXPECT_TRUE(emptyText()->isVisible());
    choose(0, kBlock);
    ASSERT_TRUE(doc->animation().track()->onBlock());
    EXPECT_TRUE(greyed());
    EXPECT_TRUE(note->isVisible());
    EXPECT_TRUE(emptyText()->isHidden()) << "though the playhead is on the block";
    EXPECT_FALSE(tree()->isVisible());
    EXPECT_TRUE(save("layers_several_frames"));
    choose(kBlock, kBlock);
    EXPECT_TRUE(greyed()) << "still on the block";
    EXPECT_TRUE(note->isHidden());
    EXPECT_TRUE(emptyText()->isVisible());
    choose(kLast, kLast);
    EXPECT_FALSE(greyed());
    EXPECT_TRUE(note->isHidden());
    EXPECT_TRUE(tree()->isVisible());
}

// Every way onto a block and off it.
TEST_F(LayersOnABlockTest, EveryWayOntoABlockGreys) {
    goTo(kBlock);
    ASSERT_TRUE(greyed());
    ASSERT_TRUE(doc->openComposite(walk));
    EXPECT_FALSE(greyed()) << "inside it";
    ASSERT_TRUE(doc->closeComposite());
    EXPECT_TRUE(greyed()) << "back on its block";

    ASSERT_TRUE(doc->addTrack());
    EXPECT_FALSE(greyed()) << "the new track has no block";
    ASSERT_TRUE(doc->goToCell(0, kBlock));
    EXPECT_TRUE(greyed()) << "the first track again";
    ASSERT_TRUE(doc->goToBeat(0));
    EXPECT_FALSE(greyed()) << "the playhead moved off";
    ASSERT_TRUE(doc->goToBeat(kBlock));
    EXPECT_TRUE(greyed()) << "and on";

    window->newDocument();
    settle();
    Document* second = window->tabs()->currentDocument();
    ASSERT_NE(second, doc);
    EXPECT_FALSE(greyed()) << "another canvas";
    window->tabs()->selectPreviousTab();
    settle();
    ASSERT_EQ(window->tabs()->currentDocument(), doc);
    EXPECT_TRUE(greyed()) << "this one again";

    ASSERT_TRUE(doc->breakApart(0, kBlock));
    EXPECT_FALSE(greyed()) << "broken apart";
    doc->undoStack()->undo();
    EXPECT_TRUE(greyed()) << "undone";
    ASSERT_TRUE(doc->deleteComposites({walk}));
    EXPECT_FALSE(greyed()) << "the composite deleted";
    doc->undoStack()->undo();
    EXPECT_TRUE(greyed()) << "undone";

    ASSERT_TRUE(doc->goToCell(0, kLast));
    ASSERT_FALSE(greyed());
    ASSERT_TRUE(doc->makeComposite({{0, kLast}}, QStringLiteral("Run")));
    EXPECT_TRUE(greyed()) << "the frame made one";
    doc->undoStack()->undo();
    EXPECT_FALSE(greyed()) << "undone";
    doc->undoStack()->redo();
    EXPECT_TRUE(greyed()) << "redone";

    ASSERT_TRUE(doc->goToCell(0, 0));
    popup();
    click(list()->viewport(), row(QStringLiteral("Walk")));
    settle();
    EXPECT_FALSE(greyed()) << "a composite picked in the list, the frame still a drawing";
}

// A file saved on a block opens on it.
TEST_F(LayersOnABlockTest, AFileOnABlockOpensGrey) {
    QTemporaryDir folder;
    const QString path = folder.filePath(QStringLiteral("walk.doodle"));
    goTo(kBlock);
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(doc->content(), path));
    goTo(0);
    ASSERT_FALSE(greyed());
    ASSERT_TRUE(window->files()->openFile(path));
    settle();
    const Document* opened = window->tabs()->currentDocument();
    ASSERT_NE(opened, doc);
    ASSERT_TRUE(opened->animation().track()->onBlock());
    EXPECT_TRUE(greyed());
    EXPECT_TRUE(emptyText()->isVisible());
}

// While it plays the panel stays as it was when Play was pressed, though Play itself may move the playhead first; on stop it is the
// frame's it stopped on.
TEST_F(LayersOnABlockTest, PlayingLeavesTheLayersBe) {
    struct Way {
        const char* how;
        int from, playFirst;
        bool grey;
    };
    for (const Way& way : {Way{"from a drawing", 0, 0, false}, Way{"from a block", kBlock, 0, true},
                           Way{"from a drawing outside the play range, which starts at the block", 0, kBlock, false}}) {
        SCOPED_TRACE(way.how);
        (void)doc->setPlayRange(way.playFirst, kLast);
        ASSERT_EQ(doc->animation().playFirst(), way.playFirst);
        goTo(way.from);
        ASSERT_EQ(greyed(), way.grey);
        int changes = 0, frames = 0;
        QSet<bool> onBlocks;
        const auto watched = QObject::connect(doc, &Document::animationChanged, layers(), [&] {
            ++frames;
            onBlocks.insert(doc->animation().track()->onBlock());
            changes += greyed() != way.grey;
        });
        window->animation()->togglePlay();
        EXPECT_TRUE(waitFor([&] { return onBlocks.size() == 2 && frames > 4 && doc->animation().track()->onBlock() != way.grey; }));
        EXPECT_EQ(greyed(), way.grey);
        EXPECT_EQ(changes, 0) << "of " << frames;
        QObject::disconnect(watched);
        window->animation()->togglePlay();
        EXPECT_EQ(greyed(), doc->animation().track()->onBlock());
        EXPECT_NE(greyed(), way.grey);
    }
    (void)doc->setPlayRange(0, kBlock);
    ASSERT_TRUE(doc->setPlayback(doc->animation().fps, false));
    goTo(0);
    window->animation()->togglePlay();
    ASSERT_TRUE(waitFor([&] { return !window->animation()->isPlaying(); }));
    EXPECT_TRUE(greyed()) << "it ended by itself, on the block";
}

// Greyed, the list or the opacity bar lets the keyboard go: it isn't passed on to a field, which would take the next keys.
TEST_F(LayersOnABlockTest, GreyedLayersLetTheKeysGo) {
    window->activateWindow();
    settle();
    for (const bool several : {false, true})
        for (QWidget* w : {static_cast<QWidget*>(tree()), static_cast<QWidget*>(opacity())}) {
            SCOPED_TRACE(std::string(several ? "several frames, " : "a block, ") + w->objectName().toStdString());
            goTo(0);
            layers()->setFramesSelected(false);
            w->setFocus();
            ASSERT_TRUE(w->hasFocus());
            if (several)
                layers()->setFramesSelected(true);
            else
                window->command(QStringLiteral("animation.nextFrame"))->trigger();
            EXPECT_TRUE(greyed());
            const QWidget* now = QApplication::focusWidget();
            EXPECT_FALSE(now) << now->metaObject()->className() << " " << now->objectName().toStdString();
        }
}

// A name or an opacity being typed when the panel greys is dropped: nothing is renamed or changed, on the frame left or the block, and
// no refusal shows.
TEST_F(LayersOnABlockTest, TypingEndsOnABlock) {
    window->activateWindow();
    settle();
    const QStringList names = layerNames();
    const auto type = [](QLineEdit* field, const QString& text) {
        ASSERT_TRUE(field && field->hasFocus());
        field->setText(text);
    };
    tree()->edit(tree()->currentIndex());
    const QPointer<QLineEdit> field = tree()->viewport()->findChild<QLineEdit*>();
    type(field, QStringLiteral("Typed"));
    goTo(kBlock);
    EXPECT_TRUE(greyed());
    EXPECT_FALSE(field && field->isVisible());
    EXPECT_EQ(doc->undoStack()->count(), 0);
    EXPECT_EQ(toasts(), QStringList());
    goTo(0);
    EXPECT_EQ(layerNames(), names);

    opacity()->editValue();
    type(opacity()->findChild<QLineEdit*>(), QStringLiteral("40"));
    goTo(kBlock);
    EXPECT_FALSE(opacity()->isEditing());
    EXPECT_EQ(opacity()->value(), 100);
    EXPECT_EQ(doc->undoStack()->count(), 0);
    EXPECT_EQ(toasts(), QStringList());
    goTo(0);
    EXPECT_EQ(opacity()->value(), 100);
}

// Layers held as the frame becomes a block are let go where they were; the opacity bar's drag ends with it, so what is set next is a
// step of its own.
TEST_F(LayersOnABlockTest, DragsEndOnABlock) {
    const QStringList names = layerNames();
    ASSERT_EQ(names.size(), 2);
    QWidget* v = tree()->viewport();
    const QPoint from = onRow(0), to = onRow(1) + QPoint(0, test::px(20));
    mouse(v, QEvent::MouseButtonPress, from);
    for (int i = 1; i <= 8; ++i) {
        const QPointF at = from + (to - from) * i / 8;
        QMouseEvent e(QEvent::MouseMove, at, v->mapToGlobal(at), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(v, &e);
    }
    ASSERT_EQ(v->cursor().shape(), Qt::BitmapCursor);
    goTo(kBlock);
    EXPECT_NE(v->cursor().shape(), Qt::BitmapCursor);
    mouse(v, QEvent::MouseButtonRelease, to);
    goTo(0);
    EXPECT_EQ(layerNames(), names);
    EXPECT_EQ(doc->undoStack()->count(), 0);

    const QPoint middle = opacity()->rect().center();
    mouse(opacity(), QEvent::MouseButtonPress, middle);
    ASSERT_EQ(doc->undoStack()->count(), 1);
    goTo(kBlock);
    mouse(opacity(), QEvent::MouseButtonRelease, middle);
    EXPECT_EQ(doc->undoStack()->count(), 1);
    goTo(0);
    opacity()->setValue(20);
    EXPECT_EQ(doc->undoStack()->count(), 2);
}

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
