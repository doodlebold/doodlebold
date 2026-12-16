#include "RealWheel.h"
#include "ScreenshotSupport.h"

#include "ui/JpegQualityDialog.h"
#include "ui/ValueBar.h"

#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QScrollArea>
#include <QScrollBar>
#include <QSlider>
#include <QSpinBox>
#include <QStyle>
#include <QStyleOptionSpinBox>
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

// Outside dialogs the rule of 2026-11-22 stands: a spin box the user clicked into takes the wheel.
TEST_F(DialogWheel, OutsideADialogAFocusedSpinBoxStillTakesTheWheel) {
    SettingsPage window(false);
    window.bringUp(window.spin);
    window.spin->setFocus(Qt::MouseFocusReason);
    test::turnWheel(window.spin);
    EXPECT_EQ(window.spin->value(), SettingsPage::kStart - 1);
}
