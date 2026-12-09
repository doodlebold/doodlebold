#include "ScreenshotSupport.h"
#include "core/options/AppOptions.h"
#include "ui/MainWindow.h"
#include "ui/PanelCard.h"

#include <QDockWidget>
#include <QLabel>
#include <QMouseEvent>
#include <QSettings>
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
    void open() {
        window = std::make_unique<MainWindow>();
        window->resize(1400, 900);
        window->show();
        settle();
    }
    QDockWidget* dock(const char* name) const { return window->findChild<QDockWidget*>(QString::fromLatin1(name)); }

    QTemporaryDir settingsDir;
    std::unique_ptr<MainWindow> window;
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
TEST_F(PanelLayoutTest, ALayoutWithTabsOrFloatingPanelsFromBeforeStartsAsTheNormalColumns) {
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
        s.setValue(QStringLiteral("layout/state"), old);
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
