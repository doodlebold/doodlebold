#pragma once

#include "core/raster/TiledImage.h"
#include "core/selection/SelectionMask.h"
#include "core/selection/WandMode.h"

#include <QPoint>

#include <atomic>
#include <optional>

namespace doodlebold::selection {

struct WandOptions {
    WandMode mode = WandMode::EnclosedTransparent;
    int colourThreshold = 0;    // 0…255: how far a pixel's colour may be from the clicked one's, in its most different channel
    int transparencyRange = 0;  // 0…255: how solid a pixel may be and still count as transparent
    int gapTolerance = 0;       // px: gaps in the lines about this wide are closed
    bool antialias = true;      // a soft edge, one pixel wide, outside the area
    bool eightConnected = false;  // with gapTolerance 0 only
};

// The area around `seed` in `source`: the Magic Wand selects it and the Bucket fills it. Pixels are compared by their
// premultiplied colour, so every fully transparent pixel is the same colour. A seed off the image finds nothing.
// Enclosed Transparent Area goes on under the lines around it to their darkest part. Any number of threads gives the same mask.
SelectionMask magicWand(const TiledImage& source, const QPoint& seed, const WandOptions& options);
// None once `stop` is set, from another thread: the area isn't wanted any more.
std::optional<SelectionMask> magicWand(const TiledImage& source, const QPoint& seed, const WandOptions& options,
                                       const std::atomic<bool>& stop);
}
