#pragma once

#include "core/layers/LayerStack.h"
#include "core/raster/TiledImage.h"
#include "core/selection/SelectionMask.h"

#include <QImage>
#include <QPoint>

#include <optional>
#include <vector>

// Copy, cut and paste of layer pixels. The clipboard holds a straight-alpha 8-bit picture so it can go to and from the system
// clipboard; the layer's 16-bit pixels are only rounded at this boundary.
namespace doodlebold {

struct ClipboardImage {
    QImage image;   // Format_RGBA8888 (straight, not premultiplied)
    QPoint offset;
    // What other programs get from Copy: the same pixels over white, 24-bit without alpha (offered as a 24-bit
    // image/bmp). Null for a picture that came from outside.
    QImage onWhite;
    // The layers copied, bottom to top, with their properties, masks and folders' contents: what our own Paste puts back.
    // Empty for a picture from outside, which Paste makes one plain layer of. Their tiles are shared with the canvas they were
    // copied from until either is painted. `canvas` is that canvas's size.
    std::vector<LayerNode> layers = {};
    QSize canvas = {};

    bool isNull() const { return image.isNull() && layers.empty(); }
    // A picture from outside the application: placed so that it is centred on the canvas (it may stick out).
    static ClipboardImage centred(const QImage& picture, const QSize& canvas);
};

namespace clipboard {

std::optional<ClipboardImage> copy(const TiledImage& pixels, const SelectionMask* selection);
// A layer, or a folder with everything in it, as Copy takes it: its properties and mask kept, its pixels only where `selection`
// covers them, weighted by its coverage (a text layer's drawn pixels, as a plain layer), or all of them with no selection.
LayerNode copyLayer(const LayerNode& node, const SelectionMask* selection);
// Whether the layer, or anything in the folder, holds pixels.
bool holdsPixels(const LayerNode& node);

// The picture as a layer's pixels at its offset, the part past the canvas kept (as far as TiledImage::paintArea).
TiledImage toPixels(const ClipboardImage& clip, const QSize& canvas);

}
}
