#pragma once

#include "core/layers/LayerStack.h"
#include "core/raster/TiledImage.h"
#include "core/selection/SelectionMask.h"

#include <QImage>
#include <QPoint>

#include <optional>
#include <vector>

class QMimeData;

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
// covers them, weighted by its coverage (a text layer's drawn pixels, as a plain layer) and without its styles, or all of them with no
// selection.
LayerNode copyLayer(const LayerNode& node, const SelectionMask* selection);
// Whether the layer, or anything in the folder, holds pixels.
bool holdsPixels(const LayerNode& node);

// The picture as a layer's pixels at its offset, the part past the canvas kept (as far as TiledImage::paintArea).
TiledImage toPixels(const ClipboardImage& clip, const QSize& canvas);

// Whether the picture Qt hands over already decoded (QMimeData::imageData) may be pasted, when the clipboard holds none of the allowed
// formats' bytes.
enum class SystemPicture {
    // X11 and Wayland: there Qt makes it from another program's bytes under any image/ type, decoded by their content among every
    // installed picture reader (shown on Qt 6.11.3: an SVG offered as image/png came back drawn), which the allow-list keeps out.
    // Windows too, while a program offers bytes under Qt's own name for a picture, which Qt decodes in the same way.
    Never,
    // Windows and macOS: the system's own picture (a Windows bitmap), taken only when no image/ type is offered at all, as Qt would
    // otherwise make it from those bytes in the same way. Also offscreen, where the clipboard is the program's own.
    WhenNoPictureBytes,
};
// Which of them the platform the program runs on takes, with what is on its clipboard now.
SystemPicture systemPictureHere();

// Another program's picture on the clipboard: the first allowed format (io::kAllowedPictureFormats) whose MIME type it offers and whose
// bytes decode with the allow-list's readers, within the decode budget; else the system's picture where `system` takes it; else,
// read in the same way, the PNG that Windows programs offer under that name, not as image/png: with an image/ type beside it that isn't
// allowed (SVG, WebP), it is the only one left. Null if none.
QImage pastedPicture(const QMimeData& mime, SystemPicture system);
// Whether pastedPicture may find one there, without decoding anything.
bool offersPicture(const QMimeData& mime, SystemPicture system);

}
}
