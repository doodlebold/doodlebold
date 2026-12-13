#pragma once

#include "core/options/AppOptions.h"

#include <QSize>

#include <iterator>

class QScreen;

// Options › View › UI size › Automatic: the size Doodlebold draws its interface at when none is chosen, picked from the screen it
// starts on.
namespace doodlebold::ui_size {

// The main window's least size at each listed UI size (AppOptions::kUiSizes, in order), px: the largest tools/screen_fit.py
// measured on its screens (on a narrow screen the quick bar no longer fits beside the menus and takes a row of its own, so the
// window is tallest there). A test checks the window never needs more.
inline constexpr QSize kMainWindowLeast[] = {{381, 441},  {570, 621},   {693, 748},   {754, 849},
                                             {944, 1065}, {1132, 1259}, {1508, 1679}, {2259, 2515}};
static_assert(std::size(kMainWindowLeast) == std::size(AppOptions::kUiSizes));

// Room left in the work area for the window's own title bar, which the desktop draws outside the window, logical px: about what
// Windows 11 and KDE give one (30 to 32). With it a 1440 x 900 screen gets 90 %: at 100 % its window is 817 px tall there,
// leaving 3 px of the 852 with the title bar, and on a narrower screen 849, which doesn't fit.
inline constexpr int kTitleBarRoom = 32;  // ui-tokens: allow: the desktop's title bar, not drawn by Doodlebold

// The largest listed size up to 100 % (the interface as designed) whose main window, with its title bar, fits `workArea`; the
// smallest listed size when none fits.
int automatic(const QSize& workArea);
// The same for a screen.
int automatic(const QScreen* screen);

}
