#pragma once

#include <QObject>

class QApplication;

namespace doodlebold {

// The mouse wheel over a control that only lies under the pointer doesn't change it: over a closed select box (QComboBox), and
// over a spin box or slider without the keyboard's focus, the wheel goes on to what's around it, so a panel, page or list still
// scrolls (feedback, 2026-11-22: \"Dropdowns can stop mouse scrolling events even when they are not focused, but hovered
// on"). An open list, a focused spin box or slider, and scroll bars take the wheel as usual. ValueBar follows the same rule
// in its own wheel handler.
// In a dialog the wheel scrolls the page and never changes a setting under the pointer, focused or not (round 5, 2026-12-15:
// scrolling Options changed a setting that passed under the pointer, as Qt gives a spin box the focus with the wheel itself).
// Anywhere, the wheel never gives a setting the keyboard's focus, so only one the user clicked into is a focused one.
class HoverWheelGuard : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;

    // Once per application; again does nothing.
    static void install(QApplication& app);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
};

}
