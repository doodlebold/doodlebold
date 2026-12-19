#pragma once

#include "core/transform/Resample.h"

#include <QPointF>
#include <QPolygonF>
#include <QRect>

#include <array>
#include <vector>

// Warp: the transform box carried through a smooth surface over an n × n grid of cells, whose (n + 1) × (n + 1) points are dragged
// one at a time or a cell's four together, to wrap a picture round a cylinder or along a curve.
namespace doodlebold::transform {

// The cardinal spline's tension τ (WarpSurface): a point's slope is τ times the step from the point before it to the point after.
// ½ makes it Catmull-Rom's, the one value for which evenly spaced points give a straight line at an even pace, so a fresh grid is
// the box itself; others bow a straight row of points (less) or overshoot (more). The GPU preview's shader takes it too.
inline constexpr double kWarpTension = 0.5;
// Newton's method's steps from a mesh piece's estimate of a pixel's place to the surface's own (resample, and the GPU preview's
// shader): each roughly squares the error, so from the estimate's fraction of a pixel two leave a small fraction of one
// (Warp.PixelsReadOnTheSurface: 0.01 px against 0.11 px from the pieces alone).
inline constexpr int kWarpNewtonSteps = 2;

struct Warp {
    // Cells along each side: from 1 (the four corners alone, a bilinear box) to 10; 3 unless chosen. More cells bend more finely
    // but take more points to shape; past 10 the points' handles crowd a box of ordinary size on the screen.
    static constexpr int kFewestCells = 1;
    static constexpr int kMostCells = 10;
    static constexpr int kDefaultCells = 3;

    int cells = kDefaultCells;
    std::vector<QPointF> point;  // row by row from the top-left: point i of row j is point[j * (cells + 1) + i]

    // A grid with its points evenly spaced over the box's source rectangle, carried to where the quad puts them (pointLanding):
    // over Quad::of(box) at no perspective, the box as it is.
    static Warp over(const QRect& box, const Quad& quad, double perspective, int cells);

    int side() const { return cells + 1; }
    QPointF& at(int i, int j) { return point[static_cast<std::size_t>(j * side() + i)]; }
    const QPointF& at(int i, int j) const { return point[static_cast<std::size_t>(j * side() + i)]; }
    Quad corners() const;
    bool operator==(const Warp&) const = default;
};

// The smooth surface through every point of a warp, as a function of (u, v) in the unit square (the box's source rectangle scaled
// to it): a tensor-product Catmull-Rom spline (Catmull and Rom, "A class of local interpolating splines", 1974). Along each row
// and then down, a cell's curve is the cubic through its two points whose slope at each is half the way from the point before it
// to the point after, so the surface passes through every point with no crease along the grid lines. Past the grid's ends the
// missing point is its neighbour reflected through the end point (P₋₁ = 2 P₀ − P₁), so an evenly spaced row stays straight to
// its end: a grid whose points lie on a bilinear box (a fresh grid, or one laid over a Deform box with no perspective) is that box
// exactly, and one cell is the bilinear box of its four corners.
class WarpSurface {
public:
    explicit WarpSurface(const Warp& warp);

    QPointF at(double u, double v) const;
    // The place, and the surface's slopes along u and along v there, in destination pixels per unit of the square.
    void at(double u, double v, QPointF& place, QPointF& alongU, QPointF& alongV) const;
    int cells() const { return m_cells; }

private:
    // A point of the grid widened by one reflected point each way.
    const QPointF& widened(int i, int j) const { return m_widened[static_cast<std::size_t>((j + 1) * (m_cells + 3) + (i + 1))]; }
    void sum(double u, double v, bool slopes, QPointF& place, QPointF& alongU, QPointF& alongV) const;

    int m_cells;
    std::vector<QPointF> m_widened;
};

// The surface cut into small pieces, each the bilinear box of four of its places: piece (a, b) covers u from a / across to
// (a + 1) / across and v likewise. The resampler finds which piece a pixel lies in and refines the place there on the surface
// itself; the GPU preview draws the pieces. Pieces are at most about `mostSpan` destination pixels across.
struct WarpMesh {
    int across = 0;  // pieces along each side
    std::vector<QPointF> vertex;  // (across + 1)², row by row

    static WarpMesh of(const WarpSurface& surface, double mostSpan);
    const QPointF& at(int a, int b) const { return vertex[static_cast<std::size_t>(b * (across + 1) + a)]; }
    // The places round the unit square's edge, clockwise from the top-left as the box's corners go: the warped box's outline.
    QPolygonF outline() const;
};

// Where points of sourceRect land on the warp's surface: for drawing over the picture (the selection's outline while a warp is
// open, the box's grid lines), and for the GPU preview.
std::function<QPointF(const QPointF&)> pointLanding(const QRect& sourceRect, const Warp& warp);

// The warp's counterparts of resample, resampleCarried, landingBounds and landingOf for a quad (Resample.h), which behave as they
// do there. Each destination pixel reads the place the surface takes it from, found in the piece of a fine mesh it lies in and
// refined on the surface by Newton's method, so straight lines in the picture bend smoothly, not in facets, and the outline is the
// surface's own curve, not the pieces' straight sides. Where pieces overlap
// (a fold, or a warp whose surface crosses itself) the piece later in the grid, by rows from the top, lies on top. Where the
// surface folds back over itself, the result is clipped to the warped outline (by the nonzero winding rule, so a region the
// outline wraps twice stays) and has no soft edge past it, as a quad that isn't convex has none.
TiledImage resample(const TiledImage& src, const QRect& sourceRect, const Warp& warp, Interpolation interpolation);
SelectionMask resample(const SelectionMask& src, const QRect& sourceRect, const Warp& warp, Interpolation interpolation);
SelectionMask resampleCarried(const SelectionMask& src, const QRect& sourceRect, const Warp& warp, Interpolation interpolation);
QRect landingBounds(const QRect& sourceRect, const Warp& warp, Interpolation interpolation);
SelectionMask landingOf(const SelectionMask& like, const QRect& box, const Warp& warp, Interpolation interpolation,
                        const std::vector<TileCoord>& tiles);

// The pieces resample lays for the warp, as the GPU preview draws them: two triangles each, every corner its place and its (u, v)
// in the unit square, the ring past the outline first, the pieces at most about `mostSpan` destination pixels across.
struct WarpTriangles {
    std::vector<std::array<float, 4>> corners;  // x, y, u, v
    double piece = 0.0;                         // a piece's side in the unit square, inside the ring
};
WarpTriangles warpTriangles(const QRect& sourceRect, const Warp& warp, Interpolation interpolation, double mostSpan);
}
