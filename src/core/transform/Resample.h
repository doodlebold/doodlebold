#pragma once

#include "core/raster/TiledImage.h"
#include "core/selection/SelectionMask.h"

#include <QPoint>
#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QTransform>

#include <array>
#include <atomic>
#include <functional>
#include <vector>

// Transform Layer (Resize, Rotate, Freeform, Deform), Flip Horizontal / Vertical and Rotate 90°: pure functions on
// rasters; the layer and its selection go through the same resampler. Pixel (i, j) has its centre at (i + 0.5, j + 0.5).
namespace doodlebold::transform {

// The Transform tool has a quality for the final result and lower ones for the preview and dragging.
// TODO(reimplement): each quality should give a smoother result than the one before it when a layer is scaled or rotated. For now
// every option gives nearest neighbour.
enum class Interpolation {
    Nearest,
    Bilinear,
    Bicubic,
    Lanczos2,
    Lanczos3
};

Interpolation interactiveQuality(Interpolation final, Interpolation preview, Interpolation dragging, bool isDragging);

// Where the corners of the source land (TL, TR, BR, BL). Resize, Rotate, Freeform and Deform all reduce to four corners
// and one bilinear mapping, so this describes any transform.
struct Quad {
    std::array<QPointF, 4> corner;

    static Quad of(const QRectF& r);
    Quad transformed(const QTransform& t) const;
    bool operator==(const Quad&) const = default;
};

// Each destination pixel whose centre lies inside the quad takes the source pixel at that place (nearest neighbour). `perspective`
// blends the mapping towards a projective one. An identity quad reproduces the source exactly. A selection ends at the canvas; a
// layer's mask (SelectionMask::keepsOffCanvas), as a layer's pixels, keeps what lands past it, here and in moveExactly.
TiledImage resample(const TiledImage& src, const QRect& sourceRect, const Quad& dest, Interpolation interpolation,
                    double perspective = 0.0);
SelectionMask resample(const SelectionMask& src, const QRect& sourceRect, const Quad& dest, Interpolation interpolation,
                       double perspective = 0.0);

// Where points of sourceRect land on dest, by the mapping resample and the GPU preview carry pixels with: bilinear, blended
// towards the projective one by `perspective`. They blend the place each pixel reads from, this the place a point lands: the
// two agree at 0 and 1, and for a parallelogram at any blend, and differ a little between. For drawing over the picture (the
// selection's outline while a box is dragged, the transform box's warp lines), not for pixels.
std::function<QPointF(const QPointF&)> pointLanding(const QRect& sourceRect, const Quad& dest, double perspective);

// Flipped or turned by 90° about the area's centre (a quarter turn keeps the centre, rounded down for an odd side difference),
// then shifted by offset. Turn::None with an offset is Cut & Nudge.
enum class Turn {
    None,
    FlipHorizontal,
    FlipVertical,
    Rotate180,
    Clockwise,
    CounterClockwise
};
QRect movedArea(const QRect& area, Turn turn, const QPoint& offset = {});
TiledImage moveExactly(const TiledImage& src, const QRect& area, Turn turn, const QPoint& offset = {});
SelectionMask moveExactly(const SelectionMask& src, const QRect& area, Turn turn, const QPoint& offset = {});
TiledImage moveExactly(const TiledImage& src, const QRect& area, Turn turn, const QPoint& offset, const QSize& target);
SelectionMask moveExactly(const SelectionMask& src, const QRect& area, Turn turn, const QPoint& offset, const QSize& target);

// Where moveExactly or resample of a mask full over `box` would hold coverage, in the listed tiles alone, of a mask like `like`
// (its size and reach): what carryMask needs to know of the box's landing, in the tiles a layer's mask holds, however far the
// box reaches.
SelectionMask landingOf(const SelectionMask& like, const QRect& box, Turn turn, const QPoint& offset, const std::vector<TileCoord>& tiles);
SelectionMask landingOf(const SelectionMask& like, const QRect& box, const Quad& dest, double perspective,
                        const std::vector<TileCoord>& tiles);

// Image Size: the canvas's pixels scaled to a canvas of `target`, each axis on its own. Nearest keeps every pixel's value whole
// (pixel art); Bilinear and Bicubic blend the pixels round each one, widened when shrinking so that every source pixel counts.
// What lies past the canvas's edge is left out.
enum class ScaleFilter {
    Nearest,
    Bilinear,
    Bicubic
};
TiledImage scaleCanvas(const TiledImage& src, const QSize& target, ScaleFilter filter);
SelectionMask scaleCanvas(const SelectionMask& src, const QSize& target, ScaleFilter filter);

// A move or transform whose box reaches no farther than TiledImage::nearArea() goes over every tile of it; one reaching farther
// visits only the tiles its content lands on. Set, the second way is always taken, so tests can check both give the same pixels.
std::atomic<bool>& visitOnlyLandingTiles();

}
