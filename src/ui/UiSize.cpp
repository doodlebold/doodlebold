#include "ui/UiSize.h"

#include <QScreen>

#include <algorithm>

namespace doodlebold::ui_size {

int automatic(const QSize& workArea, const QSize& screen) {
    const int most = std::max(AppOptions::kDefaultUiSize, AppOptions::kDefaultUiSize * screen.height() / kLargestScreenAtFullSize);
    int chosen = AppOptions::kUiSizes[0];
    for (std::size_t i = 0; i < std::size(AppOptions::kUiSizes); ++i) {
        const QSize least = kMainWindowLeast[i];
        if (AppOptions::kUiSizes[i] <= most && least.width() <= workArea.width() && least.height() + kTitleBarRoom <= workArea.height())
            chosen = AppOptions::kUiSizes[i];
    }
    return chosen;
}

int automatic(const QScreen* screen) {
    return screen ? automatic(screen->availableGeometry().size(), screen->size()) : AppOptions::kDefaultUiSize;
}

}
