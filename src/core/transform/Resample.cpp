#include "core/transform/Resample.h"

#include "core/util/ParallelFor.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <mutex>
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

    QuadMap(const Quad& q, double persp) : perspective(std::clamp(persp, 0.0, 1.0)) {
        a = q.corner[0];
        e = q.corner[1] - q.corner[0];
        f = q.corner[3] - q.corner[0];
        g = q.corner[0] - q.corner[1] + q.corner[2] - q.corner[3];
        if (perspective > 0.0)
            hasProjective = QTransform::quadToSquare(QPolygonF({q.corner[0], q.corner[1], q.corner[2], q.corner[3]}), projective);
        if (hasProjective)
            toQuad = projective.inverted();
    }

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
                margin = std::max(margin, std::hypot(p.x() - b.x(), p.y() - b.y()));
            }
        }
        return points.boundingRect().adjusted(-margin, -margin, margin, margin);
    }

    bool inverse(double x, double y, double& u, double& v) const {
        const QPointF h(x - a.x(), y - a.y());
        const double k2 = cross(g, f), k1 = cross(e, f) + cross(h, g), k0 = cross(h, e);
        const double scale = std::max(1e-12, std::hypot(e.x(), e.y()) * std::hypot(f.x(), f.y()));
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
        if (best == 1e300)
            return false;
        if (hasProjective) {
            const QPointF p = projective.map(QPointF(x, y));
            u += (p.x() - u) * perspective;
            v += (p.y() - v) * perspective;
        }
        return true;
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
            auto read = source.cursor();
            bool any = false;
            for (int y = part.top(); y <= part.bottom(); ++y)
                for (int x = part.left(); x <= part.right(); ++x) {
                    double u, v;
                    if (!map.inverse(x + 0.5, y + 0.5, u, v) || u < 0.0 || u > 1.0 || v < 0.0 || v > 1.0)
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

TiledImage resample(const TiledImage& src, const QRect& sourceRect, const Quad& dest, Interpolation, double perspective) {
    ImageSink sink(src.size());
    // The canvas, and what lands past its edge, kept as paint is. The corner stays on a tile's edge.
    const QRect landing = QPolygonF({dest.corner[0], dest.corner[1], dest.corner[2], dest.corner[3]}).boundingRect().toAlignedRect();
    const QPoint corner(floorDiv(landing.left(), kTile) * kTile, floorDiv(landing.top(), kTile) * kTile);
    const QRect reach = (src.rect() | QRect(corner, landing.bottomRight())).intersected(src.paintArea());
    resamplePlane<4>(planeOf(src, sourceRect), sourceRect, dest, perspective, reach, tilesIn(src.nearArea()), sink);
    sink.out.squeeze();
    return std::move(sink.out);
}

SelectionMask resample(const SelectionMask& src, const QRect& sourceRect, const Quad& dest, Interpolation, double perspective) {
    MaskSink sink(src.size());
    if (src.keepsOffCanvas()) {  // a layer's mask: what lands past the canvas is kept, as the layer's pixels are
        sink.out.keepOffCanvas();
        const QRect landing = QPolygonF({dest.corner[0], dest.corner[1], dest.corner[2], dest.corner[3]}).boundingRect().toAlignedRect();
        const QPoint corner(floorDiv(landing.left(), kTile) * kTile, floorDiv(landing.top(), kTile) * kTile);
        const QRect reach = (src.rect() | QRect(corner, landing.bottomRight())).intersected(src.area());
        resamplePlane<1>(storedPlaneOf(src, sourceRect), sourceRect, dest, perspective, reach, tilesIn(nearAreaOf(src.size())), sink);
        sink.out.squeeze();
        return std::move(sink.out);
    }
    resamplePlane<1>(planeOf(src, sourceRect), sourceRect, dest, perspective, src.rect(), tilesIn(src.rect()), sink);
    sink.out.squeeze();
    return std::move(sink.out);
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

SelectionMask landingOf(const SelectionMask& like, const QRect& box, const Quad& dest, double perspective,
                        const std::vector<TileCoord>& tiles) {
    if (box.isEmpty())
        return coverageIn(like, {}, {}, false, [](int, int) { return false; });
    const QuadMap map(dest, perspective);
    const QRect landing = QPolygonF({dest.corner[0], dest.corner[1], dest.corner[2], dest.corner[3]}).boundingRect().toAlignedRect();
    // As resample: a pixel takes what is under its centre, when that falls in the box.
    return coverageIn(like, tiles, landing, false, [&map](int x, int y) {
        double u, v;
        return map.inverse(x + 0.5, y + 0.5, u, v) && u >= 0.0 && u <= 1.0 && v >= 0.0 && v <= 1.0;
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

}
