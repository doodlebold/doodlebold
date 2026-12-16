#include "ScreenshotSupport.h"

#include "core/tools/ToolBoxStore.h"
#include "ui/MainWindow.h"
#include "ui/OptionsDialog.h"
#include "ui/TabletDiagnosticsDialog.h"
#include "ui/TabletInput.h"

#include <QAction>
#include <QFile>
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

// X11 lists each end of the pen when Doodlebold starts, named by the Wacom driver after the tablet.
TEST(DetectedTablet, X11NamesTheTabletInItsPensNames) {
    const auto stylus = device(QStringLiteral("Wacom Intuos Pro M Pen stylus"), Type::Stylus, Pointer::Pen,
                               Cap::Pressure | Cap::XTilt | Cap::YTilt | Cap::MouseEmulation);
    const auto eraser = device(QStringLiteral("Wacom Intuos Pro M Pen eraser"), Type::Stylus, Pointer::Eraser,
                               Cap::Pressure | Cap::XTilt | Cap::YTilt | Cap::MouseEmulation);
    const auto found = TabletInput::detectTablet(listOf({eraser.get(), stylus.get()}), QStringLiteral("xcb"));
    EXPECT_EQ(found.tablet, QStringLiteral("Wacom Intuos Pro M Pen"));
    EXPECT_EQ(found.pen, QStringLiteral("Pen · pressure, tilt, eraser end"));
    EXPECT_EQ(found.connection, QStringLiteral("X11 input (XInput 2)"));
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

    // With two tablets Qt names a pen only "tool": the tablet's own name is still listed.
    const auto tool = device(QStringLiteral("tool"), Type::Airbrush, Pointer::Pen, Cap::Pressure);
    found = TabletInput::detectTablet(listOf({tool.get(), tablet.get()}), QStringLiteral("wayland"));
    EXPECT_EQ(found.tablet, QStringLiteral("Wacom Intuos Pro M Pen"));
    EXPECT_EQ(found.pen, QStringLiteral("Airbrush · pressure"));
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

// Round 5 (2026-12-15), mock 3: Detected Tablet first on the page, above Pen Pressure. The offscreen platform lists no tablet.
TEST_F(DetectedTabletSection, OpensThePenTabletPageAndAsksForThePenWhileNoTabletIsListed) {
    auto* page = qobject_cast<QScrollArea*>(dlg->findChild<QStackedWidget*>()->currentWidget())->widget();
    QStringList headings;
    for (const QLabel* label : page->findChildren<QLabel*>())
        if (label->text() == QLatin1String("Detected Tablet") || label->text() == QLatin1String("Pen Pressure"))
            headings << label->text();
    EXPECT_EQ(headings, (QStringList{"Detected Tablet", "Pen Pressure"}));
    EXPECT_FALSE(child<QWidget>("detectedTabletRows")->isVisible());
    EXPECT_TRUE(child<QLabel>("noTabletHint")->isVisible());
    EXPECT_EQ(child<QLabel>("noTabletHint")->text(), QStringLiteral("No tablet yet? Bring the pen near it."));
    EXPECT_TRUE(child<QPushButton>("tabletDiagnosticsButton")->isEnabled());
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
    const auto found = TabletInput::detectTablet(listOf({tablet.get(), pen.get(), eraser.get()}), QStringLiteral("wayland"));
    EXPECT_TRUE(test::saveScreenshot(dlg->grab(), QStringLiteral("options_pen_tablet_no_tablet")));
    child<QLabel>("detectedTabletName")->setText(found.tablet);
    child<QLabel>("detectedTabletPen")->setText(found.pen);
    child<QLabel>("detectedTabletConnection")->setText(found.connection);
    child<QWidget>("detectedTabletRows")->show();
    child<QLabel>("noTabletHint")->hide();
    QCoreApplication::processEvents();
    EXPECT_TRUE(test::saveScreenshot(dlg->grab(), QStringLiteral("options_pen_tablet_wayland")));
    dlg->reject();
}
