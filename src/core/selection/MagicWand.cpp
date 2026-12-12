#include "core/selection/MagicWand.h"

#include "core/io/FileLimits.h"
#include "core/util/ParallelFor.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <utility>
#include <vector>

namespace doodlebold::selection {

namespace {

// Enclosed Transparent Area reaches this far under the soft edge of the lines around it.
constexpr int kFringeReach = 2;
// Squared distance standing for "no such pixel anywhere".
constexpr float kFar = 1e20f;
// Whole-canvas passes over rows hand the workers this many rows at a time: enough that a job outlasts the hand-out, and that the
// distance pass keeps one scratch for all of them.
constexpr int kRowsAJob = 16;

// Leaves each value unset as the grid is made, for a pass that writes every one itself on the workers: zeroing the canvas's grid
// of pixels on one thread first was a sixth of a click on a blank layer.
template <typename T> struct LeftUnset : std::allocator<T> {
    template <typename U> struct rebind {
        using other = LeftUnset<U>;
    };
    LeftUnset() = default;
    // A container may make an allocator of another type from it (MSVC's vector does in debug builds).
    template <typename U> LeftUnset(const LeftUnset<U>&) noexcept {}
    template <typename U> void construct(U* p) noexcept { ::new (static_cast<void*>(p)) U; }
    template <typename U, typename... A> void construct(U* p, A&&... a) { ::new (static_cast<void*>(p)) U(std::forward<A>(a)...); }
};
struct Unset {};

// One value per pixel of the canvas, row by row.
template <typename T> struct Grid {
    int width = 0;
    int height = 0;
    std::vector<T, LeftUnset<T>> v;

    Grid(int w, int h) : Grid(w, h, Unset{}) { std::fill(v.begin(), v.end(), T{}); }
    // Every value is left for the caller to write.
    Grid(int w, int h, Unset) : width(w), height(h), v(std::size_t(w) * std::size_t(h)) {}
    std::size_t index(int x, int y) const { return std::size_t(y) * std::size_t(width) + std::size_t(x); }
    bool contains(int x, int y) const { return x >= 0 && y >= 0 && x < width && y < height; }
    T& at(int x, int y) { return v[index(x, y)]; }
    const T& at(int x, int y) const { return v[index(x, y)]; }
};

using Pixel = std::array<std::uint8_t, 4>;  // premultiplied RGBA, 8 bits a channel
using Mask = Grid<std::uint8_t>;            // 1 inside, 0 outside

void copyTile(const Tile& tile, int tx, int ty, Grid<Pixel>& out) {
    const QRect r = TiledImage::tileRect(tx, ty).intersected(QRect(0, 0, out.width, out.height));
    for (int y = r.top(); y <= r.bottom(); ++y)
        for (int x = r.left(); x <= r.right(); ++x) {
            const Channel* c = tile.at(x - tx * Tile::kSize, y - ty * Tile::kSize);
            out.at(x, y) = {toUnorm8(c[0]), toUnorm8(c[1]), toUnorm8(c[2]), toUnorm8(c[3])};
        }
}

void clearTile(int tx, int ty, Grid<Pixel>& out) {
    const QRect r = TiledImage::tileRect(tx, ty).intersected(QRect(0, 0, out.width, out.height));
    for (int y = r.top(); y <= r.bottom(); ++y)
        std::fill_n(&out.at(r.left(), y), r.width(), Pixel{});
}

// A row of tiles to each worker: each writes every pixel of its own rows of the grid, 0 where there is no tile.
Grid<Pixel> readPixels(const TiledImage& image) {
    Grid<Pixel> out(image.size().width(), image.size().height(), Unset{});
    parallelFor(image.tilesY(), [&](int ty) {
        for (int tx = 0; tx < image.tilesX(); ++tx)
            if (const Tile* t = image.tile(tx, ty))
                copyTile(*t, tx, ty, out);
            else
                clearTile(tx, ty, out);
    });
    return out;
}

// How far apart two colours are: their most different channel, alpha included.
int difference(const Pixel& a, const Pixel& b) {
    int most = 0;
    for (std::size_t c = 0; c < 4; ++c)
        most = std::max(most, std::abs(int(a[c]) - int(b[c])));
    return most;
}

// The pixels the area may take in: transparent enough, or close enough to the clicked colour. `every` says whether all of them may.
Mask joinable(const Grid<Pixel>& px, const QPoint& seed, const WandOptions& o, bool& every) {
    Mask out(px.width, px.height, Unset{});
    const Pixel clicked = px.at(seed.x(), seed.y());
    const int jobs = (px.height + kRowsAJob - 1) / kRowsAJob;
    std::vector<std::uint8_t> everyInJob(static_cast<std::size_t>(jobs), 1);
    parallelFor(jobs, [&](int job) {
        const std::size_t from = px.index(0, job * kRowsAJob), to = px.index(0, std::min(px.height, (job + 1) * kRowsAJob));
        std::uint8_t all = 1;
        for (std::size_t i = from; i < to; ++i) {
            out.v[i] = o.mode == WandMode::EnclosedTransparent ? px.v[i][3] <= o.transparencyRange
                                                               : difference(px.v[i], clicked) <= o.colourThreshold;
            all &= out.v[i];
        }
        everyInJob[std::size_t(job)] = all;
    });
    every = std::ranges::all_of(everyInJob, [](std::uint8_t all) { return all != 0; });
    return out;
}

// The connected part of `allowed` around the seed, a row's run at a time.
Mask floodFrom(const Mask& allowed, const QPoint& seed, bool eight) {
    Mask region(allowed.width, allowed.height);
    if (!allowed.at(seed.x(), seed.y()))
        return region;
    const int reach = eight ? 1 : 0;  // diagonal neighbours: look one pixel further along the rows above and below
    std::vector<QPoint> todo{seed};
    while (!todo.empty()) {
        const QPoint p = todo.back();
        todo.pop_back();
        if (region.at(p.x(), p.y()))
            continue;
        int left = p.x(), right = p.x();
        while (left > 0 && allowed.at(left - 1, p.y()) && !region.at(left - 1, p.y()))
            --left;
        while (right + 1 < allowed.width && allowed.at(right + 1, p.y()) && !region.at(right + 1, p.y()))
            ++right;
        for (int x = left; x <= right; ++x)
            region.at(x, p.y()) = 1;
        for (const int y : {p.y() - 1, p.y() + 1}) {
            if (y < 0 || y >= allowed.height)
                continue;
            bool inRun = false;
            for (int x = std::max(0, left - reach); x <= std::min(allowed.width - 1, right + reach); ++x) {
                const bool open = allowed.at(x, y) && !region.at(x, y);
                if (open && !inRun)
                    todo.emplace_back(x, y);
                inRun = open;
            }
        }
    }
    return region;
}

// The squared distance transform along one row or column (Felzenszwalb and Huttenlocher, "Distance Transforms of Sampled
// Functions", 2012): the lower envelope of the parabolas rooted at each sample. Its scratch is kept from one line to the next.
struct Envelope {
    std::vector<float> in;
    std::vector<int> roots;
    std::vector<float> bounds;
    explicit Envelope(std::size_t longest) : in(longest), roots(longest), bounds(longest + 1) {}
};

// A line all 0 or all kFar comes out as it went in, so it is left alone. All 0: each sample's parabola meets the last one's at
// the half-way point, exact in float for any canvas, so every sample keeps its own, at 0. All kFar: the result is kFar plus a
// squared distance of at most kMaxCanvasSide², 2^28, under half of kFar's float step (2^43), so it rounds back to kFar.
static_assert(double(kMaxCanvasSide) * kMaxCanvasSide < 0x1p42, "kFar's float step must swallow any squared distance");
bool leftAsItIs(const float* f, int n) {
    return (f[0] == 0.0f || f[0] == kFar) && std::all_of(f, f + n, [first = f[0]](float v) { return v == first; });
}

void distanceAlong(float* f, int n, Envelope& e) {
    if (leftAsItIs(f, n))
        return;
    std::copy_n(f, n, e.in.begin());
    const std::vector<float>& in = e.in;
    std::vector<int>& roots = e.roots;
    std::vector<float>& bounds = e.bounds;
    int k = 0;
    roots[0] = 0;
    bounds[0] = -kFar;
    bounds[1] = kFar;
    for (int q = 1; q < n; ++q) {
        float s = 0;
        while (true) {
            const int r = roots[std::size_t(k)];
            const double rise = (double(in[std::size_t(q)]) + double(q) * q) - (double(in[std::size_t(r)]) + double(r) * r);
            s = float(rise / double(2 * (q - r)));
            if (s > bounds[std::size_t(k)] || k == 0)
                break;
            --k;
        }
        if (s <= bounds[std::size_t(k)])
            k = -1;  // the first parabola is hidden too: this one starts the envelope
        ++k;
        roots[std::size_t(k)] = q;
        bounds[std::size_t(k)] = k == 0 ? -kFar : s;
        bounds[std::size_t(k) + 1] = kFar;
    }
    k = 0;
    for (int q = 0; q < n; ++q) {
        while (bounds[std::size_t(k) + 1] < float(q))
            ++k;
        const int r = roots[std::size_t(k)];
        f[q] = float((q - r) * (q - r)) + in[std::size_t(r)];
    }
}

// The columns' pass copies out a strip of this many adjacent columns at a time, reading the grid a row's part at a time instead
// of a float a row, and works each column on its own copy. 16 floats are one 64-byte cache line. Also tried, on one thread with
// Gap Tolerance 4 on 8000 px line art: 8 columns took 1.5 % longer, 32 and 64 about 0.5 % and 1.5 % less. 16 was kept because a
// strip of a 16384 px column then needs 1 MiB of scratch a worker, which stays in the cache where 64 columns' 4 MiB doesn't.
constexpr int kStripColumns = 16;

// The squared distance from every pixel to the nearest pixel of `mask` that holds `value`. Each column, and then each row, is
// worked out on its own, so they go to the workers.
Grid<float> squaredDistanceTo(const Mask& mask, std::uint8_t value) {
    Grid<float> d(mask.width, mask.height);
    for (std::size_t i = 0; i < mask.v.size(); ++i)
        d.v[i] = mask.v[i] == value ? 0.0f : kFar;
    const int height = d.height, width = d.width;
    parallelFor((width + kStripColumns - 1) / kStripColumns, [&](int strip) {
        const int left = strip * kStripColumns, columns = std::min(kStripColumns, width - left);
        Envelope e{std::size_t(height)};
        std::vector<float> copy(std::size_t(columns) * std::size_t(height));
        for (int y = 0; y < height; ++y)
            for (int c = 0; c < columns; ++c)
                copy[std::size_t(c) * std::size_t(height) + std::size_t(y)] = d.at(left + c, y);
        for (int c = 0; c < columns; ++c)
            distanceAlong(&copy[std::size_t(c) * std::size_t(height)], height, e);
        for (int y = 0; y < height; ++y)
            for (int c = 0; c < columns; ++c)
                d.at(left + c, y) = copy[std::size_t(c) * std::size_t(height) + std::size_t(y)];
    });
    parallelFor((height + kRowsAJob - 1) / kRowsAJob, [&](int job) {
        Envelope e{std::size_t(width)};
        for (int y = job * kRowsAJob; y < std::min(height, (job + 1) * kRowsAJob); ++y)
            distanceAlong(&d.at(0, y), width, e);
    });
    return d;
}

// The allowed pixels further than `limit` from every pixel `allowed` leaves out, `limit` being a squared distance: the radius's
// square, or less where the seed is nearer a wall. Its distance grid is freed on return, before the next is made, so Gap
// Tolerance never holds two at once.
Mask roomyPart(const Mask& allowed, const QPoint& seed, float radius, float& limit) {
    const Grid<float> toWall = squaredDistanceTo(allowed, 0);
    limit = std::min(radius * radius, toWall.at(seed.x(), seed.y()) - 1.0f);
    Mask roomy(allowed.width, allowed.height);
    for (std::size_t i = 0; i < roomy.v.size(); ++i)
        roomy.v[i] = allowed.v[i] && toWall.v[i] > limit;
    return roomy;
}

// The allowed pixels within `reach` of the core.
Mask nearTheCore(const Mask& allowed, const Mask& core, float reach) {
    const Grid<float> toCore = squaredDistanceTo(core, 1);
    Mask near(allowed.width, allowed.height);
    for (std::size_t i = 0; i < near.v.size(); ++i)
        near.v[i] = allowed.v[i] && toCore.v[i] <= reach * reach;
    return near;
}

// Gap Tolerance: the area is first found as if the lines around it were thicker by half the gap, so it can't pass through a gap
// that narrow, and then grows back out to the lines. A click in a place narrower than that still fills it.
Mask fillClosingGaps(const Mask& allowed, const QPoint& seed, int gap, bool eight) {
    const float radius = float(gap + 1) / 2.0f;
    float limit = 0.0f;
    const Mask core = floodFrom(roomyPart(allowed, seed, radius, limit), seed, eight);
    const float back = std::sqrt(std::max(limit, 0.0f)) + 1.0f;
    return floodFrom(nearTheCore(allowed, core, back), seed, eight);
}

// The region's pixels with a neighbour outside it, row by row. The workers find them a job of rows each, joined in order.
std::vector<QPoint> edgeOf(const Mask& region) {
    const int jobs = (region.height + kRowsAJob - 1) / kRowsAJob;
    std::vector<std::vector<QPoint>> found(static_cast<std::size_t>(jobs));
    parallelFor(jobs, [&](int job) {
        std::vector<QPoint>& edge = found[std::size_t(job)];
        for (int y = job * kRowsAJob; y < std::min(region.height, (job + 1) * kRowsAJob); ++y)
            for (int x = 0; x < region.width; ++x) {
                if (!region.at(x, y))
                    continue;
                for (const QPoint n : {QPoint(x - 1, y), QPoint(x + 1, y), QPoint(x, y - 1), QPoint(x, y + 1)})
                    if (region.contains(n.x(), n.y()) && !region.at(n.x(), n.y())) {
                        edge.emplace_back(x, y);
                        break;
                    }
            }
    });
    std::vector<QPoint> edge;
    for (const std::vector<QPoint>& part : found)
        edge.insert(edge.end(), part.begin(), part.end());
    return edge;
}

// Enclosed Transparent Area reaches under the soft edge of the lines around it, climbing each line's fringe while it gets more
// solid, so a fill leaves no pale ring inside the lines. Never into a fully solid pixel.
void reachUnderLines(Mask& region, const Grid<Pixel>& px, int transparent) {
    std::vector<QPoint> frontier = edgeOf(region);
    for (int step = 0; step < kFringeReach && !frontier.empty(); ++step) {
        std::vector<QPoint> next;
        for (const QPoint p : frontier) {
            const int from = px.at(p.x(), p.y())[3];
            for (const QPoint n :
                 {QPoint(p.x() - 1, p.y()), QPoint(p.x() + 1, p.y()), QPoint(p.x(), p.y() - 1), QPoint(p.x(), p.y() + 1)}) {
                if (!region.contains(n.x(), n.y()) || region.at(n.x(), n.y()))
                    continue;
                const int alpha = px.at(n.x(), n.y())[3];
                if (alpha > transparent && alpha < 255 && alpha >= from) {
                    region.at(n.x(), n.y()) = 1;
                    next.push_back(n);
                }
            }
        }
        frontier = std::move(next);
    }
}

// Anti-Aliasing: a pixel just outside the area is covered by the share of its 3 × 3 neighbourhood inside, weighted 1-2-1 each
// way, so the edge softens outward and the area itself stays whole.
std::uint16_t softEdge(const Mask& region, int x, int y) {
    constexpr int kWeights[3] = {1, 2, 1};
    int inside = 0;
    for (int dy = -1; dy <= 1; ++dy)
        for (int dx = -1; dx <= 1; ++dx)
            if (region.contains(x + dx, y + dy) && region.at(x + dx, y + dy))
                inside += kWeights[dx + 1] * kWeights[dy + 1];
    return std::uint16_t((inside * SelectionMask::kOne + 8) / 16);
}

// 1 where pixel (x0 + i, y) has a pixel of the area in its 3 × 3 neighbourhood, for i < n, so softEdge is asked only where it can
// give more than 0. `column` is scratch at least n + 2 long.
void nearTheArea(const Mask& region, int y, int x0, int n, std::vector<std::uint8_t>& column, std::uint8_t* out) {
    const int from = std::max(0, x0 - 1), to = std::min(region.width, x0 + n + 1);  // the columns read
    const std::uint8_t* here = &region.v[region.index(0, y)];
    const std::uint8_t* above = y > 0 ? here - region.width : here;
    const std::uint8_t* below = y + 1 < region.height ? here + region.width : here;
    for (int x = from; x < to; ++x)
        column[std::size_t(x - from)] = here[x] | above[x] | below[x];
    for (int x = x0; x < x0 + n; ++x)
        out[x - x0] = std::uint8_t(column[std::size_t(x - from)] | (x > from ? column[std::size_t(x - 1 - from)] : 0) |
                                   (x + 1 < to ? column[std::size_t(x + 1 - from)] : 0));
}

// What toSelection makes of one tile: nothing, every value inside (stored as the shared full tile, or for a tile on the canvas's
// right or bottom edge as values of its own, by setUniform), or values of its own. `firstRow` is the first of its rows holding a
// value other than 0, the row at which writing the mask a row at a time would have stored it.
struct BuiltTile {
    std::shared_ptr<SelectionTile> own;
    bool full = false;
    int firstRow = -1;
};

BuiltTile buildTile(const Mask& region, bool antialias, int tx, int ty, std::vector<std::uint8_t>& column) {
    constexpr int kTile = SelectionTile::kSize;
    constexpr std::uint16_t kOne = SelectionMask::kOne;
    const QRect r = SelectionMask::tileRect(tx, ty).intersected(QRect(0, 0, region.width, region.height));
    SelectionTile values;  // outside the canvas stays 0, as in a tile the mask allocates
    std::array<std::uint8_t, kTile> near{};
    BuiltTile built;
    bool allOne = true;
    for (int y = r.top(); y <= r.bottom(); ++y) {
        const std::uint8_t* inside = &region.v[region.index(r.left(), y)];
        std::uint16_t* out = values.row(y - ty * kTile);
        const bool rowInside = std::all_of(inside, inside + r.width(), [](std::uint8_t v) { return v != 0; });
        if (!rowInside && antialias)
            nearTheArea(region, y, r.left(), r.width(), column, near.data());
        bool any = rowInside;
        for (int i = 0; i < r.width(); ++i) {
            out[i] = inside[i] ? kOne : antialias && near[std::size_t(i)] ? softEdge(region, r.left() + i, y) : 0;
            any = any || out[i] != 0;
            allOne = allOne && out[i] == kOne;
        }
        if (any && built.firstRow < 0)
            built.firstRow = y - ty * kTile;
    }
    if (built.firstRow < 0)
        return built;
    built.full = allOne;
    if (!built.full)
        built.own = std::make_shared<SelectionTile>(values);
    return built;
}

// Each tile is made on the workers, a row of tiles each, then stored on one thread in the order writing the mask a row at a time
// stored them: by row of tiles, then by the first row holding a value, then from the left. That keeps the order the mask's list
// walks its tiles in.
SelectionMask toSelection(const Mask& region, bool antialias) {
    SelectionMask mask(QSize(region.width, region.height));
    const int tilesX = mask.tilesX();
    std::vector<BuiltTile> built(std::size_t(tilesX) * std::size_t(mask.tilesY()));
    parallelFor(mask.tilesY(), [&](int ty) {
        std::vector<std::uint8_t> column(std::size_t(SelectionTile::kSize) + 2);
        for (int tx = 0; tx < tilesX; ++tx)
            built[std::size_t(ty) * std::size_t(tilesX) + std::size_t(tx)] = buildTile(region, antialias, tx, ty, column);
    });
    std::vector<int> order;
    for (int ty = 0; ty < mask.tilesY(); ++ty) {
        BuiltTile* row = &built[std::size_t(ty) * std::size_t(tilesX)];
        order.clear();
        for (int tx = 0; tx < tilesX; ++tx)
            if (row[tx].firstRow >= 0)
                order.push_back(tx);
        std::ranges::stable_sort(order, [&](int a, int b) { return row[a].firstRow < row[b].firstRow; });
        for (const int tx : order) {
            if (row[tx].full)
                mask.setUniform(tx, ty, SelectionMask::kOne);
            else
                mask.setTile(tx, ty, std::move(row[tx].own));
        }
    }
    return mask;
}

Mask findArea(const Grid<Pixel>& px, const QPoint& seed, const WandOptions& o) {
    bool everyPixel = false;
    Mask allowed = joinable(px, seed, o, everyPixel);
    if (o.mode == WandMode::AllSimilar)
        return allowed;
    // Where every pixel may join, the flood would reach them all.
    Mask region = o.gapTolerance > 0 ? fillClosingGaps(allowed, seed, o.gapTolerance, o.eightConnected)
                  : everyPixel       ? std::move(allowed)
                                     : floodFrom(allowed, seed, o.eightConnected);
    if (o.mode == WandMode::EnclosedTransparent)
        reachUnderLines(region, px, o.transparencyRange);
    return region;
}

}

SelectionMask magicWand(const TiledImage& source, const QPoint& seed, const WandOptions& options) {
    if (!source.rect().contains(seed))
        return SelectionMask(source.size());
    const Grid<Pixel> px = readPixels(source);
    return toSelection(findArea(px, seed, options), options.antialias);
}

}
