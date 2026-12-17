#pragma once

#include <QObject>

class QApplication;
class QWidget;

namespace doodlebold {

// A window opens within its screen's work area (the screen less its taskbars): at a large UI size on a small screen a dialog's
// opening size, or a least size set by hand, could be larger than the screen, leaving its buttons out of reach. As a window is
// about to show, a least size set larger than the work area is lowered to it and an opening size larger than it is shrunk to it.
// A least size its layout needs can't be lowered: that window doesn't fit this screen at this UI size. And a window with wrapped text
// made narrower than its text allows at its height grows taller to show it: Qt gives a window its least height without the text's
// wrapping, so at its least size the text was cut short.
class WindowFit : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;

    // Once per application; again does nothing.
    static void install(QApplication& app);
    // What install() does to each window as it shows.
    static void fit(QWidget* window);
    // And as it shows or is resized.
    static void showWrappedText(QWidget* window);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
};

}
