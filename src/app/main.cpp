#include "core/io/PluginHost.h"
#include "core/io/PluginLoader.h"
#include "core/options/AppOptions.h"
#include "core/util/AppIdentity.h"
#include "core/util/BuildInfo.h"
#include "platform/CrashReport.h"
#include "platform/Platform.h"
#include "ui/Components.h"
#include "ui/GlassPopups.h"
#include "ui/MainWindow.h"
#include "ui/PluginQuestions.h"
#include "ui/Theme.h"
#include "ui/UiSize.h"

#include <QApplication>
#include <QMessageBox>
#include <QOpenGLContext>
#include <QTimer>

#include <memory>

namespace {

// Starts without any plugin, as holding Shift does: past one that keeps Doodlebold from starting.
const QString kNoPluginsArgument = QStringLiteral("--no-plugins");

}

int main(int argc, char* argv[]) {
    // Every tablet event must reach the stroke.
    QCoreApplication::setAttribute(Qt::AA_CompressTabletEvents, false);

    QSurfaceFormat::setDefaultFormat(doodlebold::platform::defaultSurfaceFormat());

    QApplication app(argc, argv);
    doodlebold::app_identity::apply();
    QApplication::setApplicationDisplayName(QStringLiteral("Doodlebold"));
    // The commit too, so About, bug reports and tablet reports name the exact build.
    QApplication::setApplicationVersion(doodlebold::build_info::versionText());
    QApplication::setDesktopFileName(QStringLiteral("doodlebold"));
    doodlebold::crash_report::install();  // once the version and the app's data folder are known

    doodlebold::platform::routeAltSpaceToWidgets();
    doodlebold::platform::turnOffPenGestures();
    // Options › Pen Tablet › Tablet input, from this start: Wintab where it was picked and can start, Windows Ink otherwise.
    if (doodlebold::AppOptions::savedTabletInput() == doodlebold::AppOptions::TabletInput::Wintab)
        doodlebold::platform::turnOnWintab();
    // Options > Performance > Frosted menus, known before the first menu is made; MainWindow follows its changes.
    doodlebold::GlassPopups::setFrosted(doodlebold::AppOptions().values().frostedMenus);
    // Options › View › UI size: the interface is drawn at it, so it is known before the theme and any widget are made. Automatic
    // picks it from the screen Doodlebold starts on.
    doodlebold::Theme::setUiSize(
        doodlebold::AppOptions::savedFixedUiSize().value_or(doodlebold::ui_size::automatic(QGuiApplication::primaryScreen())));
    doodlebold::Theme::apply(app);

    if (!doodlebold::platform::processorIsSupported()) {
        QMessageBox::critical(nullptr, QApplication::applicationDisplayName(),
                              QCoreApplication::translate("main",
                                                          "Doodlebold needs a processor with AVX2, and this one does not have it.\n\n"
                                                          "Most PCs made since 2013 (Intel) or 2015 (AMD) have it."));
        return 1;
    }

    // A driver without OpenGL 3.3 still gives a context, of a lower version, in which no canvas can be drawn.
    if (QOpenGLContext gl; !gl.create() || !doodlebold::platform::canDrawTheCanvas(gl.format())) {
        QMessageBox::critical(
            nullptr, QApplication::applicationDisplayName(),
            QCoreApplication::translate("main", "Doodlebold needs OpenGL 3.3 to draw the canvas, and this computer does not offer it.\n\n"
                                                "Installing the latest driver for your graphics card usually fixes this. Virtual "
                                                "machines and Remote Desktop sessions often do not have it."));
        return 1;
    }

    // Format plugins join Open and Save before the window lists the formats: those the user allowed, unless they start without any
    // (Shift held, or --no-plugins) to get past one that keeps the program from starting: then they are only listed, so Options can
    // turn it off. One the last crash was in waits for their say (MainWindow::askAboutPlugins).
    QStringList arguments = QApplication::arguments().mid(1);
    const bool withoutPlugins =
        arguments.removeAll(kNoPluginsArgument) > 0 || QGuiApplication::queryKeyboardModifiers().testFlag(Qt::ShiftModifier);
    const QString crashed = doodlebold::crash_report::takeNewReport();
    // MainWindow asks this way once there is one: a plugin that hangs as it loads would keep it from ever being made.
    doodlebold::io::PluginHost::setHangHandler(
        [](const QString& plugin) { return doodlebold::plugin_questions::keepWaitingFor(nullptr, plugin); });
    doodlebold::io::PluginLoadReport plugins;
    if (withoutPlugins)
        plugins.found = doodlebold::io::findFormatPlugins();
    else
        plugins = doodlebold::io::loadFormatPlugins(doodlebold::FormatRegistry::instance(), doodlebold::io::pluginFolders(),
                                                    doodlebold::io::savedPluginChoice,
                                                    doodlebold::io::pluginsNamedIn(crashed, doodlebold::io::pluginFiles()));

    auto window = std::make_unique<doodlebold::MainWindow>();
    window->show();
    if (!plugins.notes.isEmpty())
        QTimer::singleShot(0, window.get(), [w = window.get(), notes = plugins.notes] {
            doodlebold::components::plainMessage(w, QMessageBox::Information, QCoreApplication::translate("main", "Plugins"),
                                                 notes.join(QStringLiteral("\n\n")));
        });
    window->setPlugins(std::move(plugins), withoutPlugins);
    QTimer::singleShot(0, window.get(), [w = window.get(), crashed] { w->showStartDialogs(crashed); });
    window->openFiles(arguments);
    window->checkForUpdatesAtStart();
    const int status = QApplication::exec();
    // Gone before the crash report is let go, so a crash as the window and its canvases are torn down is reported too.
    window.reset();
    doodlebold::crash_report::uninstall();
    return status;
}
