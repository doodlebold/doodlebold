#pragma once

#include "core/options/AppOptions.h"

#include <QSize>

#include <iterator>

class QScreen;

// Options › View › UI size › Automatic: the size Doodlebold draws its interface at when none is chosen, picked from the screen it
// starts on.
namespace doodlebold::ui_size {

// The main window's least size at each listed UI size (AppOptions::kUiSizes, in order), px: the largest tools/screen_fit.py
// measured on its screens, on Linux and on Windows (on a narrow screen the quick bar no longer fits beside the menus and takes a row
// of its own, so the window is tallest there). Windows' fonts make the window up to 3 px wider, and at 90 % on a 1280 px wide screen
// they move the quick bar to its own row: 776 px tall, where Linux needs 748. A test checks the window never needs more.
inline constexpr QSize kMainWindowLeast[] = {{382, 441},  {573, 621},   {693, 776},   {757, 849},
                                             {944, 1065}, {1132, 1259}, {1508, 1679}, {2259, 2515}};
static_assert(std::size(kMainWindowLeast) == std::size(AppOptions::kUiSizes));

// Room left in the work area for the window's own title bar, which the desktop draws outside the window, logical px: about what
// Windows 11 and KDE give one (30 to 32). Qt reports a window's frame only once the window shows, after the size is picked, so it
// is a named allowance. With it a 1440 x 900 screen gets 90 %: at 100 % its window is 817 px tall at the width it opens at, which
// would leave 3 px of the 852 with the title bar, and 849 at its least width, which doesn't fit. The rule counts the worst width
// and doesn't take the 3 px: some desktops draw title bars taller than 32 px.
inline constexpr int kTitleBarRoom = 32;  // ui-tokens: allow: the desktop's title bar, not drawn by Doodlebold

// The screen height, logical px, up to which the automatic size is at most 100 %; above it the interface keeps the share of the
// screen it has on a screen this tall (the largest listed size up to 100 % x height / 1440). 1440 is the tallest screen commonly
// used at 100 %, so 1440p and 2560 x 1600 stay at 100 %, while a 4K screen at 100 % gets 150 % (2160 / 1440) and 5K 200 %,
// where 100 % would look small. Chosen from pictures of the main window on 4K at 100, 150 and 200 %; a lower height (1080) would
// give 4K 200 % and lift 1440p to 125 %.
inline constexpr int kLargestScreenAtFullSize = 1440;  // ui-tokens: allow: a screen's height, not a size in the interface

// The largest listed size whose main window, with its title bar, fits `workArea`, and no larger than the screen's height allows
// (kLargestScreenAtFullSize); the smallest listed size when none fits.
int automatic(const QSize& workArea, const QSize& screen);
// The same for a screen.
int automatic(const QScreen* screen);

}
