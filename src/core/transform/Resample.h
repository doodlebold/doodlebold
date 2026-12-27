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

// The Transform tool has a quality for the final result and lower ones for the preview and dragging. Each is smoother than the
// one before it when a layer is scaled or rotated: Nearest takes the one pixel under each place (blocky, exact for pixel art);
// Bilinear blends the 2 × 2 round it, Bicubic 4 × 4, Lanczos 2 4 × 4 and Lanczos 3 6 × 6 (sharper, with a little ringing at hard
// edges), each widened as much as the transform shrinks the picture so that small results don't sparkle.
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

// Whether each corner of the quad turns the same way, none lying on the line through its neighbours. Only then does the
// projective mapping keep its horizon (where it runs off to infinity) off the box: a corner pulled in past the diagonal (a dart)
// or a crossed box (a bow-tie) put it through the picture, which broke into slivers and drew the warp lines off the canvas.
bool isConvex(const Quad& q);
// The Perspective a quad is carried with: `perspective` for a convex quad, 0 for any other, which the bilinear mapping alone
// carries. resample, pointLanding, landingOf, landingBounds and the GPU preview all go through it, so they agree.
double perspectiveFor(const Quad& q, double perspective);

// How far outside the quad's outline, in destination pixels, a result may reach: a smooth quality's soft edge, its kernel's
// radius at the quad's scale along its sides, and a pixel; nothing for a quad that isn't convex, whose fold would show there.
// resample, landingOf and the GPU preview clip what lies farther out, and the warp lines and the carried outline are clipped to
// the outline itself. A quad with a corner nearly on the diagonal had spread its soft edge, magnified there by Perspective,
// over a hundred pixels out.
double outlineBand(const QRect& sourceRect, const Quad& dest, Interpolation interpolation);
// Tests only: off, results aren't clipped to the outline, as before the clip, so a test can compare the two.
std::atomic<bool>& clipToTheBox();

// Whether the box keeps its axes (Resize): resample then works it out by columns and rows, not a pixel at a time.
bool keepsAxes(const Quad& q, double perspective);
// Tests only: set, a box that keeps its axes is worked out a pixel at a time, as any other box is, from its corners' own sum
// (QuadMap::g), so a test can check that its columns and rows give the same pixels.
std::atomic<bool>& pixelByPixel();

// The pixels of sourceRect carried onto the quad. With Nearest, each destination pixel whose centre lies inside the quad takes the
// source pixel at that place; the smooth qualities weigh the pixels round that place, and what lies outside sourceRect counts as
// transparent, so the result's edge is soft and reaches a little past the quad (landingBounds). `perspective` blends the mapping
// towards a projective one. An identity quad, or one moved by whole pixels, reproduces the source exactly in every quality. A
// selection ends at the canvas; a layer's mask (SelectionMask::keepsOffCanvas), as a layer's pixels, keeps what lands past it,
// here and in moveExactly.
TiledImage resample(const TiledImage& src, const QRect& sourceRect, const Quad& dest, Interpolation interpolation,
                    double perspective = 0.0);
SelectionMask resample(const SelectionMask& src, const QRect& sourceRect, const Quad& dest, Interpolation interpolation,
                       double perspective = 0.0);
// A layer's mask carried with its painting (carryMask): as resample, but where the kernel reaches past sourceRect it weighs only the
// pixels inside, so the mask keeps its value at the box's edge. The painting's own soft edge fades the result there already; the
// mask fading with it would fade it twice. Writes nothing where the kernel reaches no pixel of the box. Nearest as resample.
SelectionMask resampleCarried(const SelectionMask& src, const QRect& sourceRect, const Quad& dest, Interpolation interpolation,
                              double perspective = 0.0);

// The box round everything resample can write for this quad and quality: the quad's own, and with a smooth quality the soft edge
// past it.
QRect landingBounds(const QRect& sourceRect, const Quad& dest, Interpolation interpolation, double perspective);

// A smooth quality's kernel as resample weighs with it, for the GPU preview to weigh with the same: its value at a distance d (in
// source pixels, 0 ≤ d < radius) lies on the straight line between samples ⌊d · perSourcePixel⌋ and the one after.
struct KernelSamples {
    double radius;
    int perSourcePixel;
    const std::vector<double>* samples;
};
KernelSamples kernelSamples(Interpolation smooth);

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

// Where moveExactly or resampleCarried of a mask full over `box` would hold coverage (full wherever they write), in the listed tiles alone, of a mask like `like`
// (its size and reach): what carryMask needs to know of the box's landing, in the tiles a layer's mask holds, however far the
// box reaches.
SelectionMask landingOf(const SelectionMask& like, const QRect& box, Turn turn, const QPoint& offset, const std::vector<TileCoord>& tiles);
SelectionMask landingOf(const SelectionMask& like, const QRect& box, const Quad& dest, Interpolation interpolation, double perspective,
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
