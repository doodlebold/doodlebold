#include "ScreenshotSupport.h"
#include "ui/MainWindow.h"
#include "ui/ValueBar.h"

#include <QDockWidget>
#include <QScreen>
#include <QScrollArea>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>

#include <gtest/gtest.h>

#include <cmath>
#include <memory>

using namespace doodlebold;

// A laptop's 1920 x 1080 panel at 150 % scaling, where Qt sees a 1280 x 720 screen at a device pixel ratio of 1.5, with
// Doodlebold's UI size at 75 % (Options › View), the size that fits it: Doodlebold draws its interface at that size itself. These
// tests run only there, which the offscreen platform makes from a config file, with the UI tests' UI size (run from the source
// folder; ctest runs them so as doodlebold_ui_small_display):
//   QT_QPA_PLATFORM=offscreen:configfile=tests/fixtures/screens/laptop-1280x720-at-150.json DOODLEBOLD_TEST_UI_SIZE=75
//     ./build/tests/doodlebold_ui_tests --gtest_filter='SmallDisplay.*'
// The file gives the screen as Windows does: 1920 x 1080 device px at a logical DPI of 144 over a base of 96, so Qt scales it by
// 1.5 itself. Its "dpr" key would only set the screen's ratio: windows on it would still paint at a ratio of 1.
// Elsewhere they skip. At 100 % they fail: the window is 849 px tall in a 649 px work area.
namespace {

constexpr QSize kLaptopDevicePx{1920, 1080};
constexpr double kLaptopScaling = 1.5;  // Windows' 150 %: device px per logical px at UI size 100 %
constexpr int kFittingUiSize = 75;  // %, the UI size these tests check: a listed size that fits the window on this screen
// What a maximised window leaves of the screen on Windows 11, in device px: the taskbar (72; 672 of the laptop's 720 logical px
// lie above it) and the title bar (34, as the laptop's screenshot shows it). Doodlebold's UI size doesn't scale them.
constexpr int kTaskbarAndTitleBarDevicePx = 72 + 34;

constexpr int kSettleTurns = 20;  // event-loop turns for queued layouts to land
constexpr int kSettleTurnMs = 5;  // how long each of those turns waits, in milliseconds

void settle() {
    for (int i = 0; i < kSettleTurns; ++i) {
        QCoreApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        QThread::msleep(kSettleTurnMs);
    }
}

QSize devicePx(const QScreen* screen) {
    return QSize(int(std::lround(screen->size().width() * screen->devicePixelRatio())),
                 int(std::lround(screen->size().height() * screen->devicePixelRatio())));
}

bool onLaptopScreenAtTheFittingSize() {
    const QScreen* screen = QGuiApplication::primaryScreen();
    return screen && devicePx(screen) == kLaptopDevicePx && Theme::uiSize() == kFittingUiSize &&
           std::abs(screen->devicePixelRatio() - kLaptopScaling) < 1e-6;
}

// The window as it opens maximised on the laptop, with a new canvas.
class SmallDisplay : public testing::Test {
protected:
    void SetUp() override {
        if (!onLaptopScreenAtTheFittingSize())
            GTEST_SKIP() << "needs a 1280 x 720 screen at a ratio of 1.5 (tests/fixtures/screens/laptop-1280x720-at-150.json) "
                            "and DOODLEBOLD_TEST_UI_SIZE=75";
        QStandardPaths::setTestModeEnabled(true);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir.path());
        test::applyTheme();
        // The work area in the window's logical px, rounded down: a part pixel under the taskbar can't be seen whole.
        const QScreen* screen = QGuiApplication::primaryScreen();
        client = QSize(screen->size().width(),
                       int(std::floor((kLaptopDevicePx.height() - kTaskbarAndTitleBarDevicePx) / screen->devicePixelRatio())));
        window = std::make_unique<MainWindow>();
        window->newDocument();
        window->setGeometry(QRect(QPoint(0, 0), client));
        window->show();
        settle();
        window->setGeometry(QRect(QPoint(0, 0), client));  // as the desktop keeps a maximised window: in its work area
        settle();
    }
    QDockWidget* dock(const char* name) const { return window->findChild<QDockWidget*>(QString::fromLatin1(name)); }
    // The part of the window the screen shows: below the client area lie the taskbar and the screen's edge.
    QRect seen() const { return QRect(QPoint(0, 0), client).intersected(window->rect()); }
    // Shown whole, or brought into view by the scroll areas round it.
    bool reachable(QWidget* w) const {
        for (QWidget* p = w->parentWidget(); p; p = p->parentWidget()) {
            QWidget* viewport = p->parentWidget();
            auto* scroll = viewport ? qobject_cast<QScrollArea*>(viewport->parentWidget()) : nullptr;
            if (scroll && scroll->widget() == p) {
                scroll->ensureWidgetVisible(w, 0, 0);
                settle();
            }
        }
        const QRect inWindow(w->mapTo(window.get(), QPoint(0, 0)), w->size());
        return !w->visibleRegion().isEmpty() && seen().contains(inWindow);
    }

    QSize client;
    QTemporaryDir settingsDir;
    std::unique_ptr<MainWindow> window;
};

}

// Feedback, 2026-12-12: "The UI is really big on PCs with smaller displays [...] I cannot see the rest of the brush options."
// At 100 % the window can't be made shorter than its panels' least heights, so on the laptop its bottom lies under the taskbar
// and off the screen. At a UI size of 75 % it fits whole: its least height is 637 px of the 649 left.
TEST_F(SmallDisplay, TheWindowFitsTheScreen) {
    EXPECT_LE(window->minimumSizeHint().height(), client.height());
    EXPECT_LE(window->height(), client.height());
}

TEST_F(SmallDisplay, EveryBrushSettingUnderToolsCanBeReached) {
    for (ValueBar* bar : dock("toolsDock")->findChildren<ValueBar*>()) {
        if (bar->isVisibleTo(window.get())) {
            EXPECT_TRUE(reachable(bar)) << bar->objectName().toStdString() << " can't be reached";
        }
    }
}

TEST_F(SmallDisplay, TheLayerListAndEveryLayerSettingCanBeReached) {
    for (QWidget* w : dock("layersDock")->findChildren<QWidget*>()) {
        if (!w->objectName().isEmpty() && !w->objectName().startsWith(QLatin1String("qt_")) && w->isVisibleTo(window.get())) {
            EXPECT_TRUE(reachable(w)) << w->objectName().toStdString() << " can't be reached";
        }
    }
}

TEST_F(SmallDisplay, EveryPanelsNamedControlCanBeSeen) {
    for (QDockWidget* d : window->findChildren<QDockWidget*>()) {
        if (!d->isVisible())
            continue;
        for (QWidget* w : d->findChildren<QWidget*>()) {
            if (!w->objectName().isEmpty() && !w->objectName().startsWith(QLatin1String("qt_")) && w->isVisibleTo(window.get())) {
                EXPECT_TRUE(reachable(w)) << d->objectName().toStdString() << " › " << w->objectName().toStdString() << " can't be seen";
            }
        }
    }
}
