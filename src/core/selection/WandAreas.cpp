#include "core/selection/WandAreas.h"

#include "core/util/ParallelFor.h"

#include <algorithm>
#include <array>
#include <numeric>
#include <span>
#include <unordered_map>
#include <utility>

namespace doodlebold::wand_areas {

namespace {

// Two areas are one when the opening between them is at least this share of the narrower one's width: a bend, not a gap. Squared, as
// the widths compared are: (3/4)².
constexpr int kBendNumerator = 9;
constexpr int kBendDenominator = 16;
constexpr int kColumnStrip = 256;  // columns a worker takes at a time down the canvas, so the pass reads whole cache lines
constexpr int kDistanceRows = 16;  // rows a worker takes at a time across it
constexpr std::size_t kStopEvery = 1 << 16;  // pixels between two looks at `stop` in the passes on one thread
constexpr int kMostCap = kMostGap + 1;
static_assert(kMostCap * kMostCap * 2 <= INT16_MAX, "acrossRows adds two squares in 16 bits");

using Links = std::vector<std::int32_t>;  // each item's parent; a root is its own

int rootOf(Links& links, int i) {
    while (links[std::size_t(i)] != i) {
        links[std::size_t(i)] = links[std::size_t(links[std::size_t(i)])];
        i = links[std::size_t(i)];
    }
    return i;
}

// The lower number stays the root, so a root doesn't depend on the order of joining.
void join(Links& links, int a, int b) {
    a = rootOf(links, a);
    b = rootOf(links, b);
    links[std::size_t(std::max(a, b))] = std::min(a, b);
}

Links unjoined(std::size_t n) {
    Links links(n);
    std::iota(links.begin(), links.end(), 0);
    return links;
}

// ---- Distance ----

// Down each column and back up it: how far the nearest line in the column is, px, up to `cap`. The canvas's edge is no line.
PixelGrid<std::uint8_t> alongColumns(const LineMap& lines, int cap, int limit) {
    const int width = lines.width(), height = lines.height();
    const auto most = std::uint8_t(limit);  // as wide as the pixels, for vector code
    PixelGrid<std::uint8_t> out(width, height);
    parallelForGivingWay((width + kColumnStrip - 1) / kColumnStrip, [&](int strip) {
        const int x0 = strip * kColumnStrip, n = std::min(kColumnStrip, width - x0);
        std::array<std::uint8_t, kColumnStrip> now;
        now.fill(std::uint8_t(cap));
        for (int y = 0; y < height; ++y) {
            const std::uint8_t* line = lines.row(y) + x0;
            std::uint8_t* to = out.row(y) + x0;
            for (int i = 0; i < n; ++i) {
                const auto next = std::uint8_t(std::min(now[std::size_t(i)] + 1, cap));
                now[std::size_t(i)] = line[i] > most ? std::uint8_t(0) : next;
                to[i] = now[std::size_t(i)];
            }
        }
        now.fill(std::uint8_t(cap));
        for (int y = height - 1; y >= 0; --y) {
            std::uint8_t* to = out.row(y) + x0;
            for (int i = 0; i < n; ++i) {
                const auto next = std::uint8_t(std::min(now[std::size_t(i)] + 1, cap));
                now[std::size_t(i)] = std::min(to[i], next);
                to[i] = now[std::size_t(i)];
            }
        }
    });
    return out;
}

// Then along each row, trying every offset up to the cap over the whole row at once, which compilers turn into vector code: the
// squared distance to the nearest line, exact up to cap², and cap² past it.
PixelGrid<std::uint16_t> acrossRows(const PixelGrid<std::uint8_t>& columns, int cap) {
    const int width = columns.width(), height = columns.height();
    PixelGrid<std::uint16_t> out(width, height);
    const auto far = std::int16_t(cap * cap);
    parallelForGivingWay((height + kDistanceRows - 1) / kDistanceRows, [&](int job) {
        std::vector<std::int16_t> padded(std::size_t(width + 2 * cap)), best(static_cast<std::size_t>(width));
        for (int y = job * kDistanceRows; y < std::min(height, (job + 1) * kDistanceRows); ++y) {
            const std::uint8_t* in = columns.row(y);
            std::ranges::fill(padded, far);
            std::int16_t* squares = padded.data() + cap;
            for (int x = 0; x < width; ++x)
                squares[x] = std::int16_t(in[x] * in[x]);
            std::copy_n(squares, width, best.data());
            std::int16_t* least = best.data();
            for (int dx = 1; dx < cap; ++dx) {
                const auto step = std::int16_t(dx * dx);
                const std::int16_t *left = squares - dx, *right = squares + dx;
                for (int x = 0; x < width; ++x) {
                    const auto here = std::int16_t(std::min(left[x], right[x]) + step);
                    least[x] = std::min(least[x], here);
                }
            }
            std::uint16_t* to = out.row(y);
            for (int x = 0; x < width; ++x)
                to[x] = std::uint16_t(least[x]);
        }
    });
    return out;
}

// ---- Rooms ----

struct Run {
    int first, end;  // columns
    int widest2;
};
// The runs of roomy pixels in one band of rows, and where each row's begin.
struct BandRuns {
    std::vector<Run> runs;
    std::vector<int> rowStart;  // one more than the band's rows
};

BandRuns runsOf(WandAreas& areas, int band) {
    BandRuns out;
    const int width = areas.width();
    for (int y = band * kBandRows; y < std::min(areas.height(), (band + 1) * kBandRows); ++y) {
        out.rowStart.push_back(int(out.runs.size()));
        const std::uint16_t* d = areas.distance2.row(y);
        std::int32_t* area = areas.area.row(y);
        for (int x = 0; x < width;) {
            if (d[x] < areas.clear2) {
                area[x++] = WandAreas::kNone;
                continue;
            }
            Run run{x, x, 0};
            for (; x < width && d[x] >= areas.clear2; ++x)
                run.widest2 = std::max<int>(run.widest2, d[x]);
            run.end = x;
            out.runs.push_back(run);
        }
    }
    out.rowStart.push_back(int(out.runs.size()));
    return out;
}

// Joins the runs of one row to those of the next that they touch. The first run of each has the number given.
void joinRows(Links& links, std::span<const Run> above, int firstAbove, std::span<const Run> below, int firstBelow) {
    for (std::size_t i = 0, j = 0; i < above.size() && j < below.size();) {
        if (above[i].first < below[j].end && below[j].first < above[i].end)
            join(links, firstAbove + int(i), firstBelow + int(j));
        if (above[i].end < below[j].end)
            ++i;
        else
            ++j;
    }
}

std::span<const Run> rowOf(const BandRuns& band, std::size_t row) {
    return std::span(band.runs).subspan(std::size_t(band.rowStart[row]), std::size_t(band.rowStart[row + 1] - band.rowStart[row]));
}

// The number of each band's first run, and how many there are.
std::vector<int> numbered(const std::vector<BandRuns>& all) {
    std::vector<int> firstRun(1, 0);
    for (const BandRuns& band : all)
        firstRun.push_back(firstRun.back() + int(band.runs.size()));
    return firstRun;
}

// The runs that touch, joined: a band's on a worker each, then the bands on one.
Links joinedRuns(const std::vector<BandRuns>& all, const std::vector<int>& firstRun) {
    Links links = unjoined(std::size_t(firstRun.back()));
    parallelForGivingWay(int(all.size()), [&](int b) {
        const BandRuns& band = all[std::size_t(b)];
        const int first = firstRun[std::size_t(b)];
        for (std::size_t row = 0; row + 2 < band.rowStart.size(); ++row)
            joinRows(links, rowOf(band, row), first + band.rowStart[row], rowOf(band, row + 1), first + band.rowStart[row + 1]);
    });
    for (std::size_t b = 0; b + 1 < all.size(); ++b) {
        const std::size_t last = all[b].rowStart.size() - 2;
        joinRows(links, rowOf(all[b], last), firstRun[b] + all[b].rowStart[last], rowOf(all[b + 1], 0), firstRun[b + 1]);
    }
    return links;
}

// The connected parts of the pixels clear of any gap: each is an area, numbered in the canvas's order.
void labelRooms(WandAreas& areas) {
    const int bands = bandsOf(areas.height());
    std::vector<BandRuns> all(static_cast<std::size_t>(bands));
    parallelForGivingWay(bands, [&](int b) { all[std::size_t(b)] = runsOf(areas, b); });
    const std::vector<int> firstRun = numbered(all);
    Links links = joinedRuns(all, firstRun);

    std::vector<std::int32_t> number(links.size());
    std::vector<std::int64_t> pixels;  // by area
    for (std::size_t i = 0; i < links.size(); ++i) {
        const int root = rootOf(links, int(i));
        if (root == int(i)) {
            number[i] = areas.count();
            areas.widest2.push_back(0);
            pixels.push_back(0);
        } else {
            number[i] = number[std::size_t(root)];
        }
    }
    for (std::size_t b = 0; b < all.size(); ++b)
        for (std::size_t i = 0; i < all[b].runs.size(); ++i) {
            const Run& run = all[b].runs[i];
            const auto area = std::size_t(number[std::size_t(firstRun[b]) + i]);
            pixels[area] += run.end - run.first;
            areas.widest2[area] = std::max(areas.widest2[area], run.widest2);
        }
    parallelForGivingWay(bands, [&](int b) {
        const BandRuns& band = all[std::size_t(b)];
        for (std::size_t row = 0; row + 1 < band.rowStart.size(); ++row) {
            std::int32_t* area = areas.area.row(b * kBandRows + int(row));
            for (int i = band.rowStart[row]; i < band.rowStart[row + 1]; ++i) {
                const Run& run = band.runs[std::size_t(i)];
                std::fill(area + run.first, area + run.end, number[std::size_t(firstRun[std::size_t(b)] + i)]);
            }
        }
    });
    // One no larger than a square of the gap is only a wide spot in a narrow place.
    for (const std::int64_t n : pixels)
        areas.room.push_back(n > std::int64_t(areas.gap) * areas.gap ? 1 : 0);
}

// ---- Narrow places ----

// The pixels off the lines but not clear of any gap, by their distance: those of distance2 `l` from start[l] to start[l + 1], each
// in the canvas's order.
struct ByDistance {
    std::vector<std::uint32_t> pixels;
    std::vector<std::size_t> start;
};

ByDistance narrowPixels(const WandAreas& areas) {
    const auto levels = std::size_t(areas.clear2);
    const int bands = bandsOf(areas.height());
    const auto forNarrow = [&](int band, const auto& visit) {
        for (int y = band * kBandRows; y < std::min(areas.height(), (band + 1) * kBandRows); ++y) {
            const std::uint16_t* d = areas.distance2.row(y);
            for (int x = 0; x < areas.width(); ++x)
                if (d[x] > 0 && d[x] < areas.clear2)
                    visit(d[x], std::uint32_t(std::size_t(y) * std::size_t(areas.width()) + std::size_t(x)));
        }
    };
    std::vector<std::vector<std::size_t>> at(std::size_t(bands), std::vector<std::size_t>(levels, 0));
    parallelForGivingWay(bands, [&](int b) { forNarrow(b, [&](int level, std::uint32_t) { ++at[std::size_t(b)][std::size_t(level)]; }); });
    ByDistance out;
    std::size_t total = 0;
    for (std::size_t level = 0; level < levels; ++level) {
        out.start.push_back(total);
        for (auto& band : at)
            total += std::exchange(band[level], total);
    }
    out.start.push_back(total);
    out.pixels.resize(total);
    parallelForGivingWay(
        bands, [&](int b) { forNarrow(b, [&](int level, std::uint32_t i) { out.pixels[at[std::size_t(b)][std::size_t(level)]++] = i; }); });
    return out;
}

// `visit` for each of the four neighbours of pixel `i` on the canvas: above, left, right, below.
template <typename Visit> void forNeighbours(const WandAreas& areas, std::uint32_t i, const Visit& visit) {
    const auto width = std::uint32_t(areas.width());
    const std::uint32_t x = i % width;
    if (i >= width)
        visit(i - width);
    if (x > 0)
        visit(i - 1);
    if (x + 1 < width)
        visit(i + 1);
    if (std::size_t(i) + width < areas.area.size())
        visit(i + width);
}

// The narrow pixels are taken from the farthest from a line to the nearest: each joins the area beside it, and one with none beside
// it starts an area of its own, narrower than the gap. So an area reaches into its corners, and two meet in the middle of the gap
// between them. (A watershed of the distance, flooded level by level: Vincent and Soille 1991.) False once stopped.
bool labelNarrow(WandAreas& areas, const std::atomic<bool>& stop) {
    const ByDistance narrow = narrowPixels(areas);
    PixelGrid<std::int32_t>& area = areas.area;
    std::vector<std::uint32_t> queue;
    std::vector<std::pair<std::uint32_t, std::int32_t>> beside;
    const auto take = [&](std::uint32_t i, std::int32_t to) {
        area[i] = to;
        queue.push_back(i);
    };
    const auto spread = [&](int level) {
        for (std::size_t head = 0; head < queue.size();) {  // it grows as it is read
            const std::uint32_t i = queue[head++];
            forNeighbours(areas, i, [&](std::uint32_t j) {
                if (area[j] < 0 && areas.distance2[j] == level)
                    take(j, area[i]);
            });
        }
        queue.clear();
    };
    std::size_t looked = 0;
    for (int level = areas.clear2 - 1; level > 0; --level) {
        const std::span here =
            std::span(narrow.pixels)
                .subspan(narrow.start[std::size_t(level)], narrow.start[std::size_t(level) + 1] - narrow.start[std::size_t(level)]);
        looked += here.size();
        if (looked >= kStopEvery) {
            looked = 0;
            if (stop)
                return false;
        }
        // All of a level look before any joins, so the order within it doesn't matter: the neighbour farthest from a line.
        beside.clear();
        for (const std::uint32_t i : here) {
            std::int32_t to = WandAreas::kNone;
            int farthest = -1;
            forNeighbours(areas, i, [&](std::uint32_t j) {
                if (area[j] >= 0 && int(areas.distance2[j]) > farthest) {
                    to = area[j];
                    farthest = areas.distance2[j];
                }
            });
            if (to >= 0)
                beside.emplace_back(i, to);
        }
        for (const auto& [i, to] : beside)
            take(i, to);
        spread(level);
        for (const std::uint32_t i : here) {
            if (area[i] >= 0)
                continue;
            areas.widest2.push_back(level);
            areas.room.push_back(0);
            take(i, areas.count() - 1);
            spread(level);
        }
    }
    return true;
}

// ---- Openings, and joining areas ----

using Pairs = std::unordered_map<std::uint64_t, int>;

std::uint64_t pairOf(int a, int b) {
    return (std::uint64_t(std::uint32_t(std::min(a, b))) << 32) | std::uint32_t(std::max(a, b));
}

std::vector<Opening> widestFirst(const Pairs& widest) {
    std::vector<Opening> out;
    out.reserve(widest.size());
    for (const auto& [pair, width2] : widest)
        out.push_back({int(pair >> 32), int(std::uint32_t(pair)), width2});
    std::ranges::sort(out, [](const Opening& p, const Opening& q) {
        return p.width2 != q.width2 ? p.width2 > q.width2 : p.a != q.a ? p.a < q.a : p.b < q.b;
    });
    return out;
}

void keepWidest(Pairs& pairs, std::uint64_t pair, int width2) {
    int& widest = pairs[pair];
    widest = std::max(widest, width2);
}

// `visit` for each pixel of a band and its right and lower neighbour, on the canvas.
template <typename Visit> void forTouching(const WandAreas& areas, int band, const Visit& visit) {
    const auto width = std::size_t(areas.width());
    for (int y = band * kBandRows; y < std::min(areas.height(), (band + 1) * kBandRows); ++y) {
        const std::size_t row = std::size_t(y) * width;
        for (std::size_t i = row; i < row + width; ++i) {
            if (i + 1 < row + width)
                visit(i, i + 1);
            if (y + 1 < areas.height())
                visit(i, i + width);
        }
    }
}

void findOpenings(WandAreas& areas) {
    std::vector<Pairs> found(std::size_t(bandsOf(areas.height())));
    parallelForGivingWay(int(found.size()), [&](int b) {
        forTouching(areas, b, [&](std::size_t i, std::size_t j) {
            const int a = areas.area[i], c = areas.area[j];
            if (a != c && areas.distance2[i] > 0 && areas.distance2[j] > 0)
                keepWidest(found[std::size_t(b)], pairOf(a, c), std::min(areas.distance2[i], areas.distance2[j]));
        });
    });
    Pairs all;
    for (const Pairs& band : found)
        for (const auto& [pair, width2] : band)
            keepWidest(all, pair, width2);
    areas.openings = widestFirst(all);
}

// The narrower of two areas, a room counting as wider than what isn't one.
int narrowerOf(const WandAreas& areas, int a, int b) {
    const auto rank = [&](int i) { return std::pair(areas.room[std::size_t(i)], areas.widest2[std::size_t(i)]); };
    return rank(a) < rank(b) ? a : b;
}

// Areas not parted by a gap become one: a narrow end belongs to the room it opens into. The widest openings first; two rooms stay two.
void joinBends(WandAreas& areas) {
    Links links = unjoined(std::size_t(areas.count()));
    for (const Opening& opening : areas.openings) {
        const int a = rootOf(links, opening.a), b = rootOf(links, opening.b);
        if (a == b || (areas.room[std::size_t(a)] && areas.room[std::size_t(b)]))
            continue;
        const int narrower2 = areas.widest2[std::size_t(narrowerOf(areas, a, b))];
        if (std::int64_t(opening.width2) * kBendDenominator < std::int64_t(narrower2) * kBendNumerator)
            continue;
        const auto kept = std::size_t(std::min(a, b)), gone = std::size_t(std::max(a, b));
        join(links, a, b);
        areas.room[kept] |= areas.room[gone];
        areas.widest2[kept] = std::max(areas.widest2[kept], areas.widest2[gone]);
    }
    // Numbered again without the ones gone.
    std::vector<std::int32_t> number(links.size());
    int left = 0;
    for (std::size_t i = 0; i < links.size(); ++i) {
        const auto root = std::size_t(rootOf(links, int(i)));
        if (root != i) {
            number[i] = number[root];
            continue;
        }
        const auto to = std::size_t(left);
        areas.widest2[to] = areas.widest2[i];
        areas.room[to] = areas.room[i];
        number[i] = left++;
    }
    areas.widest2.resize(std::size_t(left));
    areas.room.resize(std::size_t(left));
    Pairs widest;
    for (const Opening& opening : areas.openings)
        if (const int a = number[std::size_t(opening.a)], b = number[std::size_t(opening.b)]; a != b)
            keepWidest(widest, pairOf(a, b), opening.width2);
    areas.openings = widestFirst(widest);
    parallelForGivingWay(bandsOf(areas.height()), [&](int b) {
        for (int y = b * kBandRows; y < std::min(areas.height(), (b + 1) * kBandRows); ++y) {
            std::int32_t* area = areas.area.row(y);
            for (int x = 0; x < areas.width(); ++x)
                if (area[x] >= 0)
                    area[x] = number[std::size_t(area[x])];
        }
    });
}

}

PixelGrid<std::uint16_t> distanceToLines(const LineMap& lines, int cap, int limit) {
    return acrossRows(alongColumns(lines, cap, limit), cap);
}

std::unique_ptr<WandAreas> partAreas(const LineMap& lines, int gap, int limit, const std::atomic<bool>& stop) {
    auto areas = std::make_unique<WandAreas>();
    areas->gap = std::clamp(gap, 0, kMostGap);
    // More than half of a gap and one pixel from every line: 4 · distance² > (gap + 1)².
    areas->clear2 = (areas->gap + 1) * (areas->gap + 1) / 4 + 1;
    // Measured as far as is asked about: clear of a gap, and how wide what a gap opens into is (joinBends).
    const int cap = areas->gap + 1;
    const PixelGrid<std::uint8_t> columns = alongColumns(lines, cap, limit);
    if (stop)
        return nullptr;
    areas->distance2 = acrossRows(columns, cap);
    if (stop)
        return nullptr;
    areas->area = PixelGrid<std::int32_t>(lines.width(), lines.height());
    labelRooms(*areas);
    if (stop || !labelNarrow(*areas, stop))
        return nullptr;
    findOpenings(*areas);
    joinBends(*areas);
    return areas;
}

void joinedTo(const LineMap& lines, int limit, std::size_t pixel, std::uint8_t* out) {
    constexpr std::uint8_t kLine = 0, kJoined = 1, kApart = 2;
    const int width = lines.width(), height = lines.height();
    std::vector<BandRuns> all(std::size_t(bandsOf(height)));
    const auto forBandRows = [&](int band, const auto& visit) {
        for (int y = band * kBandRows; y < std::min(height, (band + 1) * kBandRows); ++y)
            visit(y);
    };
    parallelForGivingWay(int(all.size()), [&](int b) {
        BandRuns& band = all[std::size_t(b)];
        forBandRows(b, [&](int y) {
            band.rowStart.push_back(int(band.runs.size()));
            const std::uint8_t* line = lines.row(y);
            const auto open = [&](std::uint8_t solid) { return solid <= limit; };
            for (const std::uint8_t *at = line, *end = line + width; (at = std::find_if(at, end, open)) != end;) {
                const std::uint8_t* past = std::find_if_not(at, end, open);
                band.runs.push_back({int(at - line), int(past - line), 0});
                at = past;
            }
        });
        band.rowStart.push_back(int(band.runs.size()));
    });
    const std::vector<int> firstRun = numbered(all);
    Links links = joinedRuns(all, firstRun);

    const int column = int(pixel % std::size_t(width)), row = int(pixel / std::size_t(width));
    int wanted = WandAreas::kNone;
    const BandRuns& its = all[std::size_t(row / kBandRows)];
    for (int i = its.rowStart[std::size_t(row % kBandRows)]; i < its.rowStart[std::size_t(row % kBandRows) + 1]; ++i)
        if (its.runs[std::size_t(i)].first <= column && column < its.runs[std::size_t(i)].end)
            wanted = rootOf(links, firstRun[std::size_t(row / kBandRows)] + i);
    std::vector<std::uint8_t> marks(links.size());  // found on one thread: rootOf shortens the links it follows
    for (std::size_t i = 0; i < links.size(); ++i)
        marks[i] = rootOf(links, int(i)) == wanted ? kJoined : kApart;
    parallelForGivingWay(int(all.size()), [&](int b) {
        const BandRuns& band = all[std::size_t(b)];
        forBandRows(b, [&](int y) {
            std::uint8_t* to = out + std::size_t(y) * std::size_t(width);
            std::fill_n(to, width, kLine);
            for (int i = band.rowStart[std::size_t(y % kBandRows)]; i < band.rowStart[std::size_t(y % kBandRows) + 1]; ++i)
                std::fill(to + band.runs[std::size_t(i)].first, to + band.runs[std::size_t(i)].end,
                          marks[std::size_t(firstRun[std::size_t(b)] + i)]);
        });
    });
}

std::vector<std::uint8_t> withItsPockets(const WandAreas& areas, std::int32_t area) {
    constexpr std::int32_t kSeveral = -2;  // beside WandAreas::kNone: a group of specks between two areas or more
    const auto count = std::size_t(areas.count());
    const auto speck = [&](std::int32_t i) { return areas.widest2[std::size_t(i)] <= kSpeckReach * kSpeckReach; };
    Links links = unjoined(count);
    for (const Opening& opening : areas.openings)
        if (speck(opening.a) && speck(opening.b))
            join(links, opening.a, opening.b);
    std::vector<std::int32_t> opensInto(count, WandAreas::kNone);  // by group of specks
    for (const Opening& opening : areas.openings) {
        if (speck(opening.a) == speck(opening.b))
            continue;
        const std::int32_t wide = speck(opening.a) ? opening.b : opening.a;
        std::int32_t& into = opensInto[std::size_t(rootOf(links, speck(opening.a) ? opening.a : opening.b))];
        into = into == WandAreas::kNone || into == wide ? wide : kSeveral;
    }
    const auto owner = [&](std::int32_t i) {
        const std::int32_t into = speck(i) ? opensInto[std::size_t(rootOf(links, i))] : WandAreas::kNone;
        return into >= 0 ? into : i;
    };
    const std::int32_t wanted = owner(area);
    std::vector<std::uint8_t> out(count);
    for (std::size_t i = 0; i < count; ++i)
        out[i] = owner(std::int32_t(i)) == wanted ? 1 : 0;
    return out;
}

}
