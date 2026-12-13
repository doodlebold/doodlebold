#include "core/document/Document.h"
#include "core/input/TabletStats.h"
#include "core/options/AppOptions.h"
#include "core/util/AppIdentity.h"
#include "ui/CanvasView.h"
#include "ui/Theme.h"
#include "ui/WindowFit.h"
#include "ScreenshotSupport.h"

#include <QDialog>
#include <QLabel>
#include <QVBoxLayout>
#include <QGuiApplication>
#include <QScreen>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include <iterator>
#include <vector>

using namespace doodlebold;

// Options › View › UI size: saved, read at the next start (main calls Theme::setUiSize with it), and the canvas's 100 % keeps
// its size whatever it is: Doodlebold draws its interface at the size itself, with no scale factor of Qt's.
namespace {

constexpr int kSmallest = 75;  // %, the listed size that fits the laptop (test_small_display.cpp)
constexpr QSize kCanvasWidget(800, 600);  // widget px

class UiSizeSetting : public testing::Test {
protected:
    void SetUp() override {
        QStandardPaths::setTestModeEnabled(true);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir.path());
    }
    void TearDown() override { app_identity::settings().remove(QStringLiteral("options/uiSize")); }
    static void save(int percent) {
        AppOptions options;
        AppOptions::Values v = options.values();
        v.uiSize = percent;
        options.setValues(v);
    }

    QTemporaryDir settingsDir;
};

}

TEST_F(UiSizeSetting, TheSizesListedAreOneListWithinTheLimits) {
    EXPECT_EQ(std::vector<int>(std::begin(AppOptions::kUiSizes), std::end(AppOptions::kUiSizes)),
              (std::vector<int>{50, 75, 90, 100, 125, 150, 200, 300}));
    EXPECT_EQ(AppOptions::kLeastUiSize, 25);
    EXPECT_EQ(AppOptions::kMostUiSize, 300);
    for (const int percent : AppOptions::kUiSizes) {
        EXPECT_GE(percent, AppOptions::kLeastUiSize);
        EXPECT_LE(percent, AppOptions::kMostUiSize);
    }
    EXPECT_EQ(AppOptions().values().uiSize, 100) << "the default";
    EXPECT_EQ(AppOptions::savedUiSize(), 100);
    EXPECT_EQ(AppOptions::kDefaultUiSize, Theme::kDesignUiSize) << "the default draws the design as it is";
}

TEST_F(UiSizeSetting, TheSizeIsSavedAndReadBack) {
    save(kSmallest);
    EXPECT_EQ(AppOptions().values().uiSize, kSmallest);
    EXPECT_EQ(AppOptions::savedUiSize(), kSmallest);
}

TEST_F(UiSizeSetting, ASizeOutsideTheLimitsIsClamped) {
    app_identity::settings().setValue(QStringLiteral("options/uiSize"), 10);
    EXPECT_EQ(AppOptions::savedUiSize(), AppOptions::kLeastUiSize);
    EXPECT_EQ(AppOptions().values().uiSize, AppOptions::kLeastUiSize);
    app_identity::settings().setValue(QStringLiteral("options/uiSize"), 1000);
    EXPECT_EQ(AppOptions::savedUiSize(), AppOptions::kMostUiSize);
    EXPECT_EQ(AppOptions().values().uiSize, AppOptions::kMostUiSize);
    app_identity::settings().setValue(QStringLiteral("options/uiSize"), 63);
    EXPECT_EQ(AppOptions::savedUiSize(), 63) << "any size within them, not only those listed";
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

    QDialog small;
    small.setMinimumSize(200, 100);
    small.resize(400, 300);
    WindowFit::fit(&small);
    EXPECT_EQ(small.size(), QSize(400, 300)) << "a window that fits is left as it is";
    EXPECT_EQ(small.minimumSize(), QSize(200, 100));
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
