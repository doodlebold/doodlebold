#include "ui/WindowFit.h"

#include <QApplication>
#include <QLayout>
#include <QScreen>
#include <QWidget>

#include <algorithm>

namespace doodlebold {

void WindowFit::install(QApplication& app) {
    if (!app.findChild<WindowFit*>(QString(), Qt::FindDirectChildrenOnly))
        app.installEventFilter(new WindowFit(&app));
}

void WindowFit::fit(QWidget* window) {
    const QScreen* screen = window->screen();
    if (!screen || window->isMaximized() || window->isFullScreen())
        return;
    const QSize area = screen->availableGeometry().size();
    // What the window's contents need can't be given up: below that they would be squeezed and cut off.
    const QSize needed = window->layout() ? window->layout()->totalMinimumSize() : QSize(0, 0);
    const QSize least = window->minimumSize();
    if (least.width() > area.width() || least.height() > area.height())
        window->setMinimumSize(least.boundedTo(area).expandedTo(needed));
    if (window->width() > area.width() || window->height() > area.height())
        window->resize(window->size().boundedTo(area).expandedTo(window->minimumSize()));
}

void WindowFit::showWrappedText(QWidget* window) {
    const QLayout* layout = window->layout();
    if (!layout || !layout->hasHeightForWidth() || window->isMaximized() || window->isFullScreen())
        return;
    int needed = std::min(layout->totalMinimumHeightForWidth(window->width()), window->maximumHeight());
    if (const QScreen* screen = window->screen())
        needed = std::min(needed, screen->availableGeometry().height());
    if (window->height() < needed)
        window->resize(window->width(), needed);
}

// A Show reaches a window before its platform window is put on the screen, so the size it is given here is the size it opens at.
bool WindowFit::eventFilter(QObject* watched, QEvent* event) {
    if (event->type() != QEvent::Show && event->type() != QEvent::Resize)
        return false;
    auto* window = qobject_cast<QWidget*>(watched);
    const bool topLevel = window && window->isWindow() && (window->windowType() == Qt::Window || window->windowType() == Qt::Dialog);
    if (!topLevel)
        return false;
    if (event->type() == QEvent::Show)
        fit(window);
    showWrappedText(window);
    return false;
}

}
