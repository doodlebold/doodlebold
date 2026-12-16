#pragma once

#include "core/input/InputSample.h"
#include "core/input/TabletStats.h"

#include <QInputDevice>
#include <QPointingDevice>
#include <QTransform>

class QMouseEvent;
class QTabletEvent;

// Uses only the cross-platform Qt 6 pointer API (QTabletEvent / QPointingDevice): Wayland tablet-v2, Windows Ink, macOS
// NSEvent.
namespace doodlebold::TabletInput {

InputSample fromTablet(const QTabletEvent& e, const QTransform& widgetToDoc);
InputSample fromMouse(const QMouseEvent& e, const QTransform& widgetToDoc);
InputDeviceInfo describe(const QPointingDevice* device);
QString deviceTypeName(QInputDevice::DeviceType type);
QString pointerTypeName(QPointingDevice::PointerType type);

std::uint8_t buttonsFrom(Qt::MouseButtons buttons);

// What Options › Pen Tablet shows of the tablet in use (round 5, 2026-12-15), worked out from the devices Qt lists. X11 lists a
// tablet's pens when Doodlebold starts and Wayland the tablet itself (its pens once used); Windows and macOS list a pen once it
// has come near. No system names the pen's model, and Windows and macOS don't name the tablet.
struct DetectedTablet {
    QString tablet;      // the tablet's name, or "Pen tablet" where the system gives none; empty while no tablet is listed
    QString pen;         // the pen and what it can do, or that it hasn't been seen yet
    QString connection;  // the way its input reaches Doodlebold
};
// `lastUsed` is the pen that last came near (TabletStats::lastTablet()): where several tablets are listed, its own is shown, and
// the first listed otherwise. `windowsTabletName` gives the name Windows has for a Windows Ink pen's tablet, from the handle Qt
// keeps as its systemId() (platform::penTabletName); Qt itself names the pen only "wmpointer".
DetectedTablet detectTablet(const QList<const QInputDevice*>& devices, const QString& platformName, const InputDeviceInfo& lastUsed = {},
                            QString (*windowsTabletName)(qint64) = nullptr);

}
