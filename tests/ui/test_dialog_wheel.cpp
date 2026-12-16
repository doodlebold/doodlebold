#include "RealWheel.h"
#include "ScreenshotSupport.h"

#include "core/tools/FixedTool.h"
#include "core/tools/ToolBox.h"
#include "core/tools/ToolBoxStore.h"
#include "ui/JpegQualityDialog.h"
#include "ui/MainWindow.h"
#include "ui/ValueBar.h"

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QFile>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSlider>
#include <QSpinBox>
#include <QStandardPaths>
#include <QStyle>
#include <QStyleOptionSpinBox>
#include <QTemporaryDir>
#include <QVBoxLayout>

#include <gtest/gtest.h>

#include <memory>

using namespace doodlebold;

namespace {

// Room above, between and below the settings, px: enough that the page scrolls from each of them.
constexpr int kRoomBetween = 200;
constexpr int kRoomBelow = 2000;
constexpr QSize kWindowSize(300, 300);

// A page of settings in a scroll area, in a dialog or in a plain window, as Options and the docks hold them.
class SettingsPage {
public:
    explicit SettingsPage(bool dialog) : m_window(dialog ? new QDialog : new QWidget) {
        auto* page = new QWidget;
        auto* rows = new QVBoxLayout(page);
        spin = new QSpinBox;
        spin->setValue(kStart);
        decimal = new QDoubleSpinBox;
        decimal->setValue(kStart);
        combo = new QComboBox;
        combo->addItems({QStringLiteral("One"), QStringLiteral("Two"), QStringLiteral("Three")});
        combo->setCurrentIndex(1);
        slider = new QSlider(Qt::Horizontal);
        slider->setRange(0, 2 * kStart);
        slider->setValue(kStart);
        bar = new ValueBar;
        bar->setRange(0, 2 * kStart);
        bar->setValue(kStart);
        quality = new QualityBar(kStart);
        rows->addSpacing(kRoomBetween);
        for (QWidget* setting : settings()) {
            rows->addWidget(setting);
            rows->addSpacing(kRoomBetween);
        }
        rows->addSpacing(kRoomBelow);
        scroll = new QScrollArea;
        scroll->setWidgetResizable(true);
        scroll->setWidget(page);
        auto* layout = new QVBoxLayout(m_window.get());
        layout->addWidget(scroll);
        m_window->resize(kWindowSize);
        m_window->show();
        QCoreApplication::processEvents();
    }

    std::vector<QWidget*> settings() const { return {spin, decimal, combo, slider, bar, quality}; }
    // The page scrolled to put `setting` near its top, with the page still able to scroll down.
    void bringUp(QWidget* setting) {
        scroll->verticalScrollBar()->setValue(setting->mapTo(scroll->widget(), QPoint()).y() - kRoomBetween / 2);
        QCoreApplication::processEvents();
    }
    int scrolled() const { return scroll->verticalScrollBar()->value(); }
    bool unchanged() const {
        return spin->value() == kStart && decimal->value() == kStart && combo->currentIndex() == 1 && slider->value() == kStart &&
               bar->value() == kStart && quality->value() == kStart;
    }

    static constexpr int kStart = 50;
    QScrollArea* scroll = nullptr;
    QSpinBox* spin = nullptr;
    QDoubleSpinBox* decimal = nullptr;
    QComboBox* combo = nullptr;
    QSlider* slider = nullptr;
    ValueBar* bar = nullptr;
    QualityBar* quality = nullptr;

private:
    std::unique_ptr<QWidget> m_window;
};

std::string nameOf(const QWidget* w) {
    return w->metaObject()->className();
}

class DialogWheel : public testing::Test {
protected:
    void SetUp() override {
        if (!test::kCanTurnTheWheel)
            GTEST_SKIP() << "Qt before 6.8 has no way in for a wheel from the window system";
        test::applyTheme();
    }
};

}

// Round 5 (2026-12-15): "The mouse wheel over a setting in a dialog changes it while scrolling the dialog (seen in Options)". Qt
// gives a spin box under the pointer the keyboard's focus with the wheel itself, so the guard took it for one the user had
// clicked into and let it take the wheel.
TEST_F(DialogWheel, TheWheelOverASettingScrollsThePageAndLeavesTheSettingAndTheFocus) {
    const std::size_t count = SettingsPage(true).settings().size();
    for (std::size_t i = 0; i < count; ++i) {
        SettingsPage dialog(true);
        QWidget* setting = dialog.settings()[i];
        dialog.bringUp(setting);
        const int was = dialog.scrolled();
        test::turnWheel(setting);
        EXPECT_TRUE(dialog.unchanged()) << nameOf(setting);
        EXPECT_GT(dialog.scrolled(), was) << nameOf(setting);
        EXPECT_FALSE(setting->hasFocus()) << nameOf(setting) << ": the wheel gives no focus";
    }
}

// The wheel over a spin box's arrows lands on the spin box itself, not on its text.
TEST_F(DialogWheel, TheWheelOverASpinBoxsArrowsScrollsThePage) {
    SettingsPage dialog(true);
    dialog.bringUp(dialog.spin);
    QStyleOptionSpinBox option;
    option.initFrom(dialog.spin);
    const QRect up = dialog.spin->style()->subControlRect(QStyle::CC_SpinBox, &option, QStyle::SC_SpinBoxUp, dialog.spin);
    const int was = dialog.scrolled();
    test::turnWheel(dialog.spin, up.center());
    EXPECT_TRUE(dialog.unchanged());
    EXPECT_GT(dialog.scrolled(), was);
}

// In a dialog even a setting the user clicked into lets the page scroll: the wheel never changes a setting there.
TEST_F(DialogWheel, AFocusedSettingPassesTheWheelOnToo) {
    const std::size_t count = SettingsPage(true).settings().size();
    for (std::size_t i = 0; i < count; ++i) {
        SettingsPage dialog(true);
        QWidget* setting = dialog.settings()[i];
        dialog.bringUp(setting);
        setting->setFocus(Qt::MouseFocusReason);
        const int was = dialog.scrolled();
        test::turnWheel(setting);
        EXPECT_TRUE(dialog.unchanged()) << nameOf(setting);
        EXPECT_GT(dialog.scrolled(), was) << nameOf(setting);
    }
}

// A touchpad's scroll comes in phases, and Qt sends a gesture's later steps to the widget that took its first.
TEST_F(DialogWheel, ATouchpadScrollThatStartsOverASettingScrollsThePage) {
    SettingsPage dialog(true);
    QWidget* page = dialog.scroll->widget();
    const auto besideTheSpinBox = [&] { return QPoint(1, dialog.spin->mapTo(page, dialog.spin->rect().center()).y()); };
    dialog.bringUp(dialog.spin);
    int was = dialog.scrolled();
    test::turnWheel(dialog.spin, -test::kWheelNotch, Qt::ScrollBegin);
    EXPECT_GT(dialog.scrolled(), was);
    was = dialog.scrolled();
    test::turnWheel(dialog.spin, -test::kWheelNotch, Qt::ScrollUpdate);
    EXPECT_GT(dialog.scrolled(), was);
    was = dialog.scrolled();
    test::turnWheel(page, besideTheSpinBox(), -test::kWheelNotch, Qt::ScrollUpdate);
    EXPECT_GT(dialog.scrolled(), was) << "off the setting, the gesture goes on scrolling";
    test::turnWheel(page, besideTheSpinBox(), 0, Qt::ScrollEnd);
    EXPECT_TRUE(dialog.unchanged());

    // Started beside it, the gesture belongs to the page, and passing over the setting changes nothing.
    dialog.bringUp(dialog.spin);
    test::turnWheel(page, besideTheSpinBox(), -test::kWheelNotch, Qt::ScrollBegin);
    was = dialog.scrolled();
    test::turnWheel(dialog.spin, -test::kWheelNotch, Qt::ScrollUpdate);
    EXPECT_GT(dialog.scrolled(), was);
    test::turnWheel(dialog.spin, 0, Qt::ScrollEnd);
    EXPECT_TRUE(dialog.unchanged());
}

// Outside dialogs too the wheel gives a setting no focus, so one it only passes over lets the panel scroll (round 5: the guard's
// rule of 2026-11-22 had been undone by the focus Qt gives).
TEST_F(DialogWheel, OutsideADialogTheWheelOverASettingScrollsThePanelAndGivesNoFocus) {
    const std::size_t count = SettingsPage(false).settings().size();
    for (std::size_t i = 0; i < count; ++i) {
        SettingsPage window(false);
        QWidget* setting = window.settings()[i];
        window.bringUp(setting);
        const int was = window.scrolled();
        test::turnWheel(setting);
        EXPECT_TRUE(window.unchanged()) << nameOf(setting);
        EXPECT_GT(window.scrolled(), was) << nameOf(setting);
        EXPECT_FALSE(setting->hasFocus()) << nameOf(setting);
    }
}

// Outside dialogs the rule of 2026-11-22 stands: a spin box the user clicked into takes the wheel.
TEST_F(DialogWheel, OutsideADialogAFocusedSpinBoxStillTakesTheWheel) {
    SettingsPage window(false);
    window.bringUp(window.spin);
    window.spin->setFocus(Qt::MouseFocusReason);
    test::turnWheel(window.spin);
    EXPECT_EQ(window.spin->value(), SettingsPage::kStart - 1);
}

namespace {

class DockWheel : public testing::Test {
protected:
    void SetUp() override {
        if (!test::kCanTurnTheWheel)
            GTEST_SKIP() << "Qt before 6.8 has no way in for a wheel from the window system";
        QStandardPaths::setTestModeEnabled(true);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir.path());
        test::applyTheme();
        QFile::remove(ToolBoxStore::defaultPath());
        window = std::make_unique<MainWindow>();
        window->resize(test::px(kWindowWidth), test::px(kWindowHeight));
        window->newDocument();  // before show(): the offscreen platform cannot paint a canvas added to a visible window
        window->show();
        QCoreApplication::processEvents();
    }
    void TearDown() override { QFile::remove(ToolBoxStore::defaultPath()); }

    // Wide enough that the timeline's bar shows its Rate field rather than folding it.
    static constexpr int kWindowWidth = 1400;
    static constexpr int kWindowHeight = 900;
    QTemporaryDir settingsDir;
    std::unique_ptr<MainWindow> window;
};

}

// The Text tool's Size box, in the tools panel.
TEST_F(DockWheel, TheWheelOverTheTextToolsSizeLeavesIt) {
    window->tools()->setFixedTool(FixedTool::Text);
    QCoreApplication::processEvents();
    auto* size = window->findChild<QDoubleSpinBox*>(QStringLiteral("textSize"));
    ASSERT_TRUE(size && size->isVisible());
    const double was = size->value();
    test::turnWheel(size);
    EXPECT_EQ(size->value(), was);
    EXPECT_FALSE(size->hasFocus());
}

// The timeline's Rate field, in its bottom bar.
TEST_F(DockWheel, TheWheelOverTheTimelinesRateLeavesIt) {
    window->command(QStringLiteral("canvas.showTimeline"))->trigger();
    QCoreApplication::processEvents();
    auto* rate = window->findChild<QDoubleSpinBox*>(QStringLiteral("timelineRate"));
    ASSERT_TRUE(rate && rate->isVisible());
    const double was = rate->value();
    test::turnWheel(rate);
    EXPECT_EQ(rate->value(), was);
    EXPECT_FALSE(rate->hasFocus());
}
