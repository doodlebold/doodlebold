#pragma once

#include "ui/Theme.h"

#include <QApplication>
#include <QDir>
#include <QPainter>
#include <QPixmap>
#include <QString>
#include <QWidget>

#include <cmath>

namespace doodlebold::test {

// Screenshots of widgets for visual review. Tests always render them (so painting code runs), but only write PNGs
// when DOODLEBOLD_SCREENSHOT_DIR names a directory, e.g.
//   DOODLEBOLD_SCREENSHOT_DIR=/tmp/shots ctest --test-dir build -R doodlebold_ui_tests
// Returns false only if a requested file could not be written.
inline bool saveScreenshot(const QPixmap& shot, const QString& name) {
    const QString dir = qEnvironmentVariable("DOODLEBOLD_SCREENSHOT_DIR");
    if (dir.isEmpty())
        return true;
    QDir().mkpath(dir);
    return shot.save(QDir(dir).filePath(name + QStringLiteral(".png")));
}

// A dialog with its tip (PointingTip), as the screen shows the two windows together.
inline QPixmap grabWithTip(QWidget& dialog, QWidget& tip) {
    if (!tip.isVisible())
        return dialog.grab();
    const QRect all = dialog.geometry().united(tip.geometry());
    QPixmap shot(all.size());
    shot.fill(Theme::color(Theme::Token::Window));
    QPainter p(&shot);
    p.drawPixmap(dialog.geometry().topLeft() - all.topLeft(), dialog.grab());
    p.drawPixmap(tip.geometry().topLeft() - all.topLeft(), tip.grab());
    return shot;
}

// A length a test reads off the 100 % design (a row's parts, a click's offset, a least size), at the UI size the run draws at
// (DOODLEBOLD_TEST_UI_SIZE), rounded as the interface rounds it. At 100 % it is `design` itself.
inline int px(int design) {
    return Theme::scaled(design);
}
inline double pxF(double design) {
    return Theme::scaledF(design);
}
// A count of pixels in an area read off the 100 % design (pixels that differ in a region), at the UI size: × the size squared.
inline int pxArea(int design) {
    const double scale = Theme::scaledF(1.0);
    return int(std::lround(design * scale * scale));
}

inline void applyTheme() {
    // Doodlebold's own theme, so screenshots do not depend on the desktop's; DOODLEBOLD_SCREENSHOT_THEME=auto shows the desktop's
    // (the COSMIC theme where there is one), for looking at it by hand.
    const bool desktop = qEnvironmentVariable("DOODLEBOLD_SCREENSHOT_THEME") == QLatin1String("auto");
    Theme::apply(*qobject_cast<QApplication*>(QCoreApplication::instance()), desktop ? Theme::Source::Auto : Theme::Source::BuiltIn);
}

}
