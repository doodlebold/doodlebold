#include "ScreenshotSupport.h"

#include "core/input/TabletStats.h"
#include "core/options/AppOptions.h"
#include "core/tools/ToolBoxStore.h"
#include "platform/Platform.h"
#include "ui/MainWindow.h"
#include "ui/OptionsDialog.h"
#include "ui/TabletDiagnosticsDialog.h"
#include "ui/TabletInput.h"

#include <QAction>
#include <QFile>
#include <QGuiApplication>
#include <QLabel>
#include <QListWidget>
#include <QPointingDevice>
#include <QPushButton>
#include <QScrollArea>
#include <QSettings>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QWindow>

#include <gtest/gtest.h>

#include <memory>

QT_BEGIN_NAMESPACE
// QtGui's own way in for a click from the window system, the one QTest's mouse functions use (Qt Test isn't linked here).
Q_GUI_EXPORT void qt_handleMouseEvent(QWindow* window, const QPointF& local, const QPointF& global, Qt::MouseButtons state,
                                      Qt::MouseButton button, QEvent::Type type, Qt::KeyboardModifiers mods, int timestamp);
QT_END_NAMESPACE

using namespace doodlebold;

namespace {

using Cap = QInputDevice::Capability;
using Type = QInputDevice::DeviceType;
using Pointer = QPointingDevice::PointerType;

// The devices as each system's Qt lists them (Qt 6.8 to 6.11's platform code, read 2026-12-15). Buttons and ids don't matter here.
std::unique_ptr<QPointingDevice> device(const QString& name, Type type, Pointer pointer, QInputDevice::Capabilities caps,
                                        QObject* parent = nullptr) {
    constexpr int kButtons = 3;
    return std::make_unique<QPointingDevice>(name, 0, type, pointer, caps | Cap::Position | Cap::Hover, 1, kButtons, QString(),
                                             QPointingDeviceUniqueId(), parent);
}

QList<const QInputDevice*> listOf(std::initializer_list<const QPointingDevice*> devices) {
    return {devices.begin(), devices.end()};
}

}

TEST(DetectedTablet, NothingIsShownWhileNoTabletIsListed) {
    EXPECT_TRUE(TabletInput::detectTablet({}, QStringLiteral("xcb")).tablet.isEmpty());
    const auto mouse = device(QStringLiteral("core pointer"), Type::Mouse, Pointer::Generic, Cap::Scroll);
    EXPECT_TRUE(TabletInput::detectTablet(listOf({mouse.get()}), QStringLiteral("xcb")).tablet.isEmpty());
}

// X11 lists each end of the pen and the tablet mouse when Doodlebold starts, all with pressure, named by the Wacom driver after
// the tablet.
TEST(DetectedTablet, X11NamesTheTabletInItsPensNames) {
    const auto stylus = device(QStringLiteral("Wacom Intuos Pro M Pen stylus"), Type::Stylus, Pointer::Pen,
                               Cap::Pressure | Cap::XTilt | Cap::YTilt | Cap::MouseEmulation);
    const auto eraser = device(QStringLiteral("Wacom Intuos Pro M Pen eraser"), Type::Stylus, Pointer::Eraser,
                               Cap::Pressure | Cap::XTilt | Cap::YTilt | Cap::MouseEmulation);
    const auto cursor =
        device(QStringLiteral("Wacom Intuos Pro M Pen cursor"), Type::Stylus, Pointer::Cursor, Cap::Pressure | Cap::MouseEmulation);
    const auto found = TabletInput::detectTablet(listOf({cursor.get(), eraser.get(), stylus.get()}), QStringLiteral("xcb"));
    EXPECT_EQ(found.tablet, QStringLiteral("Wacom Intuos Pro M Pen"));
    EXPECT_EQ(found.pen, QStringLiteral("Pen · pressure, tilt, eraser end")) << "the pen, not the tablet mouse listed first";
    EXPECT_EQ(found.connection, QStringLiteral("X11 XInput"));
    EXPECT_EQ(TabletInput::detectTablet(listOf({cursor.get()}), QStringLiteral("xcb")).pen, QStringLiteral("Tablet mouse · pressure"));
}

// Wayland lists the tablet itself at start, with only a position, and each end of the pen once it has been used.
TEST(DetectedTablet, WaylandNamesTheTabletBeforeItsPenIsSeen) {
    const auto tablet = device(QStringLiteral("Wacom Intuos Pro M Pen"), Type::Stylus, Pointer::Pen, {});
    auto found = TabletInput::detectTablet(listOf({tablet.get()}), QStringLiteral("wayland"));
    EXPECT_EQ(found.tablet, QStringLiteral("Wacom Intuos Pro M Pen"));
    EXPECT_EQ(found.pen, QStringLiteral("Not seen yet: bring it near the tablet"));
    EXPECT_EQ(found.connection, QStringLiteral("Wayland tablet input"));

    const auto pen = device(QStringLiteral("Wacom Intuos Pro M Pen stylus"), Type::Stylus, Pointer::Pen,
                            Cap::Pressure | Cap::XTilt | Cap::YTilt | Cap::Rotation | Cap::ZPosition, tablet.get());
    found = TabletInput::detectTablet(listOf({tablet.get(), pen.get()}), QStringLiteral("wayland"));
    EXPECT_EQ(found.tablet, QStringLiteral("Wacom Intuos Pro M Pen"));
    EXPECT_EQ(found.pen, QStringLiteral("Pen · pressure, tilt, rotation"));

    // Until the compositor names the tablet, Qt calls it "unknown", and its pen after it.
    const auto unnamed = device(QStringLiteral("unknown"), Type::Stylus, Pointer::Pen, {});
    const auto unnamedPen = device(QStringLiteral("unknown stylus"), Type::Stylus, Pointer::Pen, Cap::Pressure, unnamed.get());
    EXPECT_EQ(TabletInput::detectTablet(listOf({unnamed.get(), unnamedPen.get()}), QStringLiteral("wayland")).tablet,
              QStringLiteral("Pen tablet"));

    // With two tablets Qt names a pen only "tool": the tablet's own name is still listed.
    const auto tool = device(QStringLiteral("tool"), Type::Airbrush, Pointer::Pen, Cap::Pressure);
    found = TabletInput::detectTablet(listOf({tool.get(), tablet.get()}), QStringLiteral("wayland"));
    EXPECT_EQ(found.tablet, QStringLiteral("Wacom Intuos Pro M Pen"));
    EXPECT_EQ(found.pen, QStringLiteral("Airbrush · pressure"));
}

// Two tablets: the one whose pen last came near is shown, the first listed until a pen has.
TEST(DetectedTablet, OfSeveralTabletsTheOneUsedLastIsShown) {
    const auto first = device(QStringLiteral("Wacom One"), Type::Stylus, Pointer::Pen, Cap::Pressure);
    const auto second = device(QStringLiteral("Wacom Intuos Pro M Pen stylus"), Type::Stylus, Pointer::Pen, Cap::Pressure | Cap::XTilt);
    const auto devices = listOf({first.get(), second.get()});
    EXPECT_EQ(TabletInput::detectTablet(devices, QStringLiteral("xcb")).tablet, QStringLiteral("Wacom One"));
    const auto found = TabletInput::detectTablet(devices, QStringLiteral("xcb"), TabletInput::describe(second.get()));
    EXPECT_EQ(found.tablet, QStringLiteral("Wacom Intuos Pro M Pen"));
    EXPECT_EQ(found.pen, QStringLiteral("Pen · pressure, tilt"));
    InputDeviceInfo mouse;
    mouse.name = QStringLiteral("core pointer");
    mouse.type = QStringLiteral("Mouse");
    EXPECT_EQ(TabletInput::detectTablet(devices, QStringLiteral("xcb"), mouse).tablet, QStringLiteral("Wacom One")) << "not a listed pen";
}

// Windows names neither the tablet nor the pen, and lists a pen once it has come near.
TEST(DetectedTablet, WindowsGivesNoNameSoThePlainOneShows) {
    const auto pen = device(QStringLiteral("wmpointer"), Type::Stylus, Pointer::Pen,
                            Cap::Pressure | Cap::XTilt | Cap::YTilt | Cap::Rotation | Cap::MouseEmulation);
    auto found = TabletInput::detectTablet(listOf({pen.get()}), QStringLiteral("windows"));
    EXPECT_EQ(found.tablet, QStringLiteral("Pen tablet"));
    EXPECT_EQ(found.pen, QStringLiteral("Pen · pressure, tilt, rotation"));
    EXPECT_EQ(found.connection, QStringLiteral("Windows Ink"));

    const auto eraser = device(QStringLiteral("wmpointer"), Type::Stylus, Pointer::Eraser, Cap::Pressure);
    found = TabletInput::detectTablet(listOf({eraser.get()}), QStringLiteral("windows"));
    EXPECT_EQ(found.pen, QStringLiteral("Pen · pressure, eraser end")) << "a pen used only by its eraser end so far";

    const auto wintab = device(QStringLiteral("wintab"), Type::Puck, Pointer::Cursor, {});
    found = TabletInput::detectTablet(listOf({wintab.get()}), QStringLiteral("windows"));
    EXPECT_EQ(found.tablet, QStringLiteral("Pen tablet"));
    EXPECT_EQ(found.pen, QStringLiteral("Tablet mouse"));
    EXPECT_EQ(found.connection, QStringLiteral("Wintab"));
}

namespace {

// What Windows answers for its tablets' handles, standing in for platform::penTabletName on any system.
constexpr qint64 kNamedTablet = 42;
constexpr qint64 kUnnamedTablet = 43;
QString windowsTabletName(qint64 handle) {
    return handle == kNamedTablet ? QStringLiteral(" Wacom Intuos Pro M ") : QString();
}

}

// Windows Ink's pen carries its tablet's Windows handle: the name Windows gives that tablet is shown, "Pen tablet" without one.
TEST(DetectedTablet, OnWindowsInkTheNameWindowsGivesIsShown) {
    const auto pen = [](qint64 handle) {
        return std::make_unique<QPointingDevice>(QStringLiteral("wmpointer"), handle, Type::Stylus, Pointer::Pen,
                                                 Cap::Position | Cap::Pressure, 1, 3);
    };
    const auto named = pen(kNamedTablet);
    const auto unnamed = pen(kUnnamedTablet);
    EXPECT_EQ(TabletInput::detectTablet(listOf({named.get()}), QStringLiteral("windows"), {}, windowsTabletName).tablet,
              QStringLiteral("Wacom Intuos Pro M"));
    EXPECT_EQ(TabletInput::detectTablet(listOf({unnamed.get()}), QStringLiteral("windows"), {}, windowsTabletName).tablet,
              QStringLiteral("Pen tablet"));
    const auto x11 = device(QStringLiteral("Wacom One stylus"), Type::Stylus, Pointer::Pen, Cap::Pressure);
    EXPECT_EQ(TabletInput::detectTablet(listOf({x11.get()}), QStringLiteral("xcb"), {}, windowsTabletName).tablet,
              QStringLiteral("Wacom One"))
        << "asked only for a Windows Ink pen";
#ifndef Q_OS_WIN
    EXPECT_TRUE(platform::penTabletName(kNamedTablet).isEmpty()) << "Windows only";
#endif
}

namespace {

class DetectedTabletSection : public testing::Test {
protected:
    void SetUp() override {
        QStandardPaths::setTestModeEnabled(true);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir.path());
        test::applyTheme();
        QFile::remove(ToolBoxStore::defaultPath());
        window = std::make_unique<MainWindow>();
        window->show();
        QCoreApplication::processEvents();
        window->command(QStringLiteral("other.options"))->trigger();
        dlg = window->findChild<OptionsDialog*>();
        ASSERT_TRUE(dlg);
        auto* pages = dlg->findChild<QListWidget*>(QStringLiteral("optionsPages"));
        pages->setCurrentItem(pages->findItems(QStringLiteral("Pen Tablet"), Qt::MatchExactly).constFirst());
        QCoreApplication::processEvents();
    }
    void TearDown() override { QFile::remove(ToolBoxStore::defaultPath()); }

    template <typename T> T* child(const char* name) const {
        T* w = dlg->findChild<T*>(QLatin1String(name));
        EXPECT_TRUE(w) << name;
        return w;
    }

    QTemporaryDir settingsDir;
    std::unique_ptr<MainWindow> window;
    OptionsDialog* dlg = nullptr;
};

void click(QWidget* widget) {
    QWindow* window = widget->window()->windowHandle();
    const QPointF local = widget->mapTo(widget->window(), widget->rect().center());
    const QPointF global = window->mapToGlobal(local);
    qt_handleMouseEvent(window, local, global, Qt::LeftButton, Qt::LeftButton, QEvent::MouseButtonPress, Qt::NoModifier, 0);
    qt_handleMouseEvent(window, local, global, Qt::NoButton, Qt::LeftButton, QEvent::MouseButtonRelease, Qt::NoModifier, 0);
    QCoreApplication::processEvents();
}

}

// Round 5 (2026-12-15), mock 3: Detected Tablet first on the page, above Pen Pressure. The offscreen platform lists no tablet, so
// only the Tablet Diagnostics button shows (the owner's change: no line asking for the pen).
TEST_F(DetectedTabletSection, OpensThePenTabletPageWithOnlyTheButtonWhileNoTabletIsListed) {
    auto* page = qobject_cast<QScrollArea*>(dlg->findChild<QStackedWidget*>()->currentWidget())->widget();
    QStringList headings;
    for (const QLabel* label : page->findChildren<QLabel*>())
        if (label->text() == QLatin1String("Detected Tablet") || label->text() == QLatin1String("Pen Pressure"))
            headings << label->text();
    EXPECT_EQ(headings, (QStringList{"Detected Tablet", "Pen Pressure"}));
    EXPECT_FALSE(child<QWidget>("detectedTabletRows")->isVisible());
    EXPECT_TRUE(child<QPushButton>("tabletDiagnosticsButton")->isVisible());
    EXPECT_TRUE(child<QPushButton>("tabletDiagnosticsButton")->isEnabled());
    for (const QLabel* label : page->findChildren<QLabel*>())
        EXPECT_FALSE(label->isVisible() && label->text().contains(QLatin1String("Bring the pen"))) << "no line asking for the pen";
}

// Options is modal to the main window, so Tablet Diagnostics opens over Options, where it takes the mouse.
TEST_F(DetectedTabletSection, TheButtonOpensTabletDiagnosticsThatTakesClicks) {
    click(child<QPushButton>("tabletDiagnosticsButton"));
    auto* diagnostics = dlg->findChild<TabletDiagnosticsDialog*>();
    ASSERT_TRUE(diagnostics);
    EXPECT_TRUE(diagnostics->isVisible());
    QPushButton* copy = nullptr;
    for (QPushButton* b : diagnostics->findChildren<QPushButton*>())
        if (b->text() == QLatin1String("Copy report"))
            copy = b;
    ASSERT_TRUE(copy);
    click(copy);
    EXPECT_EQ(copy->text(), QStringLiteral("Copied")) << "a click reaches it";
    diagnostics->close();
    dlg->reject();
}

// The section filled as Wayland fills it, for the picture beside the mock (DOODLEBOLD_SCREENSHOT_DIR).
TEST_F(DetectedTabletSection, Screenshot) {
    const auto tablet = device(QStringLiteral("Wacom Intuos Pro M Pen"), Type::Stylus, Pointer::Pen, {});
    const auto pen = device(QStringLiteral("Wacom Intuos Pro M Pen stylus"), Type::Stylus, Pointer::Pen,
                            Cap::Pressure | Cap::XTilt | Cap::YTilt, tablet.get());
    const auto eraser = device(QStringLiteral("Wacom Intuos Pro M Pen stylus"), Type::Stylus, Pointer::Eraser, Cap::Pressure, tablet.get());
    EXPECT_TRUE(test::saveScreenshot(dlg->grab(), QStringLiteral("options_pen_tablet_no_tablet")));
    dlg->showTablet(TabletInput::detectTablet(listOf({tablet.get(), pen.get(), eraser.get()}), QStringLiteral("wayland")));
    QCoreApplication::processEvents();
    EXPECT_TRUE(test::saveScreenshot(dlg->grab(), QStringLiteral("options_pen_tablet_wayland")));

    // As on Windows, where Windows names the tablet and the Tablet input choice shows (shown here by hand: this isn't Windows).
    const QPointingDevice windowsPen(QStringLiteral("wmpointer"), kNamedTablet, Type::Stylus, Pointer::Pen,
                                     Cap::Position | Cap::Pressure | Cap::XTilt | Cap::YTilt, 1, 3);
    dlg->showTablet(TabletInput::detectTablet(listOf({&windowsPen}), QStringLiteral("windows"), {}, windowsTabletName));
    child<QWidget>("tabletInputRow")->show();
    child<QLabel>("tabletInputHelp")->show();
    QCoreApplication::processEvents();
    EXPECT_TRUE(test::saveScreenshot(dlg->grab(), QStringLiteral("options_pen_tablet_windows")));
    dlg->reject();
}

// A tablet listed fills the rows; a pen coming near or leaving works it out again from what Qt lists.
TEST(DetectedTabletRows, ShowWhatIsListedAndFollowThePen) {
    test::applyTheme();
    OptionsDialog dlg(AppOptions::Values{});
    TabletStats stats;
    dlg.followTablet(&stats);
    dlg.show();
    QCoreApplication::processEvents();
    auto* rows = dlg.findChild<QWidget*>(QStringLiteral("detectedTabletRows"));
    ASSERT_TRUE(rows);
    const auto pen = device(QStringLiteral("wmpointer"), Type::Stylus, Pointer::Pen, Cap::Pressure | Cap::XTilt | Cap::YTilt);
    dlg.showTablet(TabletInput::detectTablet(listOf({pen.get()}), QStringLiteral("windows")));
    EXPECT_FALSE(rows->isHidden());  // hidden or not by the section itself: Options opens on another page
    EXPECT_EQ(dlg.findChild<QLabel*>(QStringLiteral("detectedTabletName"))->text(), QStringLiteral("Pen tablet"));
    EXPECT_EQ(dlg.findChild<QLabel*>(QStringLiteral("detectedTabletPen"))->text(), QStringLiteral("Pen · pressure, tilt"));
    EXPECT_EQ(dlg.findChild<QLabel*>(QStringLiteral("detectedTabletConnection"))->text(), QStringLiteral("Windows Ink"));

    stats.setProximity(true, {});  // the offscreen platform lists no tablet
    EXPECT_TRUE(rows->isHidden());
}

namespace {

class TabletInputSetting : public testing::Test {
protected:
    void SetUp() override {
        QStandardPaths::setTestModeEnabled(true);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir.path());
        AppOptions::settings().clear();
        test::applyTheme();
    }
    QTemporaryDir settingsDir;
};

}

// Round 5, item 9: Windows Ink unless Wintab is picked, saved by name and read back alone at start, as the UI size is.
TEST_F(TabletInputSetting, IsSavedAndReadBackAtStart) {
    EXPECT_EQ(AppOptions().values().tabletInput, AppOptions::TabletInput::WindowsInk);
    EXPECT_EQ(AppOptions::savedTabletInput(), AppOptions::TabletInput::WindowsInk);
    AppOptions options;
    AppOptions::Values v = options.values();
    v.tabletInput = AppOptions::TabletInput::Wintab;
    options.setValues(v);
    EXPECT_EQ(AppOptions::settings().value(QStringLiteral("options/tabletInput")).toString(), QStringLiteral("wintab"));
    EXPECT_EQ(AppOptions::savedTabletInput(), AppOptions::TabletInput::Wintab);
    EXPECT_EQ(AppOptions().values().tabletInput, AppOptions::TabletInput::Wintab);
    AppOptions::settings().setValue(QStringLiteral("options/tabletInput"), QStringLiteral("something else"));
    EXPECT_EQ(AppOptions::savedTabletInput(), AppOptions::TabletInput::WindowsInk) << "a name it doesn't know is the default";
}

// The choice in Options › Pen Tablet: shown on Windows only (the offscreen platform isn't), kept by values() everywhere.
TEST_F(TabletInputSetting, OptionsShowsItOnWindowsOnlyAndKeepsIt) {
    AppOptions::Values given;
    given.tabletInput = AppOptions::TabletInput::Wintab;
    OptionsDialog dlg(given);
    auto* ink = dlg.findChild<QPushButton*>(QStringLiteral("tabletInputWindowsInk"));
    auto* wintab = dlg.findChild<QPushButton*>(QStringLiteral("tabletInputWintab"));
    ASSERT_TRUE(ink && wintab);
    EXPECT_TRUE(wintab->isChecked());
    EXPECT_FALSE(ink->isChecked());
    const bool onWindows = QGuiApplication::platformName() == QLatin1String("windows");
    EXPECT_EQ(!dlg.findChild<QWidget*>(QStringLiteral("tabletInputRow"))->isHidden(), onWindows);
    EXPECT_EQ(!dlg.findChild<QLabel*>(QStringLiteral("tabletInputHelp"))->isHidden(), onWindows);
    EXPECT_EQ(dlg.values().tabletInput, AppOptions::TabletInput::Wintab);
    ink->click();
    EXPECT_TRUE(ink->isChecked());
    EXPECT_FALSE(wintab->isChecked());
    EXPECT_EQ(dlg.values().tabletInput, AppOptions::TabletInput::WindowsInk);
}

// Where Wintab can't start, Doodlebold stays on Windows Ink without a word: here the offscreen platform, which every test run uses,
// on Windows too.
TEST_F(TabletInputSetting, WintabFallsBackToWindowsInkQuietly) {
    EXPECT_FALSE(platform::turnOnWintab());
}

// "Connected through" says what is in use: the way the pen that last came near reached Doodlebold. With Wintab picked, Qt lists a
// Wintab pen once the driver sends through it; one that still comes through Windows Ink says so.
TEST(DetectedTablet, ConnectedThroughFollowsThePenInUseOnWindows) {
    const auto ink = device(QStringLiteral("wmpointer"), Type::Stylus, Pointer::Pen, Cap::Pressure);
    const auto wintab = device(QStringLiteral("wintab"), Type::Stylus, Pointer::Pen, Cap::Pressure | Cap::XTilt | Cap::YTilt);
    const auto both = listOf({ink.get(), wintab.get()});
    EXPECT_EQ(TabletInput::detectTablet(both, QStringLiteral("windows"), TabletInput::describe(wintab.get())).connection,
              QStringLiteral("Wintab"));
    EXPECT_EQ(TabletInput::detectTablet(both, QStringLiteral("windows"), TabletInput::describe(ink.get())).connection,
              QStringLiteral("Windows Ink"));
    EXPECT_EQ(TabletInput::detectTablet(listOf({ink.get()}), QStringLiteral("windows")).connection, QStringLiteral("Windows Ink"));
}
