#include "ui/HoverWheelGuard.h"

#include "ui/ValueBar.h"

#include <QAbstractSlider>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QScrollBar>
#include <QWheelEvent>
#include <QWindow>

namespace doodlebold {

namespace {

// A control whose value the wheel would change: a select box, a spin box, a slider or dial, or a value bar. A scroll bar only
// scrolls, so it isn't one.
bool isASetting(const QWidget* widget) {
    if (qobject_cast<const QComboBox*>(widget) || qobject_cast<const QAbstractSpinBox*>(widget) || qobject_cast<const ValueBar*>(widget))
        return true;
    return qobject_cast<const QAbstractSlider*>(widget) && !qobject_cast<const QScrollBar*>(widget);
}

bool inADialog(const QWidget* widget) {
    return qobject_cast<const QDialog*>(widget->window()) != nullptr;
}

// Whether the wheel over `widget` should pass it on: in a dialog, every setting; elsewhere a closed select box always, and another
// setting only while it hasn't the keyboard's focus (the user clicked into it, so the wheel is meant for it).
bool passesTheWheelOn(const QWidget* widget) {
    if (!isASetting(widget))
        return false;
    if (inADialog(widget) || qobject_cast<const QComboBox*>(widget))
        return true;
    // A value bar keeps this rule outside dialogs in its own wheel handler, which leaves the wheel ignored for what's around it.
    return !qobject_cast<const ValueBar*>(widget) && !widget->hasFocus();
}

QWidget* widgetOf(const QWindow* window) {
    for (QWidget* top : QApplication::topLevelWidgets())
        if (top->windowHandle() == window)
            return top;
    return nullptr;
}

// Qt gives a spin box or select box under the pointer the keyboard's focus with the wheel itself, before it hands the wheel on
// (their focus policy is Qt::WheelFocus), so a setting the wheel only passed over looked like one the user had clicked into, and
// took the wheel. A setting under the pointer stops taking the focus from the wheel as the wheel reaches its window; clicks and
// Tab still give it the focus.
void keepTheWheelFromGivingFocus(const QWindow* window, const QWheelEvent& wheel) {
    QWidget* top = widgetOf(window);
    if (!top)
        return;
    for (QWidget* w = top->childAt(wheel.position().toPoint()); w && w != top; w = w->parentWidget())
        if (isASetting(w) && w->focusPolicy() == Qt::WheelFocus)
            w->setFocusPolicy(Qt::StrongFocus);
}

}

void HoverWheelGuard::install(QApplication& app) {
    if (!app.findChild<HoverWheelGuard*>(QString(), Qt::FindDirectChildrenOnly))
        app.installEventFilter(new HoverWheelGuard(&app));
}

// The wheel goes to the control's parent, then on up until one takes it (a scroll area does). Qt 6 doesn't pass a wheel event
// it was handed this way on to the parents by itself, so a select box in a plain row of a scrolled panel stopped the scrolling.
bool HoverWheelGuard::eventFilter(QObject* watched, QEvent* event) {
    if (event->type() != QEvent::Wheel)
        return false;
    const auto* wheel = static_cast<QWheelEvent*>(event);
    if (const auto* window = qobject_cast<QWindow*>(watched)) {
        keepTheWheelFromGivingFocus(window, *wheel);
        return false;
    }
    auto* control = qobject_cast<QWidget*>(watched);
    if (!control || !passesTheWheelOn(control))
        return false;
    for (QWidget* w = control->parentWidget(); w; w = w->isWindow() ? nullptr : w->parentWidget()) {
        if (passesTheWheelOn(w))
            continue;
        QWheelEvent passed(w->mapFromGlobal(wheel->globalPosition()), wheel->globalPosition(), wheel->pixelDelta(), wheel->angleDelta(),
                           wheel->buttons(), wheel->modifiers(), wheel->phase(), wheel->inverted(), wheel->source());
        QCoreApplication::sendEvent(w, &passed);
        if (passed.isAccepted())
            break;
    }
    return true;
}

}
