#include "core/transform/Resample.h"

#include "core/transform/Warp.h"
#include "core/util/Maths.h"
#include "core/util/ParallelFor.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <mutex>
#include <numbers>
#include <type_traits>
#include <vector>

namespace doodlebold::transform {

namespace {

constexpr int kTile = Tile::kSize;
int floorDiv(int a, int b) {
    return a >= 0 ? a / b : -((-a + b - 1) / b);
}

template <int N> struct Plane {
    QRect rect;
    std::vector<std::uint16_t> v;

    bool empty() const { return v.empty(); }
    bool contains(int x, int y) const { return rect.contains(x, y); }
    const std::uint16_t* at(int x, int y) const {
        return &v[(static_cast<std::size_t>(y - rect.top()) * rect.width() + (x - rect.left())) * N];
    }
    std::uint16_t* at(int x, int y) { return &v[(static_cast<std::size_t>(y - rect.top()) * rect.width() + (x - rect.left())) * N]; }

    struct Cursor {
        const Plane* plane;
        const std::uint16_t* at(int x, int y) { return plane->at(x, y); }
        const std::uint16_t* run(int x, int y) { return plane->at(x, y); }
    };
    Cursor cursor() const { return {this}; }
    // The parts of its rect, a tile at a time (a mask's plane is the canvas's size at most).
    template <typename Visit> void forEachTile(Visit&& visit) const {
        for (int ty = floorDiv(rect.top(), kTile); ty <= floorDiv(rect.bottom(), kTile); ++ty)
            for (int tx = floorDiv(rect.left(), kTile); tx <= floorDiv(rect.right(), kTile); ++tx)
                visit(TiledImage::tileRect(tx, ty).intersected(rect));
    }
};

// A layer's pixels, read in its tiles where they are: content moved far apart holds mostly nothing between, so the box round it
// isn't copied whole. A cursor keeps the last tile it read, as neighbouring pixels read the same one.
struct ImageSource {
    const TiledImage* image = nullptr;
    QRect rect;

    bool empty() const { return rect.isEmpty(); }
    bool contains(int x, int y) const { return rect.contains(x, y); }

    struct Cursor {
        const TiledImage* image;
        int tx = std::numeric_limits<int>::min(), ty = std::numeric_limits<int>::min();
        const Tile* tile = nullptr;
        const std::uint16_t* at(int x, int y) {
            static const std::array<std::uint16_t, 4> kNothing{};
            const int cx = floorDiv(x, kTile), cy = floorDiv(y, kTile);
            if (cx != tx || cy != ty) {
                tx = cx, ty = cy;
                tile = image->tile(cx, cy);
            }
            return tile ? tile->at(x - cx * kTile, y - cy * kTile) : kNothing.data();
        }
        // The pixels from (x, y) to the end of its tile's row, or null where there is no tile.
        const std::uint16_t* run(int x, int y) {
            const std::uint16_t* p = at(x, y);
            return tile ? p : nullptr;
        }
    };
    Cursor cursor() const { return {image}; }
    // The parts of its rect the image has tiles in.
    template <typename Visit> void forEachTile(Visit&& visit) const {
        for (const auto& [c, t] : image->tiles())
            if (const QRect part = c.pixelRect().intersected(rect); t && !part.isEmpty())
                visit(part);
    }
};

ImageSource planeOf(const TiledImage& img, const QRect& clip) {
    return {&img, img.contentBounds(false).intersected(clip)};
}

std::int64_t tilesIn(const QRect& r) {
    return std::int64_t{floorDiv(r.right(), kTile) - floorDiv(r.left(), kTile) + 1} * (floorDiv(r.bottom(), kTile) - floorDiv(r.top(), kTile) + 1);
}

void addTilesOf(const QRect& r, std::vector<TileCoord>& out) {
    for (int ty = floorDiv(r.top(), kTile); ty <= floorDiv(r.bottom(), kTile); ++ty)
        for (int tx = floorDiv(r.left(), kTile); tx <= floorDiv(r.right(), kTile); ++tx)
            out.push_back({tx, ty});
}

void sortUnique(std::vector<TileCoord>& tiles) {
    std::sort(tiles.begin(), tiles.end(), [](TileCoord a, TileCoord b) { return a.y != b.y ? a.y < b.y : a.x < b.x; });
    tiles.erase(std::unique(tiles.begin(), tiles.end()), tiles.end());
}

Plane<1> planeOf(const SelectionMask& m, const QRect& clip) {
    Plane<1> p;
    p.rect = m.bounds().intersected(clip);
    if (p.rect.isEmpty())
        return p;
    p.v.assign(static_cast<std::size_t>(p.rect.width()) * p.rect.height(), 0);
    for (int y = p.rect.top(); y <= p.rect.bottom(); ++y)
        m.row(y, p.rect.left(), p.rect.width(), p.at(p.rect.left(), y));
    return p;
}

// A layer mask's coverage read in its tiles where they are, past the canvas too: as ImageSource, a mask moved far from the
// canvas isn't copied whole with the room between.
struct MaskSource {
    const SelectionMask* mask = nullptr;
    QRect rect;

    bool empty() const { return rect.isEmpty(); }
    bool contains(int x, int y) const { return rect.contains(x, y); }

    struct Cursor {
        const SelectionMask* mask;
        int tx = std::numeric_limits<int>::min(), ty = std::numeric_limits<int>::min();
        const SelectionTile* tile = nullptr;
        const std::uint16_t* at(int x, int y) {
            static constexpr std::uint16_t kNothing = 0;
            const int cx = floorDiv(x, kTile), cy = floorDiv(y, kTile);
            if (cx != tx || cy != ty) {
                tx = cx, ty = cy;
                tile = mask->tile(cx, cy);
            }
            return tile ? tile->row(y - cy * kTile) + (x - cx * kTile) : &kNothing;
        }
        const std::uint16_t* run(int x, int y) {
            const std::uint16_t* p = at(x, y);
            return tile ? p : nullptr;
        }
    };
    Cursor cursor() const { return {mask}; }
    template <typename Visit> void forEachTile(Visit&& visit) const {
        for (const auto& [c, t] : mask->tiles())
            if (const QRect part = c.pixelRect().intersected(rect); t && !part.isEmpty())
                visit(part);
    }
    // Whether every tile under r is the shared full one.
    bool fullOver(const QRect& r) const {
        if (!rect.contains(r))
            return false;
        for (int ty = floorDiv(r.top(), kTile); ty <= floorDiv(r.bottom(), kTile); ++ty)
            for (int tx = floorDiv(r.left(), kTile); tx <= floorDiv(r.right(), kTile); ++tx)
                if (!SelectionMask::isFull(mask->tile(tx, ty)))
                    return false;
        return true;
    }
};

MaskSource storedPlaneOf(const SelectionMask& m, const QRect& clip) {
    return {&m, m.storedBounds().intersected(clip)};
}

// Where a layer mask of a canvas this size is moved whole tile by tile (TiledImage::nearArea's reach).
QRect nearAreaOf(const QSize& canvas) {
    return QRect(QPoint(0, 0), canvas)
        .adjusted(-TiledImage::kNearCanvas, -TiledImage::kNearCanvas, TiledImage::kNearCanvas, TiledImage::kNearCanvas);
}

double cross(const QPointF& a, const QPointF& b) {
    return a.x() * b.y() - a.y() * b.x();
}

struct QuadMap {
    QPointF a, e, f, g;
    QTransform projective;  // quad → unit square, for the Perspective blend
    QTransform toQuad;      // unit square → quad, its inverse
    bool hasProjective = false;
    double perspective = 0.0;

    // `squared`: an exact rectangle keeps its axes. Dragged by a handle on its left, its corners often add up to a rounding error
    // (1e-13) in place of 0, and it was worked out a pixel at a time, two to five times as slow. Taking the 0 changes the last bits
    // of where a pixel reads: a value on a rounding edge may move by one step of kChannelOne, and a Nearest pixel between two source
    // pixels may take the other, a whole row or column at once. Compared with a pixel at a time in every quality, in 720 drags with
    // the error: none moved in the 180 to any place; in the 540 to thirds, fifths and tenths of a pixel, about one smooth value in a
    // million moved, each by one step, and in 2 drags one or two Nearest rows took the row beside. Not for a mask carried in a smooth
    // quality (Edge::Holds): on the outermost pixels it divides by weights that all but cancel out, and there the last bits moved
    // values by as much as kChannelOne. Nor for a warp's pieces, whose places are refined on the surface, or with Perspective, which
    // keeps no axes.
    QuadMap(const Quad& q, double persp, bool squared = true) : perspective(perspectiveFor(q, persp)) {
        a = q.corner[0];
        e = q.corner[1] - q.corner[0];
        f = q.corner[3] - q.corner[0];
        g = q.corner[0] - q.corner[1] + q.corner[2] - q.corner[3];
        const auto& c = q.corner;
        const bool rectangle = c[0].x() == c[3].x() && c[1].x() == c[2].x() && c[0].y() == c[1].y() && c[2].y() == c[3].y();
        if (squared && rectangle && perspective == 0.0 && !pixelByPixel())
            g = {};
        if (perspective > 0.0)
            hasProjective = QTransform::quadToSquare(QPolygonF({q.corner[0], q.corner[1], q.corner[2], q.corner[3]}), projective);
        if (hasProjective)
            toQuad = projective.inverted();
    }

    // Whether it shrinks the same everywhere (Resize, Rotate, Freeform's parallelograms), and whether it keeps the axes too (Resize):
    // then a column's pixels all read the same u and a row's the same v, out of the same sums as for each pixel.
    bool affine() const { return g.x() == 0.0 && g.y() == 0.0 && !hasProjective; }
    bool keepsAxes() const { return affine() && e.y() == 0.0 && f.x() == 0.0; }

    QPointF bilinear(double u, double v) const { return a + e * u + f * v + g * (u * v); }

    // Where the destination pixels reading from the part (u0, v0) – (u1, v1) of the unit square lie. The bilinear mapping keeps a
    // rectangle's corners outermost; a blend towards the projective one lands near the line between where each puts a point,
    // and a margin of their distance apart covers a blend that leans off that line.
    QRectF lands(double u0, double v0, double u1, double v1) const {
        const std::array<QPointF, 4> corners{QPointF(u0, v0), QPointF(u1, v0), QPointF(u1, v1), QPointF(u0, v1)};
        QPolygonF points;
        double margin = 0.0;
        for (const QPointF& c : corners) {
            const QPointF b = bilinear(c.x(), c.y());
            points << b;
            if (hasProjective) {
                const QPointF p = toQuad.map(c);
                points << p;
                margin = std::max(margin, maths::hypot(p.x() - b.x(), p.y() - b.y()));
            }
        }
        return points.boundingRect().adjusted(-margin, -margin, margin, margin);
    }

    bool inverse(double x, double y, double& u, double& v) const {
        if (!inverseBilinear(x, y, u, v))
            return false;
        blend(x, y, u, v);
        return true;
    }

    // Where the bilinear mapping alone takes (x, y) from, before the Perspective blend.
    bool inverseBilinear(double x, double y, double& u, double& v) const {
        const QPointF h(x - a.x(), y - a.y());
        const double k2 = cross(g, f), k1 = cross(e, f) + cross(h, g), k0 = cross(h, e);
        const double scale = std::max(1e-12, maths::hypot(e.x(), e.y()) * maths::hypot(f.x(), f.y()));
        double roots[2];
        int n = 0;
        if (std::abs(k2) < 1e-9 * scale) {  // a parallelogram: linear
            if (std::abs(k1) < 1e-12 * scale)
                return false;
            roots[n++] = -k0 / k1;
        } else {
            const double disc = k1 * k1 - 4.0 * k0 * k2;
            if (disc < 0.0)
                return false;
            const double s = std::sqrt(disc);
            roots[n++] = (-k1 - s) / (2.0 * k2);
            roots[n++] = (-k1 + s) / (2.0 * k2);
        }
        double best = 1e300;
        for (int i = 0; i < n; ++i) {
            const double vv = roots[i];
            const double dx = e.x() + g.x() * vv, dy = e.y() + g.y() * vv;
            if (std::max(std::abs(dx), std::abs(dy)) < 1e-12)
                continue;
            const double uu = std::abs(dx) >= std::abs(dy) ? (h.x() - f.x() * vv) / dx : (h.y() - f.y() * vv) / dy;
            const double outside = std::max({0.0, -uu, uu - 1.0}) + std::max({0.0, -vv, vv - 1.0});
            if (outside < best) {
                best = outside;
                u = uu;
                v = vv;
            }
        }
        return best != 1e300;
    }

    // (u, v), from where the bilinear mapping takes (x, y), blended towards where the projective one does.
    void blend(double x, double y, double& u, double& v) const {
        if (hasProjective) {
            const QPointF p = projective.map(QPointF(x, y));
            u += (p.x() - u) * perspective;
            v += (p.y() - v) * perspective;
        }
    }

    // How far the place read moves in the source, in source pixels along each of its axes, when (x, y) moves by one destination pixel
    // in any direction: the length of each row of the mapping's derivative, the source being `w` × `h`. (u, v) is where the
    // bilinear mapping alone takes (x, y). A rotation keeps both at 1, shrinking by s makes them 1 / s; infinite where the mapping
    // folds over.
    QPointF sourceStep(double x, double y, double u, double v, double w, double h) const {
        // The bilinear mapping's derivative, the inverse of the forward one's at (u, v).
        const QPointF alongU = e + g * v, alongV = f + g * u;
        const double det = alongU.x() * alongV.y() - alongV.x() * alongU.y();
        if (det == 0.0)
            return {std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity()};
        double ux = alongV.y() / det, uy = -alongV.x() / det, vx = -alongU.y() / det, vy = alongU.x() / det;
        if (hasProjective) {
            // The projective one's: of (X / W, Y / W) for (X, Y, W) = the matrix times (x, y, 1).
            const double W = projective.m13() * x + projective.m23() * y + projective.m33();
            const QPointF p = projective.map(QPointF(x, y));
            const double pux = (projective.m11() - p.x() * projective.m13()) / W, puy = (projective.m21() - p.x() * projective.m23()) / W;
            const double pvx = (projective.m12() - p.y() * projective.m13()) / W, pvy = (projective.m22() - p.y() * projective.m23()) / W;
            ux += (pux - ux) * perspective, uy += (puy - uy) * perspective;
            vx += (pvx - vx) * perspective, vy += (pvy - vy) * perspective;
        }
        return {std::sqrt(ux * ux + uy * uy) * w, std::sqrt(vx * vx + vy * vy) * h};
    }

    // The most destination pixels one source pixel spans at the quad's corners, where the bilinear and projective mappings
    // stretch most, for a source `w` × `h`.
    double magnification(double w, double h) const {
        double most = 0.0;
        for (const double u : {0.0, 1.0})
            for (const double v : {0.0, 1.0}) {
                const QPointF alongU = e + g * v, alongV = f + g * u;
                most = std::max({most, std::sqrt(alongU.x() * alongU.x() + alongU.y() * alongU.y()) / w,
                                 std::sqrt(alongV.x() * alongV.x() + alongV.y() * alongV.y()) / h});
                if (hasProjective) {
                    // The projective mapping's step along u and v, measured over a small part of the square.
                    const QPointF at = toQuad.map(QPointF(u, v));
                    const double du = u == 0.0 ? kCornerProbe : -kCornerProbe, dv = v == 0.0 ? kCornerProbe : -kCornerProbe;
                    const QPointF byU = (toQuad.map(QPointF(u + du, v)) - at) / du, byV = (toQuad.map(QPointF(u, v + dv)) - at) / dv;
                    most = std::max(
                        {most, std::sqrt(byU.x() * byU.x() + byU.y() * byU.y()) / w, std::sqrt(byV.x() * byV.x() + byV.y() * byV.y()) / h});
                }
            }
        return most;
    }

    // How far into the unit square magnification() looks from each corner for the projective mapping's step: a hundredth of it,
    // close enough to the corner for the step there and far enough that rounding doesn't swamp it.
    static constexpr double kCornerProbe = 0.01;
};

// The box's outline, which every result is clipped to: a pixel whose centre lies farther outside it than `band` takes nothing. A
// box that isn't convex folds under the bilinear mapping, and one with a corner nearly on the diagonal is magnified without bound
// near it under Perspective; either way the picture reached far past the outline (outlineBand).
struct Outline {
    std::array<QPointF, 4> corner;
    double band;
    bool on;

    bool convex;

    Outline(const Quad& q, double b) : corner(q.corner), band(b), on(clipToTheBox()), convex(isConvex(q)) {}

    bool keeps(double x, double y) const { return !on || inside(x, y) || distance(x, y) <= band; }
    // Whether every pixel centre of r is kept without asking each: r's corners all inside a convex outline.
    bool keepsAll(const QRect& r) const {
        if (!on)
            return true;
        const double x0 = r.left() + 0.5, y0 = r.top() + 0.5, x1 = r.right() + 0.5, y1 = r.bottom() + 0.5;
        return convex && inside(x0, y0) && inside(x1, y0) && inside(x1, y1) && inside(x0, y1);
    }
    // By the crossing number: a ray from (x, y) crosses the outline an odd number of times from inside.
    bool inside(double x, double y) const {
        bool odd = false;
        for (std::size_t i = 0; i < 4; ++i) {
            const QPointF a = corner[i], b = corner[(i + 1) % 4];
            if ((a.y() > y) != (b.y() > y) && x < a.x() + (y - a.y()) * (b.x() - a.x()) / (b.y() - a.y()))
                odd = !odd;
        }
        return odd;
    }
    double distance(double x, double y) const {
        double least = std::numeric_limits<double>::infinity();
        for (std::size_t i = 0; i < 4; ++i) {
            const QPointF a = corner[i], ab = corner[(i + 1) % 4] - a, ap = QPointF(x, y) - a;
            const double length = ab.x() * ab.x() + ab.y() * ab.y();
            const double t = length > 0.0 ? std::clamp((ap.x() * ab.x() + ap.y() * ab.y()) / length, 0.0, 1.0) : 0.0;
            const QPointF off = ap - ab * t;
            least = std::min(least, off.x() * off.x() + off.y() * off.y());
        }
        return std::sqrt(least);
    }
};

template <int N, typename Fill, typename Emit> void renderTiles(const std::vector<TileCoord>& tiles, Fill&& fill, Emit&& deliver) {
    parallelFor(static_cast<int>(tiles.size()), [&](int index) {
        const TileCoord c = tiles[static_cast<std::size_t>(index)];
        std::vector<std::uint16_t> values(static_cast<std::size_t>(kTile) * kTile * N, 0);
        if (fill(c.x, c.y, values.data()))
            deliver(c.x, c.y, values);
    });
}

// Nearest: tile (tx, ty)'s `part` of a box that keeps its axes (Resize), into `values`; whether it holds anything. Which source
// column a pixel takes is worked out once a column, and which row once a row.
template <int N, typename Source>
bool readAlongAxes(const Source& source, const QRect& box, const QuadMap& map, const Outline& outline, int tx, int ty, const QRect& part,
                   std::uint16_t* values) {
    constexpr int kNowhere = std::numeric_limits<int>::min();  // a column that reads outside the box: no source column is numbered this
    double u, v;
    std::vector<int> columns(static_cast<std::size_t>(part.width()), kNowhere);
    for (int x = part.left(); x <= part.right(); ++x)
        if (map.inverse(x + 0.5, part.top() + 0.5, u, v) && u >= 0.0 && u <= 1.0)
            columns[static_cast<std::size_t>(x - part.left())] = std::min(box.left() + int(std::floor(u * box.width())), box.right());
    auto read = source.cursor();
    const bool whole = outline.keepsAll(part);
    bool any = false;
    for (int y = part.top(); y <= part.bottom(); ++y) {
        if (!map.inverse(part.left() + 0.5, y + 0.5, u, v) || v < 0.0 || v > 1.0)
            continue;
        const int sy = std::min(box.top() + int(std::floor(v * box.height())), box.bottom());
        for (int x = part.left(); x <= part.right(); ++x) {
            const int sx = columns[static_cast<std::size_t>(x - part.left())];
            if (sx == kNowhere || !source.contains(sx, sy) || !(whole || outline.keeps(x + 0.5, y + 0.5)))
                continue;
            const std::uint16_t* q = read.at(sx, sy);
            std::copy_n(q, N, values + (static_cast<std::size_t>(y - ty * kTile) * kTile + (x - tx * kTile)) * N);
            any = any || q[N - 1] != 0;
        }
    }
    return any;
}

template <int N, typename Source, typename Emit>
void resamplePlane(const Source& source, const QRect& box, const Quad& dest, double perspective, const QRect& limit,
                   std::int64_t denseTiles, Emit& deliver) {
    if (source.empty() || box.isEmpty())
        return;
    const QRect landing =
        QPolygonF({dest.corner[0], dest.corner[1], dest.corner[2], dest.corner[3]}).boundingRect().toAlignedRect() & limit;
    if (landing.isEmpty())
        return;
    const QuadMap map(dest, perspective);
    const Outline outline(dest, outlineBand(box, dest, Interpolation::Nearest));
    std::vector<TileCoord> tiles;
    if (!visitOnlyLandingTiles() && tilesIn(landing) <= denseTiles) {
        addTilesOf(landing, tiles);
    } else {
        const double w = box.width(), h = box.height();
        source.forEachTile([&](const QRect& part) {
            const QRectF lands = map.lands((part.left() - box.left()) / w, (part.top() - box.top()) / h,
                                           (part.right() + 1 - box.left()) / w, (part.bottom() + 1 - box.top()) / h);
            // A pixel takes what is under its centre, half a pixel in from its edge.
            if (const QRect r = lands.toAlignedRect().adjusted(-1, -1, 1, 1) & landing; !r.isEmpty())
                addTilesOf(r, tiles);
        });
        sortUnique(tiles);
    }
    renderTiles<N>(
        tiles,
        [&](int tx, int ty, std::uint16_t* values) {
            const QRect part = TiledImage::tileRect(tx, ty) & landing;
            if (map.keepsAxes() && !pixelByPixel())
                return readAlongAxes<N>(source, box, map, outline, tx, ty, part, values);
            auto read = source.cursor();
            const bool whole = outline.keepsAll(part);
            bool any = false;
            for (int y = part.top(); y <= part.bottom(); ++y)
                for (int x = part.left(); x <= part.right(); ++x) {
                    double u, v;
                    if (!(whole || outline.keeps(x + 0.5, y + 0.5)) || !map.inverse(x + 0.5, y + 0.5, u, v) || u < 0.0 || u > 1.0 ||
                        v < 0.0 || v > 1.0)
                        continue;
                    const int sx = std::min(box.left() + int(std::floor(u * box.width())), box.right());
                    const int sy = std::min(box.top() + int(std::floor(v * box.height())), box.bottom());
                    if (!source.contains(sx, sy))
                        continue;
                    const std::uint16_t* q = read.at(sx, sy);
                    std::copy_n(q, N, values + (static_cast<std::size_t>(y - ty * kTile) * kTile + (x - tx * kTile)) * N);
                    any = any || q[N - 1] != 0;
                }
            return any;
        },
        deliver);
}

QPoint sourceOf(const QRect& area, Turn turn, const QPoint& offset, int x, int y) {
    const int w = area.width(), h = area.height();
    const int X = x - offset.x(), Y = y - offset.y();
    const QPoint origin = movedArea(area, turn).topLeft();
    switch (turn) {
    case Turn::None: return {X, Y};
    case Turn::FlipHorizontal: return {2 * area.left() + w - 1 - X, Y};
    case Turn::FlipVertical: return {X, 2 * area.top() + h - 1 - Y};
    case Turn::Rotate180: return {2 * area.left() + w - 1 - X, 2 * area.top() + h - 1 - Y};
    case Turn::Clockwise: return {area.left() + (Y - origin.y()), area.top() + (h - 1 - (X - origin.x()))};
    case Turn::CounterClockwise: return {area.left() + (w - 1 - (Y - origin.y())), area.top() + (X - origin.x())};
    }
    return {X, Y};
}

// Where sourceOf()'s pixel (sx, sy) lands: its inverse.
QPoint destinationOf(const QRect& area, Turn turn, const QPoint& offset, int sx, int sy) {
    const int w = area.width(), h = area.height();
    const QPoint origin = movedArea(area, turn).topLeft();
    QPoint d(sx, sy);
    switch (turn) {
    case Turn::None: break;
    case Turn::FlipHorizontal: d = {2 * area.left() + w - 1 - sx, sy}; break;
    case Turn::FlipVertical: d = {sx, 2 * area.top() + h - 1 - sy}; break;
    case Turn::Rotate180: d = {2 * area.left() + w - 1 - sx, 2 * area.top() + h - 1 - sy}; break;
    case Turn::Clockwise: d = {origin.x() + h - 1 - (sy - area.top()), origin.y() + (sx - area.left())}; break;
    case Turn::CounterClockwise: d = {origin.x() + (sy - area.top()), origin.y() + w - 1 - (sx - area.left())}; break;
    }
    return d + offset;
}

template <int N, typename Source, typename Emit>
void moveExactlyPlane(const Source& source, const QRect& area, Turn turn, const QPoint& offset, const QRect& limit,
                      std::int64_t denseTiles, Emit& deliver) {
    if (source.empty())
        return;
    const QRect target = movedArea(area, turn, offset).intersected(limit);
    if (target.isEmpty())
        return;
    std::vector<TileCoord> tiles;
    if (!visitOnlyLandingTiles() && tilesIn(target) <= denseTiles) {
        addTilesOf(target, tiles);
    } else {
        source.forEachTile([&](const QRect& part) {
            const QPoint a = destinationOf(area, turn, offset, part.left(), part.top());
            const QPoint b = destinationOf(area, turn, offset, part.right(), part.bottom());
            const QRect lands(QPoint(std::min(a.x(), b.x()), std::min(a.y(), b.y())), QPoint(std::max(a.x(), b.x()), std::max(a.y(), b.y())));
            if (const QRect r = lands & target; !r.isEmpty())
                addTilesOf(r, tiles);
        });
        sortUnique(tiles);
    }
    renderTiles<N>(
        tiles,
        [&](int tx, int ty, std::uint16_t* values) {
            const QRect part = TiledImage::tileRect(tx, ty).intersected(target);
            if constexpr (std::is_same_v<Source, MaskSource>) {
                // A tile landing wholly from full ones is full: a large shown mask moves without reading its pixels.
                const QRect from = part.translated(-offset);
                if (turn == Turn::None && part == TiledImage::tileRect(tx, ty) && area.contains(from) && source.fullOver(from)) {
                    std::fill_n(values, std::size_t(kTile) * kTile, SelectionMask::kOne);
                    return true;
                }
            }
            auto read = source.cursor();
            bool any = false;
            for (int y = part.top(); y <= part.bottom(); ++y)
                for (int x = part.left(); x <= part.right(); ++x) {
                    const QPoint s = sourceOf(area, turn, offset, x, y);
                    if (!source.contains(s.x(), s.y()))
                        continue;
                    const std::uint16_t* q = read.at(s.x(), s.y());
                    std::uint16_t* out = values + (static_cast<std::size_t>(y - ty * kTile) * kTile + (x - tx * kTile)) * N;
                    std::copy_n(q, N, out);
                    any = any || q[N - 1] != 0;
                }
            return any;
        },
        deliver);
}

struct ImageSink {
    explicit ImageSink(const QSize& size) : out(size) {}
    void operator()(int tx, int ty, const std::vector<std::uint16_t>& values) {
        auto tile = std::make_shared<Tile>();
        std::ranges::copy(values, tile->px.begin());
        const std::scoped_lock guard(lock);
        out.setTile(tx, ty, std::move(tile));
    }
    TiledImage out;
    std::mutex lock;
};

struct MaskSink {
    explicit MaskSink(const QSize& size) : out(size) {}
    void operator()(int tx, int ty, const std::vector<std::uint16_t>& values) {
        // A tile wholly covered takes the one they all share as it lands, so a large shown mask moves in its list's entries.
        if (!out.isEdgeTile(tx, ty) && std::ranges::all_of(values, [](std::uint16_t v) { return v == SelectionMask::kOne; })) {
            const std::scoped_lock guard(lock);
            out.setUniform(tx, ty, SelectionMask::kOne);
            return;
        }
        auto tile = std::make_shared<SelectionTile>();
        std::ranges::copy(values, tile->v.begin());
        const std::scoped_lock guard(lock);
        out.setTile(tx, ty, std::move(tile));
    }
    SelectionMask out;
    std::mutex lock;
};

// Image Size's filters, as kernels over the distance between a source pixel's centre and where a destination pixel's centre falls
// in the source, in source pixels (stretched by the shrink factor when shrinking).
// Bilinear: the triangle (tent) kernel, reaching one pixel each way.
constexpr double kBilinearRadius = 1.0;
// Bicubic: Keys' cubic convolution kernel, reaching two pixels each way.
constexpr double kBicubicRadius = 2.0;
// Its parameter a: −0.5 makes the kernel reproduce a quadratic exactly (Keys, "Cubic convolution interpolation for digital image
// processing", 1981), the usual choice; −0.75 and −1 sharpen more and ring more at edges.
constexpr double kBicubicA = -0.5;

double kernel(ScaleFilter filter, double t) {
    t = std::abs(t);
    if (filter == ScaleFilter::Bilinear)
        return std::max(0.0, 1.0 - t);
    const double a = kBicubicA;
    if (t <= 1.0)
        return ((a + 2.0) * t - (a + 3.0)) * t * t + 1.0;
    if (t < 2.0)
        return ((a * t - 5.0 * a) * t + 8.0 * a) * t - 4.0 * a;
    return 0.0;
}

// For each destination pixel along one axis: the run of source pixels it reads and their weights, which add up to one.
struct ScaleAxis {
    std::vector<int> first, count;
    std::vector<std::size_t> offset;  // into weight
    std::vector<double> weight;

    int last(int i) const { return first[static_cast<std::size_t>(i)] + count[static_cast<std::size_t>(i)] - 1; }
    // The destination pixels that read any of source pixels a … b.
    std::pair<int, int> reading(int a, int b) const {
        const int n = static_cast<int>(first.size());
        int lo = 0, hi = n;
        while (lo < hi) {  // the first whose run ends at a or later
            const int mid = (lo + hi) / 2;
            if (last(mid) < a)
                lo = mid + 1;
            else
                hi = mid;
        }
        int end = lo;
        while (end < n && first[static_cast<std::size_t>(end)] <= b)
            ++end;
        return {lo, end - 1};
    }
};

ScaleAxis scaleAxis(int from, int to, ScaleFilter filter) {
    ScaleAxis axis;
    const auto n = static_cast<std::size_t>(to);
    axis.first.resize(n), axis.count.resize(n), axis.offset.resize(n);
    if (filter == ScaleFilter::Nearest) {
        // The source pixel under the destination pixel's centre, in whole numbers: (i + ½) · from / to.
        for (std::size_t i = 0; i < n; ++i) {
            axis.first[i] = static_cast<int>((2 * static_cast<std::int64_t>(i) + 1) * from / (2 * std::int64_t{to}));
            axis.count[i] = 1;
            axis.offset[i] = i;
        }
        axis.weight.assign(n, 1.0);
        return axis;
    }
    const double ratio = double(from) / to;
    const double stretch = std::max(1.0, ratio);  // shrinking widens the kernel so that every source pixel is read
    const double reach = (filter == ScaleFilter::Bilinear ? kBilinearRadius : kBicubicRadius) * stretch;
    std::vector<double> w;
    for (std::size_t i = 0; i < n; ++i) {
        const double centre = (double(i) + 0.5) * ratio - 0.5;
        const int lo = static_cast<int>(std::ceil(centre - reach)), hi = static_cast<int>(std::floor(centre + reach));
        const int a = std::clamp(lo, 0, from - 1), b = std::clamp(hi, 0, from - 1);
        w.assign(static_cast<std::size_t>(b - a + 1), 0.0);
        double sum = 0.0;
        for (int j = lo; j <= hi; ++j) {
            const double k = kernel(filter, (j - centre) / stretch);
            w[static_cast<std::size_t>(std::clamp(j, 0, from - 1) - a)] += k;  // past the edge, the edge pixel again
            sum += k;
        }
        axis.first[i] = a;
        axis.count[i] = b - a + 1;
        axis.offset[i] = axis.weight.size();
        for (const double v : w)
            axis.weight.push_back(v / sum);
    }
    return axis;
}

// Each destination tile in two passes: across the source rows it reads, then down them. A pixel's channels are premultiplied
// (Channel.h): the colours stay at most the alpha, which a kernel's negative lobes could otherwise push past.
template <int N, typename Source, typename Emit>
void scalePlane(const Source& source, const QSize& from, const QSize& to, ScaleFilter filter, Emit& deliver) {
    if (source.empty())
        return;
    const ScaleAxis xs = scaleAxis(from.width(), to.width(), filter), ys = scaleAxis(from.height(), to.height(), filter);
    std::vector<TileCoord> tiles;
    source.forEachTile([&](const QRect& part) {
        const auto [x0, x1] = xs.reading(part.left(), part.right());
        const auto [y0, y1] = ys.reading(part.top(), part.bottom());
        if (x0 <= x1 && y0 <= y1)
            addTilesOf(QRect(QPoint(x0, y0), QPoint(x1, y1)), tiles);
    });
    sortUnique(tiles);
    const QRect canvas(QPoint(0, 0), to);
    renderTiles<N>(
        tiles,
        [&](int tx, int ty, std::uint16_t* values) {
            const QRect part = TiledImage::tileRect(tx, ty).intersected(canvas);
            const int rowsFrom = ys.first[static_cast<std::size_t>(part.top())], rowsTo = ys.last(part.bottom());
            const int cols = part.width();
            std::vector<double> across(static_cast<std::size_t>(rowsTo - rowsFrom + 1) * cols * N, 0.0);
            auto read = source.cursor();
            for (int sy = rowsFrom; sy <= rowsTo; ++sy)
                for (int x = part.left(); x <= part.right(); ++x) {
                    const auto i = static_cast<std::size_t>(x);
                    double* out = &across[(static_cast<std::size_t>(sy - rowsFrom) * cols + (x - part.left())) * N];
                    for (int k = 0; k < xs.count[i]; ++k) {
                        const int sx = xs.first[i] + k;
                        if (!source.contains(sx, sy))
                            continue;
                        const std::uint16_t* q = read.at(sx, sy);
                        const double wk = xs.weight[xs.offset[i] + static_cast<std::size_t>(k)];
                        for (int c = 0; c < N; ++c)
                            out[c] += wk * q[c];
                    }
                }
            bool any = false;
            for (int y = part.top(); y <= part.bottom(); ++y) {
                const auto j = static_cast<std::size_t>(y);
                for (int x = part.left(); x <= part.right(); ++x) {
                    std::array<double, N> sum{};
                    for (int k = 0; k < ys.count[j]; ++k) {
                        const double wk = ys.weight[ys.offset[j] + static_cast<std::size_t>(k)];
                        const double* in = &across[(static_cast<std::size_t>(ys.first[j] + k - rowsFrom) * cols + (x - part.left())) * N];
                        for (int c = 0; c < N; ++c)
                            sum[c] += wk * in[c];
                    }
                    std::uint16_t* out = values + (static_cast<std::size_t>(y - ty * kTile) * kTile + (x - tx * kTile)) * N;
                    const long alpha = std::clamp(std::lround(sum[N - 1]), 0L, long{kChannelOne});
                    for (int c = 0; c < N - 1; ++c)
                        out[c] = static_cast<std::uint16_t>(std::clamp(std::lround(sum[c]), 0L, alpha));
                    out[N - 1] = static_cast<std::uint16_t>(alpha);
                    any = any || alpha != 0;
                }
            }
            return any;
        },
        deliver);
}

// The Transform tool's smooth qualities, as kernels over the distance between a source pixel's centre and the place a destination
// pixel reads, in source pixels (stretched by the shrink when shrinking). Bilinear and Bicubic are Image Size's (above). Lanczos n
// is sinc(t) · sinc(t / n), reaching n pixels each way: the textbooks' windowed ideal low-pass filter. 2 is the softer; 3 keeps
// more fine detail and rings a little more beside hard edges.
constexpr double kLanczos2Radius = 2.0;
constexpr double kLanczos3Radius = 3.0;
// Each kernel is read from a table, as the transform weighs every tap of every pixel: samples per pixel of distance, with straight
// lines between. At 1024 the lines stay within 5e-7 of the kernel, a thirtieth of a 16-bit channel's step (Bilinear's are its own
// line), in 24 kB for Lanczos 3. Samples fall on the whole distances, where every kernel is exactly 0 (and 1 at 0), so an identity
// transform still reads one pixel alone. Weighing the taps took 29 % of the time with Bicubic's polynomial worked out at each one,
// and 13 % from the tables (with the taps also kept in arrays, not growing vectors), on a 3000 px layer on one thread.
constexpr int kKernelSamplesPerPixel = 1024;
// The most a shrink widens a kernel, as a factor: a result 16 times smaller or more reads as if 16 times smaller, so that a pixel
// where the mapping folds over (a Deform's crossed corners), whose widening has no bound, costs at most (2 × 3 × 16)² taps in
// Lanczos 3. Chosen to bound that cost, not fitted: past a sixteenth, a shrink reads fewer pixels than it covers and can sparkle
// again; each doubling of the limit would make a fold's pixels four times as costly.
constexpr double kMostWidening = 16.0;
// The most taps a kernel of this radius reads along one axis, widened this much: its reach both ways, and its two ends.
constexpr int mostTapsOf(double radius, double widening) {
    return static_cast<int>(2.0 * radius * widening) + 2;
}
// The most any kernel reads: Lanczos 3's at the most widening.
constexpr int kMostTaps = mostTapsOf(kLanczos3Radius, kMostWidening);

double lanczos(int lobes, double t) {
    constexpr double pi = std::numbers::pi;
    return lobes * maths::sin(pi * t) * maths::sin(pi * t / lobes) / (pi * pi * t * t);
}

// A kernel's samples for the table, every kKernelSamplesPerPixel-th one on a whole distance.
std::vector<double> sampleKernel(Interpolation quality, double radius) {
    const int samples = static_cast<int>(radius) * kKernelSamplesPerPixel;
    std::vector<double> table(static_cast<std::size_t>(samples) + 2, 0.0);  // one past the end, for the line to it
    table[0] = 1.0;
    for (int i = 1; i < samples; ++i) {
        if (i % kKernelSamplesPerPixel == 0)
            continue;  // a whole distance: exactly 0
        const double t = double(i) / kKernelSamplesPerPixel;
        table[static_cast<std::size_t>(i)] = quality == Interpolation::Bilinear  ? kernel(ScaleFilter::Bilinear, t)
                                             : quality == Interpolation::Bicubic ? kernel(ScaleFilter::Bicubic, t)
                                                                                 : lanczos(static_cast<int>(radius), t);
    }
    return table;
}

struct Filter {
    double radius;
    const std::vector<double>* table;

    double at(double t) const {
        t = std::abs(t);
        if (t >= radius)
            return 0.0;
        const double place = t * kKernelSamplesPerPixel;
        const auto i = static_cast<std::size_t>(place);
        const double a = (*table)[i], b = (*table)[i + 1];
        return a + (b - a) * (place - double(i));
    }
};

Filter filterOf(Interpolation quality) {
    static const std::vector<double> bilinear = sampleKernel(Interpolation::Bilinear, kBilinearRadius),
                                     bicubic = sampleKernel(Interpolation::Bicubic, kBicubicRadius),
                                     lanczos2 = sampleKernel(Interpolation::Lanczos2, kLanczos2Radius),
                                     lanczos3 = sampleKernel(Interpolation::Lanczos3, kLanczos3Radius);
    switch (quality) {
    case Interpolation::Bicubic: return {kBicubicRadius, &bicubic};
    case Interpolation::Lanczos2: return {kLanczos2Radius, &lanczos2};
    case Interpolation::Lanczos3: return {kLanczos3Radius, &lanczos3};
    case Interpolation::Nearest:
    case Interpolation::Bilinear: break;
    }
    return {kBilinearRadius, &bilinear};
}

// What lies past the source box: for pixels and selections nothing, so a transformed edge fades out over the kernel's reach
// (Fades); for a layer's mask carried with its paint, the mask as it is at the box's edge, so the faded paint isn't faded twice
// (Holds: the weights are shared out over the pixels in the box alone).
enum class Edge {
    Fades,
    Holds
};

// The taps of one axis for one destination pixel: source pixels first … last (those of the box the kernel reaches), their
// weights, and the weights' sums over every pixel the kernel reaches and over those in the box.
struct Taps {
    int first = 0, last = -1;
    double all = 0.0, in = 0.0;
    std::array<double, kMostTaps> weight;
    bool empty() const { return last < first; }
};

// How many times wider than its own radius a kernel reads where the place read moves `step` source pixels per destination pixel.
double wideningOf(double step) {
    return step < kMostWidening ? std::max(step, 1.0) : kMostWidening;  // and where the mapping folds over (infinite)
}

// The kernel centred at `centre` (in pixel numbers: pixel i's centre is i), widened by `step` when that is over 1, along an axis
// whose box holds pixels lo … hi.
void tapsOf(const Filter& filter, double centre, double step, int lo, int hi, Taps& taps) {
    const double widen = wideningOf(step);
    const double reach = filter.radius * widen;
    taps.all = taps.in = 0.0;
    if (centre + reach < lo || centre - reach > hi) {  // reaches no pixel of the box; and may lie past an int's range
        taps.first = 0, taps.last = -1;
        return;
    }
    const int from = static_cast<int>(std::ceil(centre - reach)), to = static_cast<int>(std::floor(centre + reach));
    taps.first = std::max(from, lo);
    taps.last = std::min(to, hi);
    for (int i = from; i <= to; ++i) {
        const double k = filter.at((i - centre) / widen);
        taps.all += k;
        if (i >= taps.first && i <= taps.last) {
            taps.weight[static_cast<std::size_t>(i - taps.first)] = k;
            taps.in += k;
        }
    }
}

// Pixels x0 … x1 of row y, weighted, added to `sum`: a tile's row at a time.
template <int N, typename Cursor> void addRow(Cursor& read, int y, int x0, int x1, const double* weights, std::array<double, N>& sum) {
    for (int x = x0; x <= x1;) {
        const int run = std::min(x1, (floorDiv(x, kTile) + 1) * kTile - 1) - x + 1;
        if (const std::uint16_t* q = read.run(x, y))
            for (int k = 0; k < run; ++k)
                for (int c = 0; c < N; ++c)
                    sum[static_cast<std::size_t>(c)] += weights[x - x0 + k] * q[k * N + c];
        x += run;
    }
}

// A pixel's weighted sum over the weights' total, into `out`; whether it holds anything.
template <int N> bool writeWeighed(const double* sum, double total, std::uint16_t* out) {
    const long alpha = std::clamp(std::lround(sum[N - 1] / total), 0L, long{kChannelOne});
    for (int c = 0; c < N - 1; ++c)
        out[c] = static_cast<std::uint16_t>(std::clamp(std::lround(sum[c] / total), 0L, alpha));
    out[N - 1] = static_cast<std::uint16_t>(alpha);
    return alpha != 0;
}

// One destination pixel from its taps across and down, into `out`; whether it holds anything. Only pixels `held` has are read.
template <int N, typename Cursor>
bool weighPixel(Cursor& read, const QRect& held, const Taps& xs, const Taps& ys, Edge edge, std::uint16_t* out) {
    const double total = edge == Edge::Fades ? xs.all * ys.all : xs.in * ys.in;
    const int x0 = std::max(xs.first, held.left()), x1 = std::min(xs.last, held.right());
    const int y0 = std::max(ys.first, held.top()), y1 = std::min(ys.last, held.bottom());
    if (xs.empty() || ys.empty() || !(total > 0.0) || x0 > x1 || y0 > y1)
        return false;
    std::array<double, N> sum{};
    for (int sy = y0; sy <= y1; ++sy) {
        std::array<double, N> row{};
        addRow<N>(read, sy, x0, x1, &xs.weight[static_cast<std::size_t>(x0 - xs.first)], row);
        const double wk = ys.weight[static_cast<std::size_t>(sy - ys.first)];
        for (int c = 0; c < N; ++c)
            sum[static_cast<std::size_t>(c)] += wk * row[static_cast<std::size_t>(c)];
    }
    return writeWeighed<N>(sum.data(), total, out);
}

QRect quadBounds(const Quad& dest) {
    return QPolygonF({dest.corner[0], dest.corner[1], dest.corner[2], dest.corner[3]}).boundingRect().toAlignedRect();
}

// How many destination pixels past the quad's bounding box a smooth quality's result reaches: the kernel's reach in the source,
// widened as much as the corners shrink, at the corners' largest magnification, and a pixel for rounding.
int spillOf(const QuadMap& map, const Quad& dest, const Filter& filter, double w, double h) {
    constexpr std::array<QPointF, 4> kUnitCorners{QPointF(0, 0), QPointF(1, 0), QPointF(1, 1), QPointF(0, 1)};
    double widen = 1.0;
    for (std::size_t i = 0; i < 4; ++i) {
        const QPointF step = map.sourceStep(dest.corner[i].x(), dest.corner[i].y(), kUnitCorners[i].x(), kUnitCorners[i].y(), w, h);
        widen = std::max(widen, std::min(std::max(step.x(), step.y()), kMostWidening));
    }
    const double reach = filter.radius * widen + 1.0;  // and the half pixel from a pixel's edge to its centre, rounded up
    // An affine mapping spreads a source pixel over at most the quad's size, so the kernel reaches at most its radius times that.
    // Perspective on a quad bent inwards puts the projective mapping's horizon through it, where the magnification has no bound;
    // the same limit holds the margin there to what any affine one could need.
    const QRect bounds = quadBounds(dest);
    const double farthest = filter.radius * std::max(bounds.width(), bounds.height());
    const double spill = reach * map.magnification(w, h);
    return static_cast<int>(std::ceil(spill < farthest ? spill : farthest)) + 1;
}

// Where the destination pixels read in the source box for one quad and smooth quality, and the taps round each place.
struct Sampling {
    const QuadMap& map;
    Filter filter;
    QRect box;
    double w, h;
    bool affine;
    QPointF affineStep;

    Sampling(const QuadMap& m, const Quad& dest, Interpolation quality, const QRect& b)
        : map(m), filter(filterOf(quality)), box(b), w(b.width()), h(b.height()) {
        affine = map.affine();
        affineStep = map.sourceStep(dest.corner[0].x(), dest.corner[0].y(), 0.0, 0.0, w, h);
    }

    // Where pixel (x, y) reads, in pixel numbers (pixel i's centre is at i + ½), and how far that moves per destination pixel;
    // false where it reads from nowhere.
    bool place(int x, int y, double& sx, double& sy, QPointF& step) const {
        const double px = x + 0.5, py = y + 0.5;
        double u, v;
        if (!map.inverseBilinear(px, py, u, v))
            return false;
        step = affine ? affineStep : map.sourceStep(px, py, u, v, w, h);
        map.blend(px, py, u, v);
        sx = box.left() + u * w - 0.5, sy = box.top() + v * h - 0.5;
        return std::isfinite(sx) && std::isfinite(sy);  // past the projective mapping's horizon, in the soft edge's margin
    }
    void across(double sx, const QPointF& step, Taps& taps) const { tapsOf(filter, sx, step.x(), box.left(), box.right(), taps); }
    void down(double sy, const QPointF& step, Taps& taps) const { tapsOf(filter, sy, step.y(), box.top(), box.bottom(), taps); }
    bool tapsAt(int x, int y, Taps& xs, Taps& ys) const {
        double sx, sy;
        QPointF step;
        if (!place(x, y, sx, sy, step))
            return false;
        across(sx, step, xs);
        down(sy, step, ys);
        return true;
    }
};

// Tile (tx, ty)'s `part` of a box that keeps its axes (Resize), into `values`; whether it holds anything. A source row weighed
// across is the same for every destination row that reads it, so it is weighed once and kept while the tile still reads it: weighing
// it again for each pixel was most of the time a large selection took to resize. The sums are weighPixel's, added in the same order,
// so the pixels are the same to the last bit.
template <int N, typename Source>
bool weighAlongAxes(const Source& source, const Sampling& sampling, const Outline& outline, Edge edge, int tx, int ty, const QRect& part,
                    std::uint16_t* values) {
    const QRect held = source.rect;
    const auto cols = static_cast<std::size_t>(part.width());
    double sx, sy;
    QPointF step;
    std::vector<Taps> columns(cols);
    for (int x = part.left(); x <= part.right(); ++x)
        if (sampling.place(x, part.top(), sx, sy, step))
            sampling.across(sx, step, columns[static_cast<std::size_t>(x - part.left())]);
    // The source rows weighed across, each in the slot of its number. A destination row reads rows one after another, at most this
    // many, so no two it reads share a slot.
    const int rowsKept = mostTapsOf(sampling.filter.radius, wideningOf(sampling.affineStep.y()));
    const std::size_t width = cols * N;
    std::vector<double> across(width * static_cast<std::size_t>(rowsKept)), sums(width);
    std::vector<int> rowIn(static_cast<std::size_t>(rowsKept), std::numeric_limits<int>::min());
    auto read = source.cursor();
    const auto weighedRow = [&](int row) {
        const auto slot = static_cast<std::size_t>((row - held.top()) % rowsKept);
        double* const weighed = &across[slot * width];
        if (rowIn[slot] != row) {
            rowIn[slot] = row;
            for (std::size_t i = 0; i < cols; ++i) {
                const Taps& xs = columns[i];
                std::array<double, N> sum{};
                if (const int x0 = std::max(xs.first, held.left()), x1 = std::min(xs.last, held.right()); !xs.empty() && x0 <= x1)
                    addRow<N>(read, row, x0, x1, &xs.weight[static_cast<std::size_t>(x0 - xs.first)], sum);
                std::ranges::copy(sum, weighed + i * N);
            }
        }
        return weighed;
    };
    const bool whole = outline.keepsAll(part);
    bool any = false;
    Taps ys;
    for (int y = part.top(); y <= part.bottom(); ++y) {
        if (!sampling.place(part.left(), y, sx, sy, step))
            continue;
        sampling.down(sy, step, ys);
        const int y0 = std::max(ys.first, held.top()), y1 = std::min(ys.last, held.bottom());
        if (ys.empty() || y0 > y1)
            continue;
        std::ranges::fill(sums, 0.0);
        for (int row = y0; row <= y1; ++row) {
            const double* const weighed = weighedRow(row);
            const double wk = ys.weight[static_cast<std::size_t>(row - ys.first)];
            for (std::size_t i = 0; i < width; ++i)
                sums[i] += wk * weighed[i];
        }
        for (std::size_t i = 0; i < cols; ++i) {
            const Taps& xs = columns[i];
            const int x = part.left() + static_cast<int>(i);
            const double total = edge == Edge::Fades ? xs.all * ys.all : xs.in * ys.in;
            if (xs.empty() || !(total > 0.0) || xs.last < held.left() || xs.first > held.right() ||
                !(whole || outline.keeps(x + 0.5, y + 0.5)))
                continue;
            std::uint16_t* out = values + (static_cast<std::size_t>(y - ty * kTile) * kTile + (x - tx * kTile)) * N;
            any = writeWeighed<N>(&sums[i * N], total, out) || any;
        }
    }
    return any;
}

// resamplePlane's smooth qualities: each destination pixel weighs the source pixels round the place it reads, by `filter` along
// each of the source's axes, the kernel widened along an axis by how much the mapping shrinks it there. A pixel's channels are
// premultiplied (Channel.h), so colours stay at most the alpha, which the kernels' negative lobes could otherwise push past. Only
// pixels of `box` that `source` holds are read.
template <int N, typename Source, typename Emit>
void resampleSmooth(const Source& source, const QRect& box, const Quad& dest, double perspective, const QRect& limit,
                    std::int64_t denseTiles, Interpolation quality, Edge edge, Emit& deliver) {
    if (source.empty() || box.isEmpty())
        return;
    const QuadMap map(dest, perspective, edge == Edge::Fades);
    const Sampling sampling(map, dest, quality, box);
    const Outline outline(dest, outlineBand(box, dest, quality));
    const double w = box.width(), h = box.height();
    const int spill = spillOf(map, dest, sampling.filter, w, h);
    const QRect landing = quadBounds(dest).adjusted(-spill, -spill, spill, spill) & limit;
    if (landing.isEmpty())
        return;
    std::vector<TileCoord> tiles;
    if (!visitOnlyLandingTiles() && tilesIn(landing) <= denseTiles) {
        addTilesOf(landing, tiles);
    } else {
        source.forEachTile([&](const QRect& part) {
            const QRectF lands = map.lands((part.left() - box.left()) / w, (part.top() - box.top()) / h,
                                           (part.right() + 1 - box.left()) / w, (part.bottom() + 1 - box.top()) / h);
            if (const QRect r = lands.toAlignedRect().adjusted(-spill, -spill, spill, spill) & landing; !r.isEmpty())
                addTilesOf(r, tiles);
        });
        sortUnique(tiles);
    }
    renderTiles<N>(
        tiles,
        [&](int tx, int ty, std::uint16_t* values) {
            const QRect part = TiledImage::tileRect(tx, ty) & landing;
            if (map.keepsAxes() && !pixelByPixel())
                return weighAlongAxes<N>(source, sampling, outline, edge, tx, ty, part, values);
            auto read = source.cursor();
            Taps xs, ys;
            const bool whole = outline.keepsAll(part);
            bool any = false;
            for (int y = part.top(); y <= part.bottom(); ++y)
                for (int x = part.left(); x <= part.right(); ++x) {
                    if ((!whole && !outline.keeps(x + 0.5, y + 0.5)) || !sampling.tapsAt(x, y, xs, ys))
                        continue;
                    std::uint16_t* out = values + (static_cast<std::size_t>(y - ty * kTile) * kTile + (x - tx * kTile)) * N;
                    any = weighPixel<N>(read, source.rect, xs, ys, edge, out) || any;
                }
            return any;
        },
        deliver);
}

}

// A pixel past the soft edge's reach: a pixel's centre lies half a pixel in from its edge, and the kernel's last tap half a pixel
// past the source's.
constexpr double kOutlineSlack = 1.0;

double outlineBand(const QRect& sourceRect, const Quad& dest, Interpolation interpolation) {
    if (!isConvex(dest) || sourceRect.isEmpty())
        return 0.0;
    const double radius = interpolation == Interpolation::Nearest ? 0.0 : filterOf(interpolation).radius;
    double scale = 1.0;  // the most destination pixels a source pixel spans along the box's sides
    for (std::size_t i = 0; i < 4; ++i) {
        const QPointF side = dest.corner[(i + 1) % 4] - dest.corner[i];
        scale =
            std::max(scale, std::sqrt(side.x() * side.x() + side.y() * side.y()) / (i % 2 == 0 ? sourceRect.width() : sourceRect.height()));
    }
    return radius * scale + kOutlineSlack;
}

std::atomic<bool>& clipToTheBox() {
    static std::atomic<bool> on{true};
    return on;
}

bool isConvex(const Quad& q) {
    int left = 0, right = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        const QPointF a = q.corner[(i + 1) % 4] - q.corner[i], b = q.corner[(i + 2) % 4] - q.corner[(i + 1) % 4];
        const double turn = cross(a, b);
        left += turn > 0.0 ? 1 : 0;
        right += turn < 0.0 ? 1 : 0;
    }
    return left == 4 || right == 4;
}

double perspectiveFor(const Quad& q, double perspective) {
    return isConvex(q) ? std::clamp(perspective, 0.0, 1.0) : 0.0;
}

bool keepsAxes(const Quad& q, double perspective) {
    return QuadMap(q, perspective).keepsAxes();
}

std::atomic<bool>& pixelByPixel() {
    static std::atomic<bool> on{false};
    return on;
}

std::atomic<bool>& visitOnlyLandingTiles() {
    static std::atomic<bool> on{false};
    return on;
}

Interpolation interactiveQuality(Interpolation final, Interpolation preview, Interpolation dragging, bool isDragging) {
    const Interpolation q = std::min(final, preview);
    return isDragging ? std::min(q, dragging) : q;
}

Quad Quad::of(const QRectF& r) {
    return {{r.topLeft(), r.topRight(), r.bottomRight(), r.bottomLeft()}};
}

Quad Quad::transformed(const QTransform& t) const {
    return {{t.map(corner[0]), t.map(corner[1]), t.map(corner[2]), t.map(corner[3])}};
}

TiledImage resample(const TiledImage& src, const QRect& sourceRect, const Quad& dest, Interpolation interpolation, double perspective) {
    ImageSink sink(src.size());
    // The canvas, and what lands past its edge, kept as paint is. The corner stays on a tile's edge.
    const QRect landing = landingBounds(sourceRect, dest, interpolation, perspective);
    const QPoint corner(floorDiv(landing.left(), kTile) * kTile, floorDiv(landing.top(), kTile) * kTile);
    const QRect reach = (src.rect() | QRect(corner, landing.bottomRight())).intersected(src.paintArea());
    if (interpolation == Interpolation::Nearest)
        resamplePlane<4>(planeOf(src, sourceRect), sourceRect, dest, perspective, reach, tilesIn(src.nearArea()), sink);
    else
        resampleSmooth<4>(planeOf(src, sourceRect), sourceRect, dest, perspective, reach, tilesIn(src.nearArea()), interpolation,
                          Edge::Fades, sink);
    sink.out.squeeze();
    return std::move(sink.out);
}

namespace {

template <typename Source>
void resampleMaskPlane(const Source& source, const QRect& sourceRect, const Quad& dest, Interpolation interpolation, double perspective,
                       const QRect& limit, std::int64_t denseTiles, Edge edge, MaskSink& sink) {
    if (interpolation == Interpolation::Nearest)
        resamplePlane<1>(source, sourceRect, dest, perspective, limit, denseTiles, sink);
    else
        resampleSmooth<1>(source, sourceRect, dest, perspective, limit, denseTiles, interpolation, edge, sink);
}

SelectionMask resampleMask(const SelectionMask& src, const QRect& sourceRect, const Quad& dest, Interpolation interpolation,
                           double perspective, Edge edge) {
    MaskSink sink(src.size());
    if (src.keepsOffCanvas()) {  // a layer's mask: what lands past the canvas is kept, as the layer's pixels are
        sink.out.keepOffCanvas();
        const QRect landing = landingBounds(sourceRect, dest, interpolation, perspective);
        const QPoint corner(floorDiv(landing.left(), kTile) * kTile, floorDiv(landing.top(), kTile) * kTile);
        const QRect reach = (src.rect() | QRect(corner, landing.bottomRight())).intersected(src.area());
        resampleMaskPlane(storedPlaneOf(src, sourceRect), sourceRect, dest, interpolation, perspective, reach,
                          tilesIn(nearAreaOf(src.size())), edge, sink);
        sink.out.squeeze();
        return std::move(sink.out);
    }
    resampleMaskPlane(planeOf(src, sourceRect), sourceRect, dest, interpolation, perspective, src.rect(), tilesIn(src.rect()), edge, sink);
    sink.out.squeeze();
    return std::move(sink.out);
}

}

SelectionMask resample(const SelectionMask& src, const QRect& sourceRect, const Quad& dest, Interpolation interpolation,
                       double perspective) {
    return resampleMask(src, sourceRect, dest, interpolation, perspective, Edge::Fades);
}

SelectionMask resampleCarried(const SelectionMask& src, const QRect& sourceRect, const Quad& dest, Interpolation interpolation,
                              double perspective) {
    return resampleMask(src, sourceRect, dest, interpolation, perspective, Edge::Holds);
}

KernelSamples kernelSamples(Interpolation smooth) {
    const Filter filter = filterOf(smooth);
    return {filter.radius, kKernelSamplesPerPixel, filter.table};
}

QRect landingBounds(const QRect& sourceRect, const Quad& dest, Interpolation interpolation, double perspective) {
    if (interpolation == Interpolation::Nearest || sourceRect.isEmpty())
        return quadBounds(dest);
    const int spill = spillOf(QuadMap(dest, perspective), dest, filterOf(interpolation), sourceRect.width(), sourceRect.height());
    return quadBounds(dest).adjusted(-spill, -spill, spill, spill);
}

QRect movedArea(const QRect& area, Turn turn, const QPoint& offset) {
    QRect r = area;
    if (turn == Turn::Clockwise || turn == Turn::CounterClockwise) {
        const int w = area.width(), h = area.height();
        r = QRect(area.left() + floorDiv(w - h, 2), area.top() + floorDiv(h - w, 2), h, w);
    }
    return r.translated(offset);
}

TiledImage moveExactly(const TiledImage& src, const QRect& area, Turn turn, const QPoint& offset) {
    return moveExactly(src, area, turn, offset, src.size());
}

SelectionMask moveExactly(const SelectionMask& src, const QRect& area, Turn turn, const QPoint& offset) {
    return moveExactly(src, area, turn, offset, src.size());
}

TiledImage moveExactly(const TiledImage& src, const QRect& area, Turn turn, const QPoint& offset, const QSize& target) {
    ImageSink sink(target);
    moveExactlyPlane<4>(planeOf(src, area), area, turn, offset, sink.out.paintArea(), tilesIn(sink.out.nearArea()), sink);
    sink.out.squeeze();
    return std::move(sink.out);
}

SelectionMask moveExactly(const SelectionMask& src, const QRect& area, Turn turn, const QPoint& offset, const QSize& target) {
    MaskSink sink(target);
    if (src.keepsOffCanvas()) {  // a layer's mask: what lands past the canvas is kept, as the layer's pixels are
        sink.out.keepOffCanvas();
        moveExactlyPlane<1>(storedPlaneOf(src, area), area, turn, offset, sink.out.area(), tilesIn(nearAreaOf(target)), sink);
        sink.out.squeeze();
        return std::move(sink.out);
    }
    const QRect canvas(QPoint(0, 0), target);
    moveExactlyPlane<1>(planeOf(src, area), area, turn, offset, canvas, tilesIn(canvas), sink);
    sink.out.squeeze();
    return std::move(sink.out);
}

namespace {

// Coverage full where `lands` says, in the tiles listed alone, of a mask like `like` (its size, and how far it reaches). With
// `whole`, every pixel within lands, and a tile wholly within takes the shared full one.
template <typename Lands>
SelectionMask coverageIn(const SelectionMask& like, const std::vector<TileCoord>& tiles, const QRect& within, bool whole, Lands&& lands) {
    SelectionMask out(like.size());
    if (like.keepsOffCanvas())
        out.keepOffCanvas();
    const QRect limit = within.intersected(out.area());
    for (const TileCoord c : tiles) {
        const QRect part = TiledImage::tileRect(c.x, c.y).intersected(limit);
        if (part.isEmpty())
            continue;
        if (whole && part == TiledImage::tileRect(c.x, c.y)) {
            out.setUniform(c.x, c.y, SelectionMask::kOne);
            continue;
        }
        SelectionTile* t = out.writableTile(c.x, c.y);
        for (int y = part.top(); y <= part.bottom(); ++y)
            for (int x = part.left(); x <= part.right(); ++x)
                if (lands(x, y))
                    t->row(y - c.y * kTile)[x - c.x * kTile] = SelectionMask::kOne;
    }
    out.squeeze();
    return out;
}

}

SelectionMask landingOf(const SelectionMask& like, const QRect& box, Turn turn, const QPoint& offset, const std::vector<TileCoord>& tiles) {
    return coverageIn(like, tiles, movedArea(box, turn, offset), true, [](int, int) { return true; });  // every pixel of the box lands
}

SelectionMask landingOf(const SelectionMask& like, const QRect& box, const Quad& dest, Interpolation interpolation, double perspective,
                        const std::vector<TileCoord>& tiles) {
    if (box.isEmpty())
        return coverageIn(like, {}, {}, false, [](int, int) { return false; });
    const QuadMap map(dest, perspective, interpolation == Interpolation::Nearest);  // as the carried mask's own (QuadMap)
    const QRect landing = landingBounds(box, dest, interpolation, perspective);
    const Outline outline(dest, outlineBand(box, dest, interpolation));
    if (interpolation == Interpolation::Nearest) {
        // As resample: a pixel takes what is under its centre, when that falls in the box.
        return coverageIn(like, tiles, landing, false, [&map, &outline](int x, int y) {
            double u, v;
            return outline.keeps(x + 0.5, y + 0.5) && map.inverse(x + 0.5, y + 0.5, u, v) && u >= 0.0 && u <= 1.0 && v >= 0.0 && v <= 1.0;
        });
    }
    // As resampleCarried: a pixel whose kernel weighs the box's pixels at more than nothing.
    const Sampling sampling(map, dest, interpolation, box);
    return coverageIn(like, tiles, landing, false, [&sampling, &outline](int x, int y) {
        Taps xs, ys;
        return outline.keeps(x + 0.5, y + 0.5) && sampling.tapsAt(x, y, xs, ys) && !xs.empty() && !ys.empty() && xs.in * ys.in > 0.0;
    });
}

std::function<QPointF(const QPointF&)> pointLanding(const QRect& sourceRect, const Quad& dest, double perspective) {
    return [map = QuadMap(dest, perspective), origin = QPointF(sourceRect.topLeft()), w = double(sourceRect.width()),
            h = double(sourceRect.height())](const QPointF& p) {
        const double u = (p.x() - origin.x()) / w, v = (p.y() - origin.y()) / h;
        const QPointF flat = map.bilinear(u, v);
        return map.hasProjective ? flat + (map.toQuad.map(QPointF(u, v)) - flat) * map.perspective : flat;
    };
}

TiledImage scaleCanvas(const TiledImage& src, const QSize& target, ScaleFilter filter) {
    ImageSink sink(target);
    scalePlane<4>(planeOf(src, src.rect()), src.size(), target, filter, sink);
    sink.out.squeeze();
    return std::move(sink.out);
}

SelectionMask scaleCanvas(const SelectionMask& src, const QSize& target, ScaleFilter filter) {
    MaskSink sink(target);
    if (src.keepsOffCanvas())
        sink.out.keepOffCanvas();  // still a layer's mask; what lay past the canvas is left out, as the layer's pixels' is
    scalePlane<1>(planeOf(src, src.rect()), src.size(), target, filter, sink);
    sink.out.squeeze();
    return std::move(sink.out);
}

namespace {

// The warp's pieces are at most this many destination pixels across when the resampler inverts its surface. A pixel's place is
// refined on the surface itself, so the pieces only find where to start, and reach past the curved outline where it bows out
// beyond a piece's straight side, by L² / 8R: under the ring's pixel even at the tight bends of an S-curve drawn with the points
// 30 px apart (R ≈ 9 px, 0.9 px). 16 strays four times as far, past the ring. The speed hardly depends on it: a 3000 px warp in
// Bicubic took 248, 243 and 234 ms with 4, 8 and 16 (kMostPieces caps the count first).
constexpr double kPieceSpan = 8.0;
// A pixel's centre on the side two pieces share may fall a rounding error outside both: this much past a piece's own square still
// counts as in it, and the later piece takes the pixel, as wherever pieces overlap.
constexpr double kPieceSlack = 1e-9;

// One piece of the warp's mesh: where its corners land, and the part of the unit square it covers, (u, v) = from + (s · size.x,
// t · size.y) for (s, t) in its own square.
struct Piece {
    Quad quad;
    QPointF from, size;
};

struct Side {
    QPointF a, b;
};

// The box round a piece's corners, without a polygon's allocation: the mesh has a quarter of a million pieces at most.
QRectF boundsOf(const Quad& q) {
    double x0 = q.corner[0].x(), x1 = x0, y0 = q.corner[0].y(), y1 = y0;
    for (const QPointF& c : q.corner) {
        x0 = std::min(x0, c.x()), x1 = std::max(x1, c.x());
        y0 = std::min(y0, c.y()), y1 = std::max(y1, c.y());
    }
    return QRectF(QPointF(x0, y0), QPointF(x1, y1));
}

// How far the place read moves in the source, in source pixels along each of its axes, per destination pixel, where the surface's
// slopes are alongU and alongV: as QuadMap::sourceStep.
QPointF stepOf(const QPointF& alongU, const QPointF& alongV, double w, double h) {
    const double det = cross(alongU, alongV);
    if (det == 0.0)
        return {std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity()};
    const double ux = alongV.y() / det, uy = -alongV.x() / det, vx = -alongU.y() / det, vy = alongU.x() / det;
    return {std::sqrt(ux * ux + uy * uy) * w, std::sqrt(vx * vx + vy * vy) * h};
}

// Whether the surface folds over: some piece turns the other way from the warp as a whole, or has collapsed.
bool foldsOver(const WarpMesh& mesh) {
    double area = 0.0;
    const QPolygonF outline = mesh.outline();
    for (qsizetype i = 0; i < outline.size(); ++i)
        area += cross(outline[i], outline[(i + 1) % outline.size()]);
    for (int b = 0; b < mesh.across; ++b)
        for (int a = 0; a < mesh.across; ++a) {
            const std::array<QPointF, 4> c{mesh.at(a, b), mesh.at(a + 1, b), mesh.at(a + 1, b + 1), mesh.at(a, b + 1)};
            for (std::size_t i = 0; i < 4; ++i)
                if (!(cross(c[(i + 1) % 4] - c[i], c[(i + 2) % 4] - c[(i + 1) % 4]) * area > 0.0))
                    return true;
        }
    return false;
}

// The warp cut into pieces for one source box and quality.
struct WarpPieces {
    WarpSurface surface;
    QRect box;
    std::vector<Piece> pieces;  // the ring's first, then the mesh's by rows: a later piece lies on top
    bool folds = false;
    std::vector<Side> outline;  // the warped outline's sides, which a folded warp is clipped to
    QRect bounds;               // round every piece, and a pixel more for the half pixel to a pixel's centre
    double piece = 0.0;         // a mesh piece's side in the unit square

    WarpPieces(const Warp& warp, const QRect& b, Interpolation quality, double span = kPieceSpan) : surface(warp), box(b) {
        const WarpMesh mesh = WarpMesh::of(surface, span);
        folds = foldsOver(mesh);
        const QPolygonF edge = mesh.outline();
        for (qsizetype i = 0; i < edge.size(); ++i)
            outline.push_back({edge[i], edge[(i + 1) % edge.size()]});
        if (!folds)
            addRing(mesh, quality == Interpolation::Nearest ? 0.0 : filterOf(quality).radius);
        const int across = mesh.across;
        piece = 1.0 / across;
        pieces.reserve(pieces.size() + static_cast<std::size_t>(across) * across);
        for (int j = 0; j < across; ++j)
            for (int i = 0; i < across; ++i)
                pieces.push_back({{{mesh.at(i, j), mesh.at(i + 1, j), mesh.at(i + 1, j + 1), mesh.at(i, j + 1)}},
                                  QPointF(i * piece, j * piece),
                                  QPointF(piece, piece)});
        QRectF all;
        for (const Piece& p : pieces)
            all |= boundsOf(p.quad);
        bounds = all.toAlignedRect().adjusted(-1, -1, 1, 1);
    }

    // A ring of pieces round the outline, as wide as the kernel reaches past the box at its widest along the edge and a source pixel
    // more (Nearest: that pixel alone), carried out by the surface's slopes there. Its pixels' places are refined on the surface
    // too: those the curved outline takes in, where it bows out past the pieces' straight sides, read as inside it; the rest read
    // past the box's edge, so the smooth qualities' edge fades over the kernel's reach as a quad's does, and Nearest leaves them.
    // At a corner, a piece reaching both ways.
    void addRing(const WarpMesh& mesh, double radius) {
        const int across = mesh.across;
        const double w = box.width(), h = box.height(), side = 1.0 / across;
        struct Slopes {
            QPointF u, v;
        };
        // Along the edge: the top and bottom rows' slopes, then the left and right columns'.
        std::vector<Slopes> top, bottom, left, right;
        double widen = 1.0;
        const auto slopesAt = [&](int a, int b) {
            QPointF place, su, sv;
            surface.at(double(a) / across, double(b) / across, place, su, sv);
            const QPointF step = stepOf(su, sv, w, h);
            widen = std::max(widen, std::min(std::max(step.x(), step.y()), kMostWidening));
            return Slopes{su, sv};
        };
        for (int k = 0; k <= across; ++k) {
            top.push_back(slopesAt(k, 0));
            bottom.push_back(slopesAt(k, across));
            left.push_back(slopesAt(0, k));
            right.push_back(slopesAt(across, k));
        }
        const double reach = radius * widen + 1.0;  // in source pixels, and the half pixel to a pixel's centre each way
        const double ru = reach / w, rv = reach / h;
        const auto add = [&](const QPointF& tl, const QPointF& tr, const QPointF& br, const QPointF& bl, const QPointF& from,
                             const QPointF& size) { pieces.push_back({{{tl, tr, br, bl}}, from, size}); };
        for (int k = 0; k < across; ++k) {
            const auto ks = static_cast<std::size_t>(k), next = ks + 1;
            const QPointF t0 = mesh.at(k, 0), t1 = mesh.at(k + 1, 0), b0 = mesh.at(k, across), b1 = mesh.at(k + 1, across);
            add(t0 - rv * top[ks].v, t1 - rv * top[next].v, t1, t0, QPointF(k * side, -rv), QPointF(side, rv));
            add(b0, b1, b1 + rv * bottom[next].v, b0 + rv * bottom[ks].v, QPointF(k * side, 1.0), QPointF(side, rv));
            const QPointF l0 = mesh.at(0, k), l1 = mesh.at(0, k + 1), r0 = mesh.at(across, k), r1 = mesh.at(across, k + 1);
            add(l0 - ru * left[ks].u, l0, l1, l1 - ru * left[next].u, QPointF(-ru, k * side), QPointF(ru, side));
            add(r0, r0 + ru * right[ks].u, r1 + ru * right[next].u, r1, QPointF(1.0, k * side), QPointF(ru, side));
        }
        const auto end = static_cast<std::size_t>(across);
        const QPointF tl = mesh.at(0, 0), tr = mesh.at(across, 0), br = mesh.at(across, across), bl = mesh.at(0, across);
        const Slopes stl = top.front(), str = top[end], sbr = bottom[end], sbl = bottom.front();
        add(tl - ru * stl.u - rv * stl.v, tl - rv * stl.v, tl, tl - ru * stl.u, QPointF(-ru, -rv), QPointF(ru, rv));
        add(tr - rv * str.v, tr + ru * str.u - rv * str.v, tr + ru * str.u, tr, QPointF(1.0, -rv), QPointF(ru, rv));
        add(br, br + ru * sbr.u, br + ru * sbr.u + rv * sbr.v, br + rv * sbr.v, QPointF(1.0, 1.0), QPointF(ru, rv));
        add(bl - ru * sbl.u, bl, bl + rv * sbl.v, bl - ru * sbl.u + rv * sbl.v, QPointF(-ru, 1.0), QPointF(ru, rv));
    }
};

// Whether (x, y) lies inside the outline by the nonzero winding rule: the sides crossing the ray to its right, those going down
// counted once each way and those going up the other, don't cancel out.
bool wound(const std::vector<const Side*>& sides, double x, double y) {
    int winding = 0;
    for (const Side* s : sides) {
        const QPointF a = s->a, b = s->b;
        if ((a.y() <= y) == (b.y() <= y))
            continue;
        if (x < a.x() + (y - a.y()) * (b.x() - a.x()) / (b.y() - a.y()))
            winding += b.y() > a.y() ? 1 : -1;
    }
    return winding != 0;
}

// Where in the unit square a destination pixel reads, and from which piece; piece < 0 where it reads nothing.
struct Place {
    double u = 0.0, v = 0.0;
    int piece = -1;
    bool inside() const { return u >= 0.0 && u <= 1.0 && v >= 0.0 && v <= 1.0; }
};

// The pieces over each of the listed destination tiles, in their order, and how each pixel of a tile finds its place. Every piece
// is binned, so overlaps are settled the same whichever tiles are listed.
struct WarpPlaces {
    const WarpPieces& warp;
    QRect landing;
    std::vector<TileCoord> listed;       // sorted by rows, within landing
    std::vector<std::vector<int>> over;  // the pieces over each listed tile
    QRect every;                         // when every tile of landing is listed, their numbers' rectangle

    WarpPlaces(const WarpPieces& w, const QRect& limit, std::vector<TileCoord> tiles) : warp(w), landing(w.bounds & limit) {
        if (landing.isEmpty())
            return;
        sortUnique(tiles);
        for (const TileCoord c : tiles)
            if (TiledImage::tileRect(c.x, c.y).intersects(landing))
                listed.push_back(c);
        over.resize(listed.size());
        if (std::int64_t(listed.size()) == tilesIn(landing))
            every = QRect(QPoint(floorDiv(landing.left(), kTile), floorDiv(landing.top(), kTile)),
                          QPoint(floorDiv(landing.right(), kTile), floorDiv(landing.bottom(), kTile)));
        for (std::size_t i = 0; i < warp.pieces.size(); ++i) {
            const QRect r = boundsOf(warp.pieces[i].quad).toAlignedRect() & landing;
            if (r.isEmpty())
                continue;
            // A large piece over few listed tiles (content far apart in a large box) looks through the list, not its tiles.
            if (tilesIn(r) <= std::int64_t(listed.size())) {
                for (int ty = floorDiv(r.top(), kTile); ty <= floorDiv(r.bottom(), kTile); ++ty)
                    for (int tx = floorDiv(r.left(), kTile); tx <= floorDiv(r.right(), kTile); ++tx)
                        if (const int at = indexOf(tx, ty); at >= 0)
                            over[static_cast<std::size_t>(at)].push_back(static_cast<int>(i));
            } else {
                for (std::size_t at = 0; at < listed.size(); ++at)
                    if (TiledImage::tileRect(listed[at].x, listed[at].y).intersects(r))
                        over[at].push_back(static_cast<int>(i));
            }
        }
    }

    // Where tile (tx, ty) is in the list, or -1.
    int indexOf(int tx, int ty) const {
        if (!every.isEmpty())
            return every.contains(tx, ty) ? (ty - every.top()) * every.width() + (tx - every.left()) : -1;
        const auto byRows = [](TileCoord a, TileCoord b) { return a.y != b.y ? a.y < b.y : a.x < b.x; };
        const auto at = std::lower_bound(listed.begin(), listed.end(), TileCoord{tx, ty}, byRows);
        return at != listed.end() && at->x == tx && at->y == ty ? static_cast<int>(at - listed.begin()) : -1;
    }

    std::vector<TileCoord> tiles() const {
        std::vector<TileCoord> out;
        for (std::size_t i = 0; i < listed.size(); ++i)
            if (!over[i].empty())
                out.push_back(listed[i]);
        return out;
    }

    // The places of tile (tx, ty)'s pixels within landing, kTile × kTile row by row.
    void fill(int tx, int ty, std::vector<Place>& places) const {
        places.assign(static_cast<std::size_t>(kTile) * kTile, Place{});
        const int listedAt = indexOf(tx, ty);
        if (listedAt < 0)
            return;
        const std::vector<int>& list = over[static_cast<std::size_t>(listedAt)];
        const QRect part = TiledImage::tileRect(tx, ty) & landing;
        if (list.empty() || part.isEmpty())
            return;
        std::vector<char> inside;  // a folded warp's clip, pixel by pixel
        if (warp.folds) {
            std::vector<const Side*> near;
            for (const Side& s : warp.outline)
                if (std::max(s.a.y(), s.b.y()) >= part.top() && std::min(s.a.y(), s.b.y()) <= part.bottom() + 1 &&
                    std::max(s.a.x(), s.b.x()) >= part.left())
                    near.push_back(&s);
            inside.assign(places.size(), 0);
            for (int y = part.top(); y <= part.bottom(); ++y)
                for (int x = part.left(); x <= part.right(); ++x)
                    inside[index(tx, ty, x, y)] = wound(near, x + 0.5, y + 0.5) ? 1 : 0;
        }
        for (const int i : list) {
            const Piece& piece = warp.pieces[static_cast<std::size_t>(i)];
            const QuadMap map(piece.quad, 0.0, false);
            const QRect r = boundsOf(piece.quad).toAlignedRect() & part;
            for (int y = r.top(); y <= r.bottom(); ++y)
                for (int x = r.left(); x <= r.right(); ++x) {
                    const std::size_t at = index(tx, ty, x, y);
                    double s, t;
                    if ((warp.folds && !inside[at]) || !map.inverseBilinear(x + 0.5, y + 0.5, s, t) || s < -kPieceSlack ||
                        s > 1.0 + kPieceSlack || t < -kPieceSlack || t > 1.0 + kPieceSlack)
                        continue;
                    places[at] = {piece.from.x() + s * piece.size.x(), piece.from.y() + t * piece.size.y(), i};
                }
        }
        for (int y = part.top(); y <= part.bottom(); ++y)
            for (int x = part.left(); x <= part.right(); ++x)
                if (Place& p = places[index(tx, ty, x, y)]; p.piece >= 0)
                    refine(warp.pieces[static_cast<std::size_t>(p.piece)], x + 0.5, y + 0.5, p);
    }

    static std::size_t index(int tx, int ty, int x, int y) {
        return static_cast<std::size_t>(y - ty * kTile) * kTile + static_cast<std::size_t>(x - tx * kTile);
    }

    // The piece's estimate of where (x, y) reads, brought onto the surface by Newton's method. A step that leaves the piece by
    // more than its own size (near a fold, where the surface turns back and the step could cross to the other sheet) keeps the
    // estimate.
    void refine(const Piece& piece, double x, double y, Place& p) const {
        double u = p.u, v = p.v;
        for (int k = 0; k < kWarpNewtonSteps; ++k) {
            QPointF at, su, sv;
            warp.surface.at(u, v, at, su, sv);
            const double det = cross(su, sv);
            if (det == 0.0)
                return;
            const QPointF miss = at - QPointF(x, y);
            u -= cross(miss, sv) / det;
            v -= cross(su, miss) / det;
        }
        if (std::isfinite(u) && std::isfinite(v) && std::abs(u - p.u) <= piece.size.x() && std::abs(v - p.v) <= piece.size.y())
            p.u = u, p.v = v;
    }

    // How far the place read moves in the source per destination pixel at p: the surface's slopes at the place, or, past the
    // box's edge, at the edge's nearest place.
    QPointF step(const Place& p) const {
        QPointF at, su, sv;
        warp.surface.at(std::clamp(p.u, 0.0, 1.0), std::clamp(p.v, 0.0, 1.0), at, su, sv);
        return stepOf(su, sv, warp.box.width(), warp.box.height());
    }
};

// Where the pixels reading from `part` of the source box lie: the surface over the part, sampled at its corners, edges' middles and
// centre (a part is a tile at most, over which the surface is as good as affine), and the kernel's reach past that in destination
// pixels, with the ring's source pixel, and the half pixel to a pixel's centre and a pixel for rounding.
QRect landsOf(const WarpSurface& surface, const QRect& box, const QRect& part, double radius) {
    const double w = box.width(), h = box.height();
    const double u0 = (part.left() - box.left()) / w, u1 = (part.right() + 1 - box.left()) / w;
    const double v0 = (part.top() - box.top()) / h, v1 = (part.bottom() + 1 - box.top()) / h;
    const QPointF first = surface.at(u0, v0);
    double x0 = first.x(), x1 = x0, y0 = first.y(), y1 = y0;
    for (const double v : {v0, (v0 + v1) / 2.0, v1})
        for (const double u : {u0, (u0 + u1) / 2.0, u1}) {
            const QPointF p = surface.at(u, v);
            x0 = std::min(x0, p.x()), x1 = std::max(x1, p.x());
            y0 = std::min(y0, p.y()), y1 = std::max(y1, p.y());
        }
    const QRectF lands(QPointF(x0, y0), QPointF(x1, y1));
    QPointF place, su, sv;
    surface.at((u0 + u1) / 2.0, (v0 + v1) / 2.0, place, su, sv);
    const double scale =
        std::max({1.0, std::sqrt(su.x() * su.x() + su.y() * su.y()) / w, std::sqrt(sv.x() * sv.x() + sv.y() * sv.y()) / h});
    const double reach = (radius + 1.0) * scale + 2.0;
    return lands.adjusted(-reach, -reach, reach, reach).toAlignedRect();
}

// resamplePlane and resampleSmooth for a warp: each destination pixel reads at its place, the one source pixel there in Nearest,
// the kernel round it in the smooth qualities, widened by the surface's shrink there as for a quad.
template <int N, typename Source, typename Emit>
void warpPlane(const Source& source, const WarpPieces& warp, const QRect& limit, std::int64_t denseTiles, Interpolation quality, Edge edge,
               Emit& deliver) {
    const QRect box = warp.box;
    const QRect landing = warp.bounds & limit;
    if (source.empty() || box.isEmpty() || landing.isEmpty())
        return;
    const Filter filter = filterOf(quality);
    const double w = box.width(), h = box.height();
    std::vector<TileCoord> tiles;
    if (!visitOnlyLandingTiles() && tilesIn(landing) <= denseTiles)
        addTilesOf(landing, tiles);
    else
        source.forEachTile([&](const QRect& part) { addTilesOf(landsOf(warp.surface, box, part, filter.radius) & landing, tiles); });
    const WarpPlaces places(warp, limit, std::move(tiles));
    renderTiles<N>(
        places.tiles(),
        [&](int tx, int ty, std::uint16_t* values) {
            std::vector<Place> found;
            places.fill(tx, ty, found);
            const QRect part = TiledImage::tileRect(tx, ty) & places.landing;
            auto read = source.cursor();
            Taps xs, ys;
            bool any = false;
            for (int y = part.top(); y <= part.bottom(); ++y)
                for (int x = part.left(); x <= part.right(); ++x) {
                    const std::size_t at = WarpPlaces::index(tx, ty, x, y);
                    const Place& p = found[at];
                    if (p.piece < 0)
                        continue;
                    std::uint16_t* out = values + at * N;
                    if (quality == Interpolation::Nearest) {
                        if (!p.inside())
                            continue;  // in the ring, or between a piece's side and the outline curving in from it
                        const int sx = std::clamp(box.left() + int(std::floor(p.u * w)), box.left(), box.right());
                        const int sy = std::clamp(box.top() + int(std::floor(p.v * h)), box.top(), box.bottom());
                        if (!source.contains(sx, sy))
                            continue;
                        const std::uint16_t* q = read.at(sx, sy);
                        std::copy_n(q, N, out);
                        any = any || q[N - 1] != 0;
                        continue;
                    }
                    const QPointF step = places.step(p);
                    tapsOf(filter, box.left() + p.u * w - 0.5, step.x(), box.left(), box.right(), xs);
                    tapsOf(filter, box.top() + p.v * h - 0.5, step.y(), box.top(), box.bottom(), ys);
                    any = weighPixel<N>(read, source.rect, xs, ys, edge, out) || any;
                }
            return any;
        },
        deliver);
}

QRect reachOf(const QRect& canvas, const QRect& landing, const QRect& area) {
    const QPoint corner(floorDiv(landing.left(), kTile) * kTile, floorDiv(landing.top(), kTile) * kTile);
    return (canvas | QRect(corner, landing.bottomRight())).intersected(area);
}

SelectionMask warpMask(const SelectionMask& src, const QRect& sourceRect, const Warp& warp, Interpolation interpolation, Edge edge) {
    MaskSink sink(src.size());
    const WarpPieces pieces(warp, sourceRect, interpolation);
    if (src.keepsOffCanvas()) {  // a layer's mask: what lands past the canvas is kept, as the layer's pixels are
        sink.out.keepOffCanvas();
        warpPlane<1>(storedPlaneOf(src, sourceRect), pieces, reachOf(src.rect(), pieces.bounds, src.area()),
                     tilesIn(nearAreaOf(src.size())), interpolation, edge, sink);
    } else {
        warpPlane<1>(planeOf(src, sourceRect), pieces, src.rect(), tilesIn(src.rect()), interpolation, edge, sink);
    }
    sink.out.squeeze();
    return std::move(sink.out);
}

}

TiledImage resample(const TiledImage& src, const QRect& sourceRect, const Warp& warp, Interpolation interpolation) {
    ImageSink sink(src.size());
    const WarpPieces pieces(warp, sourceRect, interpolation);
    warpPlane<4>(planeOf(src, sourceRect), pieces, reachOf(src.rect(), pieces.bounds, src.paintArea()), tilesIn(src.nearArea()),
                 interpolation, Edge::Fades, sink);
    sink.out.squeeze();
    return std::move(sink.out);
}

SelectionMask resample(const SelectionMask& src, const QRect& sourceRect, const Warp& warp, Interpolation interpolation) {
    return warpMask(src, sourceRect, warp, interpolation, Edge::Fades);
}

SelectionMask resampleCarried(const SelectionMask& src, const QRect& sourceRect, const Warp& warp, Interpolation interpolation) {
    return warpMask(src, sourceRect, warp, interpolation, Edge::Holds);
}

WarpTriangles warpTriangles(const QRect& sourceRect, const Warp& warp, Interpolation interpolation, double mostSpan) {
    const WarpPieces pieces(warp, sourceRect, interpolation, mostSpan);
    WarpTriangles out;
    out.piece = pieces.piece;
    out.corners.reserve(pieces.pieces.size() * 6);
    for (const Piece& p : pieces.pieces) {
        const std::array<QPointF, 4> at{p.from, p.from + QPointF(p.size.x(), 0), p.from + p.size, p.from + QPointF(0, p.size.y())};
        const auto corner = [&](std::size_t i) {
            return std::array<float, 4>{float(p.quad.corner[i].x()), float(p.quad.corner[i].y()), float(at[i].x()), float(at[i].y())};
        };
        constexpr std::array<std::size_t, 6> kTwoTriangles{0, 1, 2, 0, 2, 3};
        for (const std::size_t i : kTwoTriangles)
            out.corners.push_back(corner(i));
    }
    return out;
}

QRect landingBounds(const QRect& sourceRect, const Warp& warp, Interpolation interpolation) {
    if (sourceRect.isEmpty())
        return {};
    return WarpPieces(warp, sourceRect, interpolation).bounds;
}

SelectionMask landingOf(const SelectionMask& like, const QRect& box, const Warp& warp, Interpolation interpolation,
                        const std::vector<TileCoord>& tiles) {
    SelectionMask out(like.size());
    if (like.keepsOffCanvas())
        out.keepOffCanvas();
    if (box.isEmpty())
        return out;
    const WarpPieces pieces(warp, box, interpolation);
    const WarpPlaces places(pieces, out.area(), tiles);
    const Filter filter = filterOf(interpolation);
    std::vector<Place> found;
    for (const TileCoord c : tiles) {
        const QRect part = TiledImage::tileRect(c.x, c.y) & places.landing;
        if (part.isEmpty())
            continue;
        places.fill(c.x, c.y, found);
        SelectionTile* t = nullptr;
        for (int y = part.top(); y <= part.bottom(); ++y)
            for (int x = part.left(); x <= part.right(); ++x) {
                const Place& p = found[WarpPlaces::index(c.x, c.y, x, y)];
                if (p.piece < 0 || (interpolation == Interpolation::Nearest && !p.inside()))
                    continue;
                if (interpolation != Interpolation::Nearest) {
                    // As resampleCarried: a pixel whose kernel weighs the box's pixels at more than nothing.
                    Taps xs, ys;
                    const QPointF step = places.step(p);
                    tapsOf(filter, box.left() + p.u * box.width() - 0.5, step.x(), box.left(), box.right(), xs);
                    tapsOf(filter, box.top() + p.v * box.height() - 0.5, step.y(), box.top(), box.bottom(), ys);
                    if (xs.empty() || ys.empty() || !(xs.in * ys.in > 0.0))
                        continue;
                }
                if (!t)
                    t = out.writableTile(c.x, c.y);
                t->row(y - c.y * kTile)[x - c.x * kTile] = SelectionMask::kOne;
            }
    }
    out.squeeze();
    return out;
}
}
