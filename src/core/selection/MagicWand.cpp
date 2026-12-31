#include "core/selection/MagicWand.h"

#include "core/io/FileLimits.h"
#include "core/selection/WandAreas.h"
#include "core/util/ParallelFor.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <memory>
#include <utility>
#include <vector>

namespace doodlebold::selection {

namespace {

using wand_areas::LineMap;

// The named values are explained in docs/brush-engine/magic-wand.md.
constexpr int kSolid = 252;     // of 255: a pixel this solid is never reached into
constexpr int kWidestLine = 48;  // px: anything wider is a shape, reached into only up its soft edge
constexpr int kLevelSteps = 1;  // px in a row the reach may go on in a shape without the shape getting more solid
constexpr int kSolidities = 256;  // values a pixel's solidity can have
// Whole-canvas passes over rows hand the workers this many rows at a time: enough that a job outlasts the hand-out.
constexpr int kRowsAJob = 16;
constexpr std::size_t kStopEvery = 1 << 16;  // pixels between two looks at `stop` in the passes on one thread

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

// `work` for each run of kRowsAJob rows of `height`, on the workers: its first row and the one after its last.
template <typename Work> void forRows(int height, const Work& work) {
    parallelFor((height + kRowsAJob - 1) / kRowsAJob, [&](int job) { work(job * kRowsAJob, std::min(height, (job + 1) * kRowsAJob)); });
}

// What a search looks at: how far each pixel is from joining the area, and how far it may be. In Enclosed Transparent Area that is
// how solid it is, else how far its colour is from the clicked one's.
struct Search {
    LineMap away;
    int limit = 0;
    bool everyPixel = false;  // whether all of them may join

    std::size_t index(const QPoint& p) const { return std::size_t(p.y()) * std::size_t(away.width()) + std::size_t(p.x()); }
    bool open(std::size_t i) const { return away[i] <= limit; }
};

Search measured(const Grid<Pixel>& px, const QPoint& seed, const WandOptions& o) {
    const bool enclosed = o.mode == WandMode::EnclosedTransparent;
    Search out{LineMap(px.width, px.height), std::clamp(enclosed ? o.transparencyRange : o.colourThreshold, 0, 255)};
    const Pixel clicked = px.at(seed.x(), seed.y());
    std::atomic<bool> every = true;
    forRows(px.height, [&](int first, int end) {
        bool all = true;
        for (std::size_t i = px.index(0, first); i < px.index(0, end); ++i) {
            out.away[i] = std::uint8_t(enclosed ? px.v[i][3] : difference(px.v[i], clicked));
            all = all && out.open(i);
        }
        if (!all)
            every = false;
    });
    out.everyPixel = every;
    return out;
}

// Every pixel that may join, joined to the clicked one or not.
Mask openPixels(const Search& search) {
    Mask out(search.away.width(), search.away.height(), Unset{});
    forRows(out.height, [&](int first, int end) {
        for (std::size_t i = out.index(0, first); i < out.index(0, end); ++i)
            out.v[i] = search.open(i) ? 1 : 0;
    });
    return out;
}

// The part of `allowed` around the seed that is joined to it, by corners too, a row's run at a time.
Mask floodFrom(const Mask& allowed, const QPoint& seed) {
    Mask region(allowed.width, allowed.height);
    if (!allowed.at(seed.x(), seed.y()))
        return region;
    constexpr int reach = 1;  // diagonal neighbours: look one pixel further along the rows above and below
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

// Whose each pixel is, while the areas reach under the lines: the clicked area's, another's, or a line's that none has reached. The
// first three as wand_areas::joinedTo gives them.
enum Side : std::uint8_t {
    kLine = 0,
    kClicked = 1,  // the value of a mask's inside, so that the sides become the mask
    kOther = 2,
    kShape = 3,  // as kLine, within a shape wider than a line
};

template <typename IsClicked> Mask sidesOf(const Search& search, const IsClicked& isClicked) {
    Mask out(search.away.width(), search.away.height(), Unset{});
    forRows(out.height, [&](int first, int end) {
        for (std::size_t i = out.index(0, first); i < out.index(0, end); ++i)
            out.v[i] = isClicked(i) ? kClicked : search.open(i) ? kOther : kLine;
    });
    return out;
}

// The rectangle round everything `holds(x, y)` in rows of `height`, `width` long; found on the workers.
template <typename Holds> QRect boundsOf(int width, int height, const Holds& holds) {
    std::vector<QRect> found(static_cast<std::size_t>((height + kRowsAJob - 1) / kRowsAJob));
    forRows(height, [&](int first, int end) {
        QRect& bounds = found[std::size_t(first / kRowsAJob)];
        for (int y = first; y < end; ++y) {
            int left = 0, right = width - 1;
            while (left < width && !holds(left, y))
                ++left;
            while (right > left && !holds(right, y))
                --right;
            if (left < width)
                bounds |= QRect(QPoint(left, y), QPoint(right, y));
        }
    });
    QRect all;
    for (const QRect& bounds : found)
        all |= bounds;
    return all;
}

// Marks what is wider than a line: every disc kWidestLine across that fits within the lines (their morphological opening), and as far past
// it as a square's corner is. Seen in squares of kShapeBlock pixels, as the whole canvas's pixels took as long as the rest of a click.
constexpr int kShapeBlock = 4;
constexpr int kShapeRadius = kWidestLine / 2 / kShapeBlock;  // in squares, as every distance here
constexpr int kCorner2 = 2 * kShapeRadius * kShapeRadius;    // squared: from the middle of the last disc in a square's corner to its tip
constexpr int kCornerCap = 2 * kShapeRadius;                 // how far that is measured: past the tip
static_assert(kCornerCap * kCornerCap > kCorner2);

void markShapes(Mask& sides, const Search& search, const QRect& within) {
    constexpr int kUnmarked = 0;  // a map's squares over it are what the distance is measured to
    const QRect read = within.adjusted(-kWidestLine, -kWidestLine, kWidestLine, kWidestLine) & QRect(0, 0, sides.width, sides.height);
    const auto squares = [](int pixels) { return (pixels + kShapeBlock - 1) / kShapeBlock; };
    const int across = squares(sides.width), down = squares(sides.height);
    LineMap marks(across, down);
    const auto forSquares = [&](const auto& visit) {
        parallelFor(read.bottom() / kShapeBlock - read.top() / kShapeBlock + 1, [&](int job) {
            const int by = read.top() / kShapeBlock + job;
            for (int bx = read.left() / kShapeBlock; bx <= read.right() / kShapeBlock; ++bx)
                visit(bx, by);
        });
    };
    // `visit(first, end)` for each row of a square's pixels, until one says false.
    const auto forItsRows = [&](int bx, int by, const auto& visit) {
        const int left = bx * kShapeBlock, end = std::min(sides.width, left + kShapeBlock);
        for (int y = by * kShapeBlock; y < std::min(sides.height, (by + 1) * kShapeBlock); ++y)
            if (!visit(sides.index(left, y), sides.index(end, y)))
                return false;
        return true;
    };
    std::fill_n(marks.row(0), std::size_t(across) * std::size_t(down), std::uint8_t(1));
    forSquares([&](int bx, int by) {
        const bool line = forItsRows(bx, by, [&](std::size_t i, std::size_t end) {
            while (i < end && !search.open(i))
                ++i;
            return i == end;
        });
        marks.row(by)[bx] = line ? 0 : 1;
    });
    const auto toOpen = wand_areas::distanceToLines(marks, kShapeRadius, kUnmarked);
    std::atomic<bool> any = false;
    parallelFor(down, [&](int by) {
        bool here = false;
        for (int bx = 0; bx < across; ++bx) {
            marks.row(by)[bx] = toOpen.row(by)[bx] >= kShapeRadius * kShapeRadius ? 1 : 0;
            here = here || marks.row(by)[bx];
        }
        if (here)
            any = true;
    });
    if (!any)
        return;
    const auto toMiddle = wand_areas::distanceToLines(marks, kCornerCap, kUnmarked);
    forSquares([&](int bx, int by) {
        if (toMiddle.row(by)[bx] <= kCorner2)
            forItsRows(bx, by, [&](std::size_t i, std::size_t end) {
                std::replace(sides.v.data() + i, sides.v.data() + end, std::uint8_t(kLine), std::uint8_t(kShape));
                return true;
            });
    });
}

struct Reached {
    std::uint16_t x, y;
    std::uint8_t side;
    std::uint8_t level;  // steps in a row without the line getting more solid
};
static_assert(kMaxCanvasSide <= UINT16_MAX);

bool unreached(std::uint8_t side) {
    return side == kLine || side == kShape;
}

// The lines' outermost pixels, each beside an area, in the canvas's order.
std::vector<Reached> outermost(const Mask& sides, const LineMap& solid, const QRect& within) {
    std::vector<std::vector<Reached>> found(static_cast<std::size_t>((within.height() + kRowsAJob - 1) / kRowsAJob));
    forRows(within.height(), [&](int first, int end) {
        for (int y = within.top() + first; y < within.top() + end; ++y)
            for (int x = within.left(); x <= within.right(); ++x) {
                if (!unreached(sides.at(x, y)) || solid.row(y)[x] >= kSolid)
                    continue;
                for (const QPoint n : {QPoint(x, y - 1), QPoint(x - 1, y), QPoint(x + 1, y), QPoint(x, y + 1)})
                    if (within.contains(n) && !unreached(sides.at(n.x(), n.y()))) {
                        found[std::size_t(first / kRowsAJob)].push_back({std::uint16_t(x), std::uint16_t(y), sides.at(n.x(), n.y()), 0});
                        break;
                    }
            }
    });
    std::vector<Reached> out;
    for (const std::vector<Reached>& part : found)
        out.insert(out.end(), part.begin(), part.end());
    return out;
}

// The clicked area and every other reach under the lines at once, the least solid pixels first, so they meet on a line's darkest part
// and none goes round a line's end to its other side (a watershed: Vincent and Soille 1991). In a shape wider than a line they only
// climb its soft edge, so no ring is left inside it.
void reachUnderLines(Mask& sides, const LineMap& solid, const QRect& within, const std::atomic<bool>& stop) {
    std::vector<std::vector<Reached>> bySolidity(static_cast<std::size_t>(kSolidities));
    for (const Reached& at : outermost(sides, solid, within)) {
        sides.at(at.x, at.y) = at.side;
        bySolidity[solid.row(at.y)[at.x]].push_back(at);
    }
    std::size_t looked = 0;
    for (std::size_t solidity = 0; solidity < std::size_t(kSolid); ++solidity)
        for (std::size_t k = 0; k < bySolidity[solidity].size(); ++k) {  // it grows as it is read
            if (++looked % kStopEvery == 0 && stop)
                return;
            const Reached at = bySolidity[solidity][k];
            const int from = solid.row(at.y)[at.x];
            const auto step = [&](int x, int y) {
                std::uint8_t& side = sides.at(x, y);
                const int to = solid.row(y)[x];
                if (!unreached(side) || to >= kSolid)
                    return;
                const int level = to > from ? 0 : std::min(at.level + 1, kLevelSteps + 1);
                if (side == kShape && (to < from || level > kLevelSteps))
                    return;
                side = at.side;
                bySolidity[std::max(solidity, std::size_t(to))].push_back(
                    {std::uint16_t(x), std::uint16_t(y), at.side, std::uint8_t(level)});
            };
            if (at.y > within.top())
                step(at.x, at.y - 1);
            if (at.x > within.left())
                step(at.x - 1, at.y);
            if (at.x < within.right())
                step(at.x + 1, at.y);
            if (at.y < within.bottom())
                step(at.x, at.y + 1);
        }
}

// The clicked area's side of the lines as a mask.
void keepClicked(Mask& sides) {
    forRows(sides.height, [&](int first, int end) {
        for (std::size_t i = sides.index(0, first); i < sides.index(0, end); ++i)
            sides.v[i] = sides.v[i] == kClicked ? 1 : 0;
    });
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

// Whose each pixel is between the lines, with the gaps in them closed or not. The canvas's edge is no line: a gap beside it stays open.
Mask partedAt(const Search& search, const QPoint& seed, const WandOptions& o, const std::atomic<bool>& stop) {
    if (o.eightConnected && o.gapTolerance <= 0) {
        const Mask region = floodFrom(openPixels(search), seed);
        return sidesOf(search, [&](std::size_t i) { return region.v[i] != 0; });
    }
    if (o.gapTolerance <= 0) {
        Mask sides(search.away.width(), search.away.height(), Unset{});
        wand_areas::joinedTo(search.away, search.limit, search.index(seed), sides.v.data());
        return sides;
    }
    const auto areas = wand_areas::partAreas(search.away, o.gapTolerance, search.limit, stop);
    if (!areas)
        return Mask(search.away.width(), search.away.height());
    const std::vector<std::uint8_t> clicked = wand_areas::withItsPockets(*areas, areas->area[search.index(seed)]);
    return sidesOf(search, [&](std::size_t i) { return areas->area[i] >= 0 && clicked[std::size_t(areas->area[i])]; });
}

Mask findArea(const Search& search, const QPoint& seed, const WandOptions& o, const std::atomic<bool>& stop) {
    // Where every pixel may join, the search would reach them all.
    if (o.mode == WandMode::AllSimilar || search.everyPixel)
        return openPixels(search);
    if (!search.open(search.index(seed)))  // a click on a line
        return Mask(search.away.width(), search.away.height());
    Mask sides = partedAt(search, seed, o, stop);
    if (o.mode == WandMode::EnclosedTransparent && !stop) {
        // What the clicked area can reach, and all that could reach it first.
        const QRect within = boundsOf(sides.width, sides.height, [&](int x, int y) { return sides.at(x, y) == kClicked; })
                                 .adjusted(-kWidestLine, -kWidestLine, kWidestLine, kWidestLine) &
                             QRect(0, 0, sides.width, sides.height);
        markShapes(sides, search, within);
        reachUnderLines(sides, search.away, within, stop);
    }
    keepClicked(sides);
    return sides;
}
}

SelectionMask magicWand(const TiledImage& source, const QPoint& seed, const WandOptions& options) {
    const std::atomic<bool> never = false;
    return *magicWand(source, seed, options, never);
}

std::optional<SelectionMask> magicWand(const TiledImage& source, const QPoint& seed, const WandOptions& options,
                                       const std::atomic<bool>& stop) {
    if (!source.rect().contains(seed))
        return SelectionMask(source.size());
    const Search search = measured(readPixels(source), seed, options);
    if (stop)
        return std::nullopt;
    const Mask area = findArea(search, seed, options, stop);
    if (stop)
        return std::nullopt;
    return toSelection(area, options.antialias);
}
}
