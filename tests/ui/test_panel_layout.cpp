#include "ScreenshotSupport.h"
#include "core/options/AppOptions.h"
#include "ui/DocumentTabs.h"
#include "ui/MainWindow.h"
#include "ui/PanelCard.h"

#include <QDockWidget>
#include <QLabel>
#include <QMouseEvent>
#include <QSettings>
#include <QSplitter>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>

#include <gtest/gtest.h>

#include <memory>

using namespace doodlebold;

namespace {

constexpr int kSettleTurns = 20;   // event-loop turns for queued layouts to land
constexpr int kSettleTurnMs = 5;   // how long each of those turns waits, in milliseconds
constexpr int kDragSteps = 10;     // pointer moves in a test drag, so Qt's dock drag would see the way, not a jump
constexpr int kOldLayoutVersion = 1;  // the saveState() version from when panels could be tabbed and floated
const char* const kDocks[] = {"navigatorDock", "colorDock", "toolsDock", "layersDock"};

void settle() {
    for (int i = 0; i < kSettleTurns; ++i) {
        QCoreApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        QThread::msleep(kSettleTurnMs);
    }
}

void mouse(QWidget* target, QEvent::Type type, QPoint global, Qt::MouseButton button, Qt::MouseButtons held) {
    QWidget* receiver = QWidget::mouseGrabber() ? QWidget::mouseGrabber() : target;
    const QPoint local = receiver->mapFromGlobal(global);
    QMouseEvent e(type, QPointF(local), QPointF(global), button, held, Qt::NoModifier);
    QCoreApplication::sendEvent(receiver, &e);
    QCoreApplication::processEvents();
}

void drag(QWidget* from, QPoint globalTo) {
    const QPoint start = from->mapToGlobal(from->rect().center());
    mouse(from, QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
    for (int i = 1; i <= kDragSteps; ++i)
        mouse(from, QEvent::MouseMove, start + (globalTo - start) * i / kDragSteps, Qt::NoButton, Qt::LeftButton);
    mouse(from, QEvent::MouseButtonRelease, globalTo, Qt::LeftButton, Qt::NoButton);
    settle();
}

class PanelLayoutTest : public testing::Test {
protected:
    void SetUp() override {
        QStandardPaths::setTestModeEnabled(true);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir.path());
        test::applyTheme();
        open();
    }
    void TearDown() override {
        window.reset();
        if (Theme::uiSize() != runUiSize) {
            Theme::setUiSize(runUiSize);
            test::applyTheme();
        }
    }
    // Closed, which saves the layout, and opened again at `percent` as the program opens it, as a restart at that UI size.
    void restartAt(int percent) {
        if (window) {
            ASSERT_TRUE(window->close());
            window.reset();
        }
        Theme::setUiSize(percent);
        test::applyTheme();
        window = std::make_unique<MainWindow>();
        window->show();
        settle();
    }
    void open() {
        window = std::make_unique<MainWindow>();
        window->resize(test::px(1400), test::px(900));
        window->show();
        settle();
    }
    QDockWidget* dock(const char* name) const { return window->findChild<QDockWidget*>(QString::fromLatin1(name)); }

    QTemporaryDir settingsDir;
    std::unique_ptr<MainWindow> window;
    const int runUiSize = Theme::uiSize();
};

}

// Feedback: "Remove the ability to drag / drop panels directly from the window." A drag on a docked panel's header, on its
// empty title bar or a double-click there leaves the panel where it is: nothing docks elsewhere, tabs or floats.
TEST_F(PanelLayoutTest, NoDragDocksTabsOrFloatsAPanel) {
    EXPECT_FALSE(window->dockOptions() & QMainWindow::AllowTabbedDocks);
    for (const char* name : kDocks)
        EXPECT_EQ(dock(name)->features(), QDockWidget::NoDockWidgetFeatures) << name;
    QDockWidget* tools = dock("toolsDock");
    const QRect before = tools->geometry();
    const QPoint canvas = window->centralWidget()->mapToGlobal(window->centralWidget()->rect().center());
    drag(tools->findChild<QLabel*>(QStringLiteral("cardTitle")), canvas);
    drag(tools, canvas);
    drag(tools, dock("layersDock")->mapToGlobal(dock("layersDock")->rect().center()));
    const QPoint top = tools->mapToGlobal(QPoint(tools->width() / 2, 1));
    mouse(tools, QEvent::MouseButtonDblClick, top, Qt::LeftButton, Qt::LeftButton);
    mouse(tools, QEvent::MouseButtonRelease, top, Qt::LeftButton, Qt::NoButton);
    settle();
    EXPECT_FALSE(tools->isFloating());
    EXPECT_EQ(tools->geometry(), before);
    for (const char* name : kDocks) {
        EXPECT_TRUE(window->tabifiedDockWidgets(dock(name)).isEmpty()) << name;
        EXPECT_FALSE(dock(name)->isFloating()) << name;
    }
}

// Panels are never tabbed or floated now: a layout saved while they could be, with tabs and a floating panel in it, starts
// as the normal columns.
TEST_F(PanelLayoutTest, OldLayoutStartsAsColumns) {
    QRect start[std::size(kDocks)];
    for (std::size_t i = 0; i < std::size(kDocks); ++i)
        start[i] = dock(kDocks[i])->geometry();
    window->tabifyDockWidget(dock("toolsDock"), dock("layersDock"));
    dock("navigatorDock")->setFloating(true);
    settle();
    const QByteArray old = window->saveState(kOldLayoutVersion);
    window.reset();  // without closing: closing saves the layout
    {
        QSettings s = AppOptions::settings();
        s.setValue(MainWindow::layoutKey(QStringLiteral("layout/state")), old);
    }
    open();
    for (std::size_t i = 0; i < std::size(kDocks); ++i) {
        QDockWidget* d = dock(kDocks[i]);
        EXPECT_TRUE(window->tabifiedDockWidgets(d).isEmpty()) << kDocks[i];
        EXPECT_FALSE(d->isFloating()) << kDocks[i];
        EXPECT_TRUE(d->isVisible()) << kDocks[i];
        EXPECT_EQ(d->geometry(), start[i]) << kDocks[i];
    }
}

namespace {

constexpr int kSizeSlack = 2;      // px: how far Qt's sharing out of a column may put a remembered line from where it was left
constexpr int kTallerBy = 60;      // px: a navigator dragged this much taller than it started
constexpr int kWiderBy = 40;       // px: each column made this much wider than it started
constexpr int kTimelineTallerBy = 40;  // px at 100 %: a timeline dragged this much taller than it started
constexpr int kSmallerUiSize = 75;     // %: the UI size the per-size tests keep a layout at besides 100 %
// px at 100 %: a window resized to this, unlike the 1400 x 900 it opens at, and within the tests' 1920 x 1080 screen at 75 %
constexpr int kResizedWidth = 1500;
constexpr int kResizedHeight = 1000;

// A UI size that isn't `size`, for a layout kept at another size.
int otherUiSize(int size) {
    return size == Theme::kDesignUiSize ? kSmallerUiSize : Theme::kDesignUiSize;
}

int leastHeight(const QDockWidget* d) {
    return d->minimumSizeHint().height();
}

// The line between the navigator and the layers dragged down by dy, as the user would: what the pointer is over at the press
// keeps the mouse.
void dragLineUnderNavigator(QMainWindow* window, int dy) {
    const QRect navigator = window->findChild<QDockWidget*>(QStringLiteral("navigatorDock"))->geometry();
    const QRect layers = window->findChild<QDockWidget*>(QStringLiteral("layersDock"))->geometry();
    const QPoint line(navigator.center().x(), (navigator.bottom() + layers.top()) / 2 + 1);
    QWidget* target = window->childAt(line) ? window->childAt(line) : window;
    const QPoint start = target->mapToGlobal(target->mapFrom(window, line));
    mouse(target, QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
    for (int i = 1; i <= kDragSteps; ++i)
        mouse(target, QEvent::MouseMove, start + QPoint(0, dy * i / kDragSteps), Qt::NoButton, Qt::LeftButton);
    mouse(target, QEvent::MouseButtonRelease, start + QPoint(0, dy), Qt::LeftButton, Qt::NoButton);
    settle();
}
}

// Feedback: "Doodlebold's navigator should start at its minimum available size as a default." The layers take the rest of
// the column, which ends where the colour column does.
TEST_F(PanelLayoutTest, TheNavigatorStartsAtItsLeastHeight) {
    QDockWidget* navigator = dock("navigatorDock");
    EXPECT_EQ(navigator->height(), leastHeight(navigator));
    EXPECT_EQ(dock("layersDock")->geometry().bottom(), dock("toolsDock")->geometry().bottom());
    EXPECT_TRUE(test::saveScreenshot(window->grab(), QStringLiteral("default_panel_layout")));
}

TEST_F(PanelLayoutTest, ResetRestoresNavigator) {
    QDockWidget* navigator = dock("navigatorDock");
    dragLineUnderNavigator(window.get(), kTallerBy);
    ASSERT_GT(navigator->height(), leastHeight(navigator));
    window->command(QStringLiteral("window.resetPanelLayout"))->trigger();
    settle();
    EXPECT_EQ(navigator->height(), leastHeight(navigator));
    EXPECT_EQ(dock("layersDock")->geometry().bottom(), dock("toolsDock")->geometry().bottom());
}

// Feedback: "If the user changes panel sizes, they should be remembered on next start."
TEST_F(PanelLayoutTest, SizesSurviveARestart) {
    QDockWidget* navigator = dock("navigatorDock");
    dragLineUnderNavigator(window.get(), kTallerBy);
    window->resizeDocks({navigator, dock("colorDock")}, {navigator->width() + kWiderBy, dock("colorDock")->width() + kWiderBy},
                        Qt::Horizontal);
    settle();
    QSize left[std::size(kDocks)];
    for (std::size_t i = 0; i < std::size(kDocks); ++i)
        left[i] = dock(kDocks[i])->size();
    ASSERT_TRUE(window->close());
    window.reset();
    open();
    for (std::size_t i = 0; i < std::size(kDocks); ++i) {
        EXPECT_NEAR(dock(kDocks[i])->width(), left[i].width(), kSizeSlack) << kDocks[i];
        EXPECT_NEAR(dock(kDocks[i])->height(), left[i].height(), kSizeSlack) << kDocks[i];
    }
}

// A navigator left at its least height (as it starts) comes back at exactly that height, each time. Before, it came back
// 11 px taller: its column is briefly shorter while the window first opens, and Qt shared the regrowth out among the panels.
TEST_F(PanelLayoutTest, LeastNavigatorComesBack) {
    const int left = dock("navigatorDock")->height();
    ASSERT_EQ(left, leastHeight(dock("navigatorDock")));
    for (int restart = 0; restart < 2; ++restart) {
        ASSERT_TRUE(window->close());
        window.reset();
        open();
        EXPECT_EQ(dock("navigatorDock")->height(), left) << "restart " << restart;
    }
}

TEST_F(PanelLayoutTest, TallerNavigatorComesBack) {
    QDockWidget* navigator = dock("navigatorDock");
    dragLineUnderNavigator(window.get(), kTallerBy);
    const int left = navigator->height();
    ASSERT_GT(left, leastHeight(navigator));
    for (int restart = 0; restart < 2; ++restart) {
        ASSERT_TRUE(window->close());
        window.reset();
        open();
        EXPECT_EQ(dock("navigatorDock")->height(), left) << "restart " << restart;
    }
}

// Panel and window sizes are kept for each UI size: at a size with none of its own (the run's, after a layout was saved at
// another) the panels start at their defaults, the navigator at its least height, while which panels show stays as it was.
TEST_F(PanelLayoutTest, NewUiSizeUsesDefaults) {
    window.reset();  // without closing: the run's size keeps no layout
    restartAt(otherUiSize(runUiSize));
    QDockWidget* navigator = dock("navigatorDock");
    dragLineUnderNavigator(window.get(), test::px(kTallerBy));
    ASSERT_GT(navigator->height(), leastHeight(navigator) + kSizeSlack);
    window->command(QStringLiteral("window.show.colorPanel"))->trigger();
    settle();
    ASSERT_FALSE(window->command(QStringLiteral("window.show.colorPanel"))->isChecked());
    restartAt(runUiSize);
    ASSERT_FALSE(AppOptions::settings().contains(MainWindow::layoutKey(QStringLiteral("layout/state"))));
    EXPECT_EQ(dock("navigatorDock")->height(), leastHeight(dock("navigatorDock"))) << "the default, not the size left";
    EXPECT_FALSE(window->command(QStringLiteral("window.show.colorPanel"))->isChecked()) << "the panel stays hidden";
    EXPECT_FALSE(window->isMaximized());
}

// And the window keeps only whether it was last maximised.
TEST_F(PanelLayoutTest, MaximisedStaysMaximised) {
    window.reset();  // without closing: the run's size keeps no layout
    restartAt(otherUiSize(runUiSize));
    window->showMaximized();
    settle();
    restartAt(runUiSize);
    EXPECT_TRUE(window->windowState() & Qt::WindowMaximized);
}

// Each UI size keeps a layout of its own: the panel and window sizes left at 75 % come back at 75 % after a run at 100 %
// with other sizes, and the 100 % ones at 100 %.
TEST_F(PanelLayoutTest, EachUiSizeGetsItsOwnPanelSizesBack) {
    struct Layout {
        QRect window;
        std::vector<QRect> docks;
        int navigator = 0;
        int timeline = 0;
    };
    const auto leave = [this](int tallerBy, int timelineTallerBy) {
        window->newDocument();
        window->command(QStringLiteral("canvas.showTimeline"))->trigger();
        settle();
        dragLineUnderNavigator(window.get(), test::px(tallerBy));
        auto* splitter = window->findChild<QSplitter*>(QStringLiteral("timelineSplitter"));
        const int timeline = window->tabs()->timelineHeight() + test::px(timelineTallerBy);
        splitter->setSizes({splitter->height() - timeline, timeline});
        emit splitter->splitterMoved(splitter->height() - timeline, 1);  // as a drag of its line ends
        settle();
    };
    const auto now = [this] {
        Layout l{window->geometry(), {}, dock("navigatorDock")->height(), 0};
        for (const char* name : kDocks)
            l.docks.push_back(dock(name)->geometry());
        if (!window->command(QStringLiteral("canvas.showTimeline"))->isChecked()) {
            window->newDocument();
            window->command(QStringLiteral("canvas.showTimeline"))->trigger();
            settle();
        }
        l.timeline = window->tabs()->timelineHeight();
        return l;
    };
    restartAt(kSmallerUiSize);
    window->resize(test::px(kResizedWidth), test::px(kResizedHeight));
    settle();
    leave(kTallerBy, kTimelineTallerBy);
    const Layout atSmaller = now();
    restartAt(Theme::kDesignUiSize);
    leave(2 * kTallerBy, 2 * kTimelineTallerBy);
    const Layout atDesign = now();
    ASSERT_NE(atDesign.navigator, atSmaller.navigator);
    restartAt(kSmallerUiSize);
    const Layout back = now();
    EXPECT_EQ(back.window.size(), atSmaller.window.size());
    for (std::size_t i = 0; i < std::size(kDocks); ++i)
        EXPECT_EQ(back.docks[i].size(), atSmaller.docks[i].size()) << kDocks[i];
    EXPECT_EQ(back.navigator, atSmaller.navigator);
    EXPECT_EQ(back.timeline, atSmaller.timeline);
    restartAt(Theme::kDesignUiSize);
    const Layout designBack = now();
    EXPECT_EQ(designBack.navigator, atDesign.navigator);
    EXPECT_EQ(designBack.timeline, atDesign.timeline);
}

// Which side each column is on is kept whatever the UI size: moved at another size, it is on that side at a size whose own
// layout was saved before.
TEST_F(PanelLayoutTest, MovedColumnStaysMoved) {
    const int other = otherUiSize(runUiSize);
    restartAt(other);
    restartAt(runUiSize);  // the run's size has a layout of its own now, colour and tools on the left
    ASSERT_EQ(window->dockWidgetArea(dock("colorDock")), Qt::LeftDockWidgetArea);
    restartAt(other);
    window->command(QStringLiteral("window.colorToolRight"))->trigger();
    settle();
    restartAt(runUiSize);
    EXPECT_EQ(window->dockWidgetArea(dock("colorDock")), Qt::RightDockWidgetArea);
    EXPECT_EQ(window->dockWidgetArea(dock("toolsDock")), Qt::RightDockWidgetArea);
}

// A layout saved before the navigator's own height was kept: the height Qt restores stands, not the least height.
TEST_F(PanelLayoutTest, MissingHeightKeepsRestored) {
    dragLineUnderNavigator(window.get(), kTallerBy);
    const int left = dock("navigatorDock")->height();
    ASSERT_TRUE(window->close());
    window.reset();
    {
        QSettings s = AppOptions::settings();
        s.remove(MainWindow::layoutKey(QStringLiteral("layout/navigatorHeight")));
    }
    open();
    EXPECT_NEAR(dock("navigatorDock")->height(), left, kSizeSlack);
}

// Found on Windows (2026-12-16): at the window's least size, the tool tray got a pixel less than its scroll area asks for, as each
// dock's least height was a pixel short of its panel's. At that size every panel now gets its whole least height.
TEST_F(PanelLayoutTest, LeastWindowKeepsTheTrayWhole) {
    window->resize(window->minimumSizeHint().expandedTo(window->minimumSize()));
    settle();
    const auto* scroll = window->findChild<QWidget*>(QStringLiteral("toolGridScroll"));
    ASSERT_NE(scroll, nullptr);
    EXPECT_GE(scroll->parentWidget()->height(), scroll->height()) << "the tray holds its scroll area";
    for (const char* name : kDocks) {
        const QWidget* card = dock(name)->widget();
        EXPECT_GE(card->height(), card->minimumSizeHint().height()) << name;
    }
}
