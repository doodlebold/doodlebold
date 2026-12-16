#include "core/document/Document.h"
#include "core/input/TabletStats.h"
#include "core/options/AppOptions.h"
#include "core/util/AppIdentity.h"
#include "ui/CanvasView.h"
#include "ui/Theme.h"
#include "ui/UiSize.h"
#include "ui/WindowFit.h"
#include "ui/MainWindow.h"
#include "ScreenshotSupport.h"

#include <QDialog>
#include <QLabel>
#include <QMenu>
#include <QMenuBar>
#include <QVBoxLayout>
#include <QGuiApplication>
#include <QScreen>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include <cstdlib>
#include <iterator>
#include <vector>

using namespace doodlebold;

// Options › View › UI size: saved, read at the next start (main calls Theme::setUiSize with it), and the canvas's 100 % keeps
// its size whatever it is: Doodlebold draws its interface at the size itself, with no scale factor of Qt's.
namespace {

constexpr int kSmallest = 75;  // %, the listed size that fits the laptop (test_small_display.cpp)
constexpr QSize kCanvasWidget(800, 600);  // widget px
constexpr int kSettleTurns = 12;  // event-loop turns for a window's queued layouts to land, as tools/screen_fit.py gives them

class UiSizeSetting : public testing::Test {
protected:
    void SetUp() override {
        QStandardPaths::setTestModeEnabled(true);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir.path());
    }
    void TearDown() override {
        app_identity::settings().remove(QStringLiteral("options/uiSize"));
        app_identity::settings().remove(QStringLiteral("options/automaticUiSize"));
    }
    static void save(int percent) {
        AppOptions options;
        AppOptions::Values v = options.values();
        v.automaticUiSize = false;
        v.uiSize = percent;
        options.setValues(v);
    }

    QTemporaryDir settingsDir;
};

}

TEST_F(UiSizeSetting, TheSizesListedAreOneListWithinTheLimits) {
    EXPECT_EQ(std::vector<int>(std::begin(AppOptions::kUiSizes), std::end(AppOptions::kUiSizes)),
              (std::vector<int>{50, 75, 90, 100, 125, 150, 200, 300}));
    EXPECT_EQ(AppOptions::kLeastUiSize, 50) << "the smallest listed size";
    EXPECT_EQ(AppOptions::kMostUiSize, 300);
    for (const int percent : AppOptions::kUiSizes) {
        EXPECT_GE(percent, AppOptions::kLeastUiSize);
        EXPECT_LE(percent, AppOptions::kMostUiSize);
    }
    EXPECT_TRUE(AppOptions().values().automaticUiSize) << "the default: picked from the screen";
    EXPECT_EQ(AppOptions::savedFixedUiSize(), std::nullopt);
    EXPECT_EQ(AppOptions::kDefaultUiSize, Theme::kDesignUiSize) << "the default draws the design as it is";
}

TEST_F(UiSizeSetting, TheSizeIsSavedAndReadBack) {
    save(kSmallest);
    EXPECT_EQ(AppOptions().values().uiSize, kSmallest);
    EXPECT_EQ(AppOptions::savedFixedUiSize(), kSmallest);
}

TEST_F(UiSizeSetting, ASizeOutsideTheLimitsIsClamped) {
    app_identity::settings().setValue(QStringLiteral("options/automaticUiSize"), false);
    app_identity::settings().setValue(QStringLiteral("options/uiSize"), 10);
    EXPECT_EQ(AppOptions::savedFixedUiSize(), AppOptions::kLeastUiSize);
    EXPECT_EQ(AppOptions().values().uiSize, AppOptions::kLeastUiSize);
    app_identity::settings().setValue(QStringLiteral("options/uiSize"), 1000);
    EXPECT_EQ(AppOptions::savedFixedUiSize(), AppOptions::kMostUiSize);
    EXPECT_EQ(AppOptions().values().uiSize, AppOptions::kMostUiSize);
    app_identity::settings().setValue(QStringLiteral("options/uiSize"), 63);
    EXPECT_EQ(AppOptions::savedFixedUiSize(), 63) << "any size within them, not only those listed";
}

// The canvas is not drawn at the UI size: at 100 % zoom one canvas pixel is one widget pixel at any UI size, so a canvas shown at
// 100 % is as large on the screen as before.
TEST_F(UiSizeSetting, TheCanvasKeepsItsFullZoomSizeWhateverTheUiSize) {
    TabletStats stats;
    Document doc(QSize(4000, 3000), Qt::white);
    CanvasView canvas(&doc, &stats);
    canvas.resize(kCanvasWidget);
    canvas.actualPixels();
    EXPECT_DOUBLE_EQ(canvas.zoom(), 1.0);
    EXPECT_DOUBLE_EQ(canvas.visibleDocumentArea().boundingRect().width(), kCanvasWidget.width()) << "at UI size " << Theme::uiSize();
}

// A window opens within its screen's work area: at a large UI size on a small screen, a dialog's opening size or a least size set
// by hand could be larger than the screen (the test screen is 1920 x 1080).
TEST(WindowFit, AWindowLargerThanTheScreenOpensWithinIt) {
    const QSize area = QGuiApplication::primaryScreen()->availableGeometry().size();
    QDialog big;
    big.setMinimumSize(area + QSize(100, 100));
    big.resize(area + QSize(300, 200));
    WindowFit::fit(&big);
    EXPECT_LE(big.width(), area.width());
    EXPECT_LE(big.height(), area.height());
    EXPECT_EQ(big.minimumSize(), area) << "a least size set by hand, lowered to the work area";

    QDialog smallDialog;
    smallDialog.setMinimumSize(200, 100);
    smallDialog.resize(400, 300);
    WindowFit::fit(&smallDialog);
    EXPECT_EQ(smallDialog.size(), QSize(400, 300)) << "a window that fits is left as it is";
    EXPECT_EQ(smallDialog.minimumSize(), QSize(200, 100));
}

TEST(WindowFit, EveryWindowShownIsFitted) {
    test::applyTheme();  // installs it, as Theme::apply does in the program
    const QSize area = QGuiApplication::primaryScreen()->availableGeometry().size();
    QDialog big;
    big.resize(area * 2);
    big.show();
    QCoreApplication::processEvents();
    EXPECT_LE(big.width(), area.width());
    EXPECT_LE(big.height(), area.height());
}

// Qt gives a window its least height without its text's wrapping: made as narrow as it goes, wrapped text was cut short.
TEST(WindowFit, AWindowMadeNarrowGrowsTallerToShowItsWrappedText) {
    QDialog dialog;
    auto* layout = new QVBoxLayout(&dialog);
    auto* text = new QLabel(QStringLiteral("A paragraph long enough to wrap onto several lines once the window is made narrow, as the "
                                           "recovery dialog's introduction is."));
    text->setWordWrap(true);
    layout->addWidget(text);
    dialog.show();
    dialog.resize(dialog.minimumSizeHint());
    QCoreApplication::processEvents();
    EXPECT_GE(text->height(), text->heightForWidth(text->width())) << "the whole text shows";
}

// A least size its contents need stays: lowered further, they would be squeezed and cut off. That window doesn't fit this screen at
// this UI size.
TEST(WindowFit, AWindowsContentsKeepTheRoomTheyNeed) {
    const QSize area = QGuiApplication::primaryScreen()->availableGeometry().size();
    QDialog dialog;
    auto* layout = new QVBoxLayout(&dialog);
    auto* content = new QWidget;
    content->setMinimumSize(area.width() / 2, area.height() + 50);
    layout->addWidget(content);
    dialog.setMinimumSize(area + QSize(100, 100));  // set by hand, beyond the screen
    dialog.resize(dialog.minimumSize());
    WindowFit::fit(&dialog);
    EXPECT_EQ(dialog.minimumWidth(), area.width()) << "lowered to the work area across, where the contents allow";
    EXPECT_GE(dialog.minimumHeight(), layout->totalMinimumSize().height()) << "kept up and down, where they don't";
    EXPECT_GE(dialog.height(), layout->totalMinimumSize().height());
}

// Automatic, on the common screens tools/screen_fit.py checks (the logical work area a 48 px taskbar leaves, and the screen): the
// largest listed size whose main window and title bar fit, and no more than 100 % until a screen is taller than 1440 px.
TEST(AutomaticUiSize, PicksTheLargestSizeThatFitsUpTo100PercentOnAllButLargeScreens) {
    struct Screen {
        QSize work, screen;
        int expected;
    };
    for (const Screen& s : {Screen{{1280, 672}, {1280, 720}, 75},  // a 1080p laptop at 150 % (test_small_display.cpp)
                            Screen{{1366, 720}, {1366, 768}, 75}, Screen{{1440, 852}, {1440, 900}, 90},
                            Screen{{1536, 816}, {1536, 864}, 90},  // 1080p at 125 %
                            Screen{{1920, 1032}, {1920, 1080}, 100}, Screen{{1707, 912}, {1707, 960}, 100},  // 1440p at 150 %
                            Screen{{2048, 1104}, {2048, 1152}, 100},  // 1440p at 125 %: 125 % would fit
                            Screen{{2560, 1392}, {2560, 1440}, 100}, Screen{{2560, 1552}, {2560, 1600}, 100},
                            Screen{{1920, 1152}, {1920, 1200}, 100},  // a 2400p panel at 200 %
                            Screen{{3840, 2112}, {3840, 2160}, 150}, Screen{{800, 400}, {800, 448}, 50}})
        EXPECT_EQ(ui_size::automatic(s.work, s.screen), s.expected) << s.screen.width() << " x " << s.screen.height();
}

// The rule's table of the main window's least sizes holds: the window never needs more at a listed size.
TEST(AutomaticUiSize, TheMainWindowNeverNeedsMoreThanTheRuleCountsOn) {
    QStandardPaths::setTestModeEnabled(true);
    QTemporaryDir settings;
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
    const int before = Theme::uiSize();
    for (std::size_t i = 0; i < std::size(AppOptions::kUiSizes); ++i) {
        Theme::setUiSize(AppOptions::kUiSizes[i]);
        test::applyTheme();
        MainWindow window;
        window.newDocument();
        window.show();
        for (int turn = 0; turn < kSettleTurns; ++turn) {  // its panels settle over a few turns, as the program's do as it opens
            QCoreApplication::processEvents();
            QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        }
        const QSize least = window.minimumSizeHint().expandedTo(window.minimumSize());
        EXPECT_LE(least.width(), ui_size::kMainWindowLeast[i].width()) << AppOptions::kUiSizes[i] << " %";
        EXPECT_LE(least.height(), ui_size::kMainWindowLeast[i].height()) << AppOptions::kUiSizes[i] << " %";
    }
    Theme::setUiSize(before);
    test::applyTheme();
}

// Each menu opens at its item in the menu bar at any UI size: drawn by Doodlebold, with no scale factor of Qt's, a popup's place
// is the item's (with Qt's scale factor, Qt's Wayland plugin placed menus at their item ÷ the factor).
TEST(UiSizeMenus, EveryMenuOpensAtItsItem) {
    QStandardPaths::setTestModeEnabled(true);
    QTemporaryDir settings;
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
    test::applyTheme();
    MainWindow window;
    window.resize(test::px(1400), test::px(900));
    window.show();
    for (int turn = 0; turn < kSettleTurns; ++turn)
        QCoreApplication::processEvents();
    QMenuBar* bar = window.menuBar();
    int menus = 0;
    for (QAction* item : bar->actions()) {
        if (!item->menu() || !item->isVisible())
            continue;
        bar->setActiveAction(item);
        for (int turn = 0; turn < kSettleTurns; ++turn)
            QCoreApplication::processEvents();
        QMenu* menu = item->menu();
        ASSERT_TRUE(menu->isVisible()) << item->text().toStdString();
        const QPoint at = bar->mapToGlobal(bar->actionGeometry(item).bottomLeft());
        // Within a few px of the item's bottom left: the menu's own frame and shadow margins, at the UI size.
        EXPECT_LE(std::abs(menu->x() - at.x()), test::px(8)) << item->text().toStdString();
        EXPECT_LE(std::abs(menu->y() - at.y()), test::px(8)) << item->text().toStdString();
        menu->hide();
        ++menus;
    }
    EXPECT_GT(menus, 5);
}
