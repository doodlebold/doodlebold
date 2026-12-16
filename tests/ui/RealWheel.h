#pragma once

#include <QCoreApplication>
#include <QWidget>
#include <QWindow>

#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
QT_BEGIN_NAMESPACE
// QtGui's own way in for a wheel from the window system, the one QTest::wheelEvent uses (Qt Test isn't linked here). Since Qt 6.8.
Q_GUI_EXPORT void qt_handleWheelEvent(QWindow* window, const QPointF& local, const QPointF& global, QPoint pixelDelta, QPoint angleDelta,
                                      Qt::KeyboardModifiers mods, Qt::ScrollPhase phase);
QT_END_NAMESPACE
#endif

namespace doodlebold::test {

// Whether turnWheel() can reach Qt's own delivery: the tests that use it skip on an older Qt.
constexpr bool kCanTurnTheWheel = QT_VERSION >= QT_VERSION_CHECK(6, 8, 0);

// One notch of a mouse wheel, in Qt's eighths of a degree. Negative turns it down (towards the user), which scrolls a page down.
constexpr int kWheelNotch = 120;

// The wheel turned over `over` at `at` (its own coordinates) as the window system hands it to Qt: found from the window down, with
// the focus Qt gives a control under the pointer before it delivers the wheel. A wheel event sent straight to a widget skips both,
// which hid the fault where a spin box under the pointer took the focus and then the wheel (round 5, 2026-12-15).
inline void turnWheel(QWidget* over, QPoint at, int angleDelta = -kWheelNotch, Qt::ScrollPhase phase = Qt::NoScrollPhase) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    QWindow* window = over->window()->windowHandle();
    const QPointF local = over->mapTo(over->window(), at);
    qt_handleWheelEvent(window, local, window->mapToGlobal(local), QPoint(), QPoint(0, angleDelta), Qt::NoModifier, phase);
    QCoreApplication::processEvents();
#else
    Q_UNUSED(over);
    Q_UNUSED(at);
    Q_UNUSED(angleDelta);
    Q_UNUSED(phase);
#endif
}

inline void turnWheel(QWidget* over, int angleDelta = -kWheelNotch, Qt::ScrollPhase phase = Qt::NoScrollPhase) {
    turnWheel(over, over->rect().center(), angleDelta, phase);
}

}
