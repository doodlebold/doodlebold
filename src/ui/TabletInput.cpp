#include "ui/TabletInput.h"

#include <QCoreApplication>
#include <QMouseEvent>
#include <QPointingDevice>
#include <QTabletEvent>

#include <cmath>

namespace doodlebold::TabletInput {

namespace {

PointerKind kindOf(const QPointingDevice* dev) {
    if (!dev)
        return PointerKind::Unknown;
    switch (dev->pointerType()) {
    case QPointingDevice::PointerType::Pen: return PointerKind::Pen;
    case QPointingDevice::PointerType::Eraser: return PointerKind::Eraser;
    case QPointingDevice::PointerType::Cursor: return PointerKind::Cursor;
    case QPointingDevice::PointerType::Finger: return PointerKind::Touch;
    case QPointingDevice::PointerType::Generic:
        return dev->type() == QInputDevice::DeviceType::Mouse ? PointerKind::Mouse : PointerKind::Unknown;
    default: return PointerKind::Unknown;
    }
}

QString flagNames(QInputDevice::Capabilities caps) {
    using C = QInputDevice::Capability;
    static const std::pair<C, const char*> kNames[] = {{C::Position, "Position"},
                                                       {C::Area, "Area"},
                                                       {C::Pressure, "Pressure"},
                                                       {C::Velocity, "Velocity"},
                                                       {C::NormalizedPosition, "NormalizedPosition"},
                                                       {C::MouseEmulation, "MouseEmulation"},
                                                       {C::PixelScroll, "PixelScroll"},
                                                       {C::Scroll, "Scroll"},
                                                       {C::Hover, "Hover"},
                                                       {C::Rotation, "Rotation"},
                                                       {C::XTilt, "XTilt"},
                                                       {C::YTilt, "YTilt"},
                                                       {C::TangentialPressure, "TangentialPressure"},
                                                       {C::ZPosition, "ZPosition"}};
    QStringList names;
    for (const auto& [flag, name] : kNames)
        if (caps.testFlag(flag))
            names << QString::fromLatin1(name);
    return names.join(QLatin1Char(' '));
}

// Some back-ends (e.g. X11's core pointer) report names with trailing control characters.
QString cleanName(QString name) {
    name.removeIf([](QChar c) { return c.category() == QChar::Other_Control || c.isNull(); });
    return name.trimmed();
}

QString tr(const char* text) {
    return QCoreApplication::translate("TabletInput", text);
}

bool isOnATablet(const QInputDevice* dev) {
    using T = QInputDevice::DeviceType;
    return dev->type() == T::Stylus || dev->type() == T::Airbrush || dev->type() == T::Puck;
}

// A pen's tip end (or an airbrush's) that has been used or listed. Qt Wayland lists the tablet itself as a pen too, with nothing
// but a position, so a tip is one that reads pressure.
bool isAPenTip(const QPointingDevice* dev) {
    return dev->pointerType() == QPointingDevice::PointerType::Pen && dev->capabilities().testFlag(QInputDevice::Capability::Pressure);
}

// A tablet mouse (a puck or lens). X11 lists one with every Wacom tablet, with pressure too, so it is shown only when no pen is.
bool isATabletMouse(const QPointingDevice* dev) {
    return dev->type() == QInputDevice::DeviceType::Puck || dev->pointerType() == QPointingDevice::PointerType::Cursor;
}

// The names Qt gives where the system names none: Windows Ink's and Wintab's pen, Qt Wayland's pen when several tablets are
// connected and its tablet until the compositor names it (macOS's pen is unnamed).
bool isMadeUp(const QString& name) {
    static const QStringList kMadeUp = {QStringLiteral("wmpointer"), QStringLiteral("wintab"), QStringLiteral("tool"),
                                        QStringLiteral("unknown")};
    return name.isEmpty() || kMadeUp.contains(name);
}

// X11's Wacom driver and Qt Wayland name a pen after its tablet with the pen's end after it: "Wacom Intuos Pro M Pen stylus".
QString withoutPenEnd(QString name) {
    for (const QLatin1String end : {QLatin1String(" stylus"), QLatin1String(" eraser"), QLatin1String(" cursor")})
        if (name.endsWith(end, Qt::CaseInsensitive)) {
            name.chop(end.size());
            break;
        }
    return name.trimmed();
}

// The tablet's name: on Wayland the tablet's own (a pen's parent while one tablet is connected), on Windows Ink the one Windows
// gives, elsewhere the pen's.
QString tabletName(const QList<const QPointingDevice*>& listed, const QPointingDevice* pen, QString (*windowsTabletName)(qint64)) {
    if (pen && windowsTabletName && pen->name() == QLatin1String("wmpointer"))
        if (const QString name = cleanName(windowsTabletName(pen->systemId())); !name.isEmpty())
            return name;
    QList<const QPointingDevice*> named;
    if (pen) {
        if (const auto* tablet = qobject_cast<const QPointingDevice*>(pen->parent()))
            named << tablet;
        named << pen;
    }
    named << listed;
    for (const QPointingDevice* dev : named)
        if (const QString name = withoutPenEnd(cleanName(dev->name())); !isMadeUp(name))
            return name;
    return tr("Pen tablet");
}

// Whether `dev` is the device TabletStats described: its name, kind and serial alike (a default description is none).
bool isTheOne(const QPointingDevice* dev, const InputDeviceInfo& info) {
    if (info.type.isEmpty())
        return false;
    const InputDeviceInfo listed = describe(dev);
    return listed.name == info.name && listed.type == info.type && listed.pointerType == info.pointerType &&
           listed.uniqueId == info.uniqueId;
}

QString penKind(const QPointingDevice* pen) {
    if (pen->type() == QInputDevice::DeviceType::Puck || pen->pointerType() == QPointingDevice::PointerType::Cursor)
        return tr("Tablet mouse");
    if (pen->type() == QInputDevice::DeviceType::Airbrush)
        return tr("Airbrush");
    return tr("Pen");
}

// "Pen · pressure, tilt, eraser end": no system says how many buttons a pen has (X11 and Windows always say three, Wayland counts
// those pressed so far), so they're left out.
QString penAbilities(const QPointingDevice* pen, bool eraserEnd) {
    using C = QInputDevice::Capability;
    QStringList abilities;
    if (pen->capabilities().testFlag(C::Pressure))
        abilities << tr("pressure");
    if (pen->capabilities().testFlag(C::XTilt) || pen->capabilities().testFlag(C::YTilt))
        abilities << tr("tilt");
    if (pen->capabilities().testFlag(C::Rotation))
        abilities << tr("rotation");
    if (eraserEnd)
        abilities << tr("eraser end");
    return abilities.isEmpty() ? penKind(pen) : penKind(pen) + QStringLiteral(" · ") + abilities.join(QStringLiteral(", "));
}

QString connection(const QString& platformName, const QPointingDevice* pen) {
    if (platformName.startsWith(QLatin1String("wayland")))
        return tr("Wayland tablet input");
    if (platformName == QLatin1String("xcb"))
        return tr("X11 XInput");
    if (platformName == QLatin1String("windows"))
        return pen && pen->name() == QLatin1String("wintab") ? tr("Wintab") : tr("Windows Ink");
    if (platformName == QLatin1String("cocoa"))
        return tr("macOS tablet input");
    return platformName;
}

}

QString deviceTypeName(QInputDevice::DeviceType t) {
    using T = QInputDevice::DeviceType;
    switch (t) {
    case T::Mouse: return QStringLiteral("Mouse");
    case T::TouchScreen: return QStringLiteral("TouchScreen");
    case T::TouchPad: return QStringLiteral("TouchPad");
    case T::Puck: return QStringLiteral("Puck");
    case T::Stylus: return QStringLiteral("Stylus");
    case T::Airbrush: return QStringLiteral("Airbrush");
    case T::Keyboard: return QStringLiteral("Keyboard");
    default: return QStringLiteral("Unknown");
    }
}

QString pointerTypeName(QPointingDevice::PointerType t) {
    using P = QPointingDevice::PointerType;
    switch (t) {
    case P::Generic: return QStringLiteral("Generic");
    case P::Finger: return QStringLiteral("Finger");
    case P::Pen: return QStringLiteral("Pen");
    case P::Eraser: return QStringLiteral("Eraser");
    case P::Cursor: return QStringLiteral("Cursor");
    default: return QStringLiteral("Unknown");
    }
}

std::uint8_t buttonsFrom(Qt::MouseButtons b) {
    std::uint8_t m = ButtonNone;
    if (b & Qt::LeftButton)
        m |= ButtonTip;
    if (b & Qt::MiddleButton)
        m |= ButtonBarrel1;
    if (b & Qt::RightButton)
        m |= ButtonBarrel2;
    return m;
}

InputSample fromTablet(const QTabletEvent& e, const QTransform& widgetToDoc) {
    InputSample s;
    s.pos = widgetToDoc.map(e.position());
    s.pressure = e.pressure();
    // The lean in the document's directions, as the position is, so a turned or flipped view turns it too; its size kept.
    const QPointF tilt(e.xTilt(), e.yTilt());
    const QPointF turned = widgetToDoc.map(tilt) - widgetToDoc.map(QPointF());
    const double length = std::hypot(turned.x(), turned.y());
    const QPointF lean = length > 0.0 ? turned * (std::hypot(tilt.x(), tilt.y()) / length) : tilt;
    s.tiltX = lean.x();
    s.tiltY = lean.y();
    s.rotation = e.rotation();
    s.tangentialPressure = e.tangentialPressure();
    s.timestampMs = e.timestamp();
    s.buttons = buttonsFrom(e.buttons());
    s.kind = kindOf(e.pointingDevice());
    return s;
}

InputSample fromMouse(const QMouseEvent& e, const QTransform& widgetToDoc) {
    InputSample s;
    s.pos = widgetToDoc.map(e.position());
    s.pressure = (e.buttons() & Qt::LeftButton) ? 1.0 : 0.0;
    s.timestampMs = e.timestamp();
    s.buttons = buttonsFrom(e.buttons());
    s.kind = PointerKind::Mouse;
    return s;
}

InputDeviceInfo describe(const QPointingDevice* dev) {
    InputDeviceInfo info;
    if (!dev)
        return info;
    info.name = cleanName(dev->name());
    info.type = deviceTypeName(dev->type());
    info.pointerType = pointerTypeName(dev->pointerType());
    info.capabilities = flagNames(dev->capabilities());
    info.uniqueId = dev->uniqueId().numericId();
    info.buttonCount = dev->buttonCount();
    return info;
}

DetectedTablet detectTablet(const QList<const QInputDevice*>& devices, const QString& platformName, const InputDeviceInfo& lastUsed,
                            QString (*windowsTabletName)(qint64)) {
    QList<const QPointingDevice*> listed;
    for (const QInputDevice* dev : devices)
        if (const auto* pointing = qobject_cast<const QPointingDevice*>(dev); pointing && isOnATablet(dev))
            listed << pointing;
    if (listed.isEmpty())
        return {};
    const QPointingDevice* pen = nullptr;
    const QPointingDevice* eraser = nullptr;
    const QPointingDevice* mouse = nullptr;
    for (const QPointingDevice* dev : listed) {
        if (!pen && isAPenTip(dev))
            pen = dev;
        if (!eraser && dev->pointerType() == QPointingDevice::PointerType::Eraser)
            eraser = dev;
        if (!mouse && isATabletMouse(dev))
            mouse = dev;
    }
    // The pen that last came near, else the pen, else a pen used only by its eraser end so far, else a tablet mouse.
    const QPointingDevice* shown = pen ? pen : eraser ? eraser : mouse;
    for (const QPointingDevice* dev : listed)
        if (isTheOne(dev, lastUsed) &&
            (isAPenTip(dev) || isATabletMouse(dev) || dev->pointerType() == QPointingDevice::PointerType::Eraser))
            shown = dev;
    DetectedTablet found;
    found.tablet = tabletName(listed, shown, windowsTabletName);
    found.pen = shown ? penAbilities(shown, eraser != nullptr) : tr("Not seen yet: bring it near the tablet");
    found.connection = connection(platformName, shown);
    return found;
}

}
