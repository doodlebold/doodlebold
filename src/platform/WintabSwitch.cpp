// Windows only, and built only where Qt's private headers are found (src/CMakeLists.txt): elsewhere Platform.cpp answers false.
#include "platform/Platform.h"

// Qt private API: Qt 6 turns its Wintab support on only through QNativeInterface::Private::QWindowsApplication (it has no platform
// option for it). Checked against Qt 6.8.3 (qguiapplication_p.h, and qwindowsapplication.cpp and qwindowscontext.cpp in the
// Windows platform plugin). A private API may change in any Qt release: recheck this file on every Qt upgrade.
#include <QtGui/private/qguiapplication_p.h>

#include <QGuiApplication>

namespace doodlebold::platform {

bool turnOnWintab() {
    using QNativeInterface::Private::QWindowsApplication;
    auto* windows = qGuiApp->nativeInterface<QWindowsApplication>();
    if (!windows)
        return false;  // not Qt's Windows platform (the tests' offscreen one)
    // Qt answers true even when the driver's wintab32.dll is missing or won't open; isWinTabEnabled() says whether Wintab really
    // started. When it didn't, Qt stays on Windows Ink, and so does Doodlebold, quietly.
    windows->setWinTabEnabled(true);
    return windows->isWinTabEnabled();
}

}
