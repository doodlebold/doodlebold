// What a Quick Shape shows while it changes. docs/brush-engine/shape-preview.md explains the named values.
#include "core/paint/ShapePreview.h"

#include "core/brush/BrushResources.h"
#include "core/selection/SelectionMask.h"
#include "core/stroke/PaperGrain.h"
#include "core/stroke/PressureCurve.h"
#include "core/stroke/RebuiltStroke.h"
#include "core/util/WorkerPool.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <unordered_map>

namespace doodlebold {

namespace {

// px past a round tip's own radius that its smoothed edge reaches.
constexpr double kEdgeRoom = 2.0;
// px a bent path's straight pieces may lie from it: further out, a brush wide for its curve shows a ragged edge.
constexpr double kFlatness = 0.05;
// A stroke's edges are worked out at this many places in the brush's radius along it, and never closer than kEdgeLeastStep px.
constexpr double kEdgeSteps = 16.0;
constexpr double kEdgeLeastStep = 1.0;
// How much of the brush's radius either way a drawn stroke's direction is taken over, so a trembling hand doesn't fan its look out.
constexpr double kSteadiedOver = 0.25;
// px inside its edge where a round tip's paint is whole; from there out the look is this paint, and the edge is worked out afresh.
constexpr double kInsideEdge = 1.0;
// px inside its radius that the middle of a round tip's smoothed edge lies, as the Pencil, Brush and Eraser lay it at every size from
// 6 to 200 px. Without it a 10 px line showed a third of a px too wide.
constexpr double kEdgeInset = 0.16;
// A coarse ribbon keeps at least this many texels in the brush's radius.
constexpr double kTexelsInRadius = 8.0;
// Texels, 4 bytes each: a ribbon that would have more is made coarser.
constexpr double kMostTexels = 16e6;
// The least share of a pixel that something must leave to be told from it: under this, noise would be blown up into paint.
constexpr float kTellable = 0.02f;
// How far apart two colours must be, as the square of their distance (each channel 0 to 1), to tell how much of one covers the other.
constexpr float kColoursApart = 0.01f;
// The cosine of the most two places' directions may differ by, for one's tip to count to the stroke's edge at the other: 60 degrees.
// Round a sharper corner the other side is a line of its own, whose paint lies across this one's another way once the angle changes.
constexpr double kSameWay = 0.5;
// How many tip radii along the path the other side of a sharp corner is looked for. At 1 a soft triangle kept stray marks by its corners.
constexpr int kCornerSeenTo = 4;
// Where a round tip's paint starts to thin and where it ends, in its radii, on each edge Shape from the softest, measured across straight
// strokes of the five tools at 40 and 200 px. Between, 3t² - 2t³ is within 0.06 of the softest.
struct SoftEdge {
    float wholeTo, reach;
};
constexpr std::array<SoftEdge, kEdgePresets> kSoftEdges{{{0.2f, 1.3f}, {0.6f, 1.12f}, {0.75f, 1.05f}, {0.87f, 1.02f}, {1.0f, 1.0f}}};

// The paper lets through less than this at a pixel: too little shows there to tell the paint from the paper.
constexpr float kPaperTellable = 0.25f;

double dot(const QPointF& a, const QPointF& b) {
    return a.x() * b.x() + a.y() * b.y();
}

double lengthOf(const QPointF& p) {
    return std::sqrt(dot(p, p));
}

QPointF acrossFrom(const QPointF& way) {
    return QPointF(-way.y(), way.x());
}

std::vector<double> lengthsAlong(const std::vector<InputSample>& path) {
    std::vector<double> along(path.size(), 0.0);
    for (std::size_t i = 1; i < path.size(); ++i)
        along[i] = along[i - 1] + lengthOf(path[i].pos - path[i - 1].pos);
    return along;
}

bool isRoundTip(const BrushSettings& settings) {
    return settings.form == BrushResourceLibrary::kSimpleCircle;
}

SoftEdge softEdgeOf(const BrushSettings& settings) {
    const bool soft = isRoundTip(settings) && settings.tool != ToolType::PixelArtPen;
    return kSoftEdges[soft ? std::size_t(settings.edge) : kSoftEdges.size() - 1];
}

// What a place on a stroke's path is painted with.
struct Spot {
    QPointF at, way;
    double radius = 0.0;  // px, to the end of a soft edge
    double density = 0.0, pressure = 1.0;
};

// `count` places on a path, `step` px apart from `first`, straight on past its ends.
std::vector<Spot> spotsAlong(const BrushSettings& brush, const std::vector<InputSample>& path, const std::vector<double>& along,
                             double first, double step, int count) {
    const auto pressureOf = [](const InputSample& s) { return sensesPressure(s.kind) ? s.pressure : 1.0; };
    const double most = brush.sizePx() / 2.0 * softEdgeOf(brush).reach;
    std::vector<Spot> spots(static_cast<std::size_t>(count));
    std::size_t i = 0;
    for (std::size_t k = 0; k < spots.size(); ++k) {
        const double u = first + double(k) * step, on = std::clamp(u, 0.0, along.back());
        while (i + 2 < path.size() && along[i + 1] < on)
            ++i;
        const double span = along[i + 1] - along[i], t = span > 0.0 ? std::clamp((on - along[i]) / span, 0.0, 1.0) : 0.0;
        const QPointF line = path[i + 1].pos - path[i].pos;
        Spot& spot = spots[k];
        spot.way = span > 0.0 ? line / span : QPointF(1.0, 0.0);
        spot.at = path[i].pos + line * t + spot.way * (u - on);
        spot.pressure = pressureOf(path[i]) + (pressureOf(path[i + 1]) - pressureOf(path[i])) * t;
        spot.radius = most * pressureShare(spot.pressure, brush.pressureSize, brush.minSize / 100.0, brush.sensitivitySize);
        spot.density = brush.density / 100.0 * brush.opacity / 255.0 *
                       pressureShare(spot.pressure, brush.pressureDensity, brush.minDensity / 100.0, brush.sensitivityDensity);
    }
    return spots;
}

// Each place's direction, taken over `over` places either way.
void steady(std::vector<Spot>& spots, int over) {
    const std::vector<Spot> given = spots;
    for (int k = 0; k < int(spots.size()); ++k) {
        const QPointF line =
            given[std::size_t(std::min(k + over, int(spots.size()) - 1))].at - given[std::size_t(std::max(k - over, 0))].at;
        if (const double size = lengthOf(line); size > 0.0)
            spots[std::size_t(k)].way = line / size;
    }
}

// How much of its paint a tip lays `out` of the way from the path to the stroke's edge.
float softShare(const SoftEdge& soft, float out) {
    const float radii = out * soft.reach;
    if (radii <= soft.wholeTo)
        return 1.0f;
    const float t = std::clamp((soft.reach - radii) / (soft.reach - soft.wholeTo), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// How far from its path the brush can lay anything, px.
double reachOf(const BrushSettings& settings) {
    const double radius = settings.sizePx() / 2.0;
    if (isRoundTip(settings))
        return radius * softEdgeOf(settings).reach + kEdgeRoom;
    // A picture's corners turn with the stroke, and Scattering moves each stamp by up to its share of the size.
    return radius * std::numbers::sqrt2 + settings.sizePx() * settings.shapeScattering / 100.0 + kEdgeRoom;
}

// Both edges of a stroke, px from its path: as far as the round tips near each place reach, not only the one there. On the inside of a
// bend, and where the width changes fast, they reach further than it.
class Edges {
public:
    struct Sides {
        float left = 0.0f, right = 0.0f;
        bool byCorner = false;  // a tip past a sharp corner lies over the place too
    };

    static double stepFor(const BrushSettings& brush) { return std::max(kEdgeLeastStep, brush.sizePx() / 2.0 / kEdgeSteps); }

    // `spots` are `step` px apart, the first `before` of them ahead of the path's start and as many past its end.
    Edges(const std::vector<Spot>& spots, double step, int before) : m_step(step), m_before(before), m_sides(spots.size()) {
        const int count = int(spots.size()) - 2 * before;
        double widest = 0.0;
        for (const Spot& spot : spots)
            widest = std::max(widest, spot.radius);
        const int near = int(std::ceil(widest / step));
        for (int c = 0; c < int(spots.size()); ++c) {
            const Spot& here = spots[std::size_t(c)];
            const QPointF side = acrossFrom(here.way);
            double low = 0.0, high = 0.0;
            bool byCorner = false;
            // Whether a tip past a sharp corner crosses the line straight across the path here.
            const auto liesOver = [&](int k) {
                if (k < 0 || k >= count)
                    return false;
                const Spot& tip = spots[std::size_t(k + before)];
                return dot(tip.way, here.way) < kSameWay && std::abs(dot(tip.at - here.at, here.way)) < tip.radius;
            };
            // Outward from the place's own tip, so what's joined to it grows from it.
            const auto join = [&](int k) {
                if (k < 0 || k >= count)
                    return;
                if (liesOver(k)) {
                    byCorner = true;
                    return;
                }
                const Spot& tip = spots[std::size_t(k + before)];
                const QPointF to = tip.at - here.at;
                const double past = dot(to, here.way), half = tip.radius * tip.radius - past * past;
                if (half <= 0.0)
                    return;
                const double middle = dot(to, side), reached = std::sqrt(half);
                if (middle - reached <= high && middle + reached >= low) {
                    low = std::min(low, middle - reached);
                    high = std::max(high, middle + reached);
                }
            };
            const int own = std::clamp(c - before, 0, count - 1);
            join(own);
            for (int d = 1; d <= near; ++d) {
                join(own - d);
                join(own + d);
            }
            for (int d = near + 1; d <= near * kCornerSeenTo && !byCorner; ++d)
                byCorner = liesOver(own - d) || liesOver(own + d);
            m_sides[std::size_t(c)] = {float(-low), float(high), byCorner};
        }
    }

    Sides at(double along) const {
        const double x = std::clamp(along / m_step + m_before, 0.0, double(m_sides.size() - 1));
        const std::size_t i = std::min(std::size_t(x), m_sides.size() - 2);
        const float t = float(x - double(i));
        const Sides &a = m_sides[i], &b = m_sides[i + 1];
        return {a.left + (b.left - a.left) * t, a.right + (b.right - a.right) * t, a.byCorner || b.byCorner};
    }

private:
    double m_step;
    int m_before;
    std::vector<Sides> m_sides;
};

// The places kept so that no other lies further than kFlatness from the line between two of them (Douglas and Peucker).
std::vector<std::size_t> cornersOf(const std::vector<InputSample>& path) {
    std::vector<bool> kept(path.size(), false);
    // A closed path's ends are one place, which no line can be measured from: it's halved first.
    const std::size_t last = path.size() - 1, middle = last / 2;
    kept[0] = kept[middle] = kept[last] = true;
    std::vector<std::pair<std::size_t, std::size_t>> open{{0, middle}, {middle, last}};
    while (!open.empty()) {
        const auto [a, b] = open.back();
        open.pop_back();
        const QPointF line = path[b].pos - path[a].pos;
        const double size = lengthOf(line);
        double most = kFlatness;
        std::size_t at = 0;
        for (std::size_t i = a + 1; i < b; ++i) {
            const QPointF p = path[i].pos - path[a].pos;
            const double away = size > 0.0 ? std::abs(p.x() * line.y() - p.y() * line.x()) / size : lengthOf(p);
            if (away > most) {
                most = away;
                at = i;
            }
        }
        if (at > 0) {
            kept[at] = true;
            open.emplace_back(a, at);
            open.emplace_back(at, b);
        }
    }
    std::vector<std::size_t> out;
    for (std::size_t i = 0; i < path.size(); ++i)
        if (kept[i])
            out.push_back(i);
    return out;
}

// One straight piece of a bent path: `length` px from `from`, and how far along the path it starts.
struct Piece {
    QPointF from, way;
    double length = 0.0;
    double start = 0.0;
};

std::vector<Piece> piecesOf(const std::vector<InputSample>& path, const std::vector<double>& along) {
    const std::vector<std::size_t> corners = cornersOf(path);
    std::vector<Piece> pieces;
    for (std::size_t i = 1; i < corners.size(); ++i) {
        const QPointF a = path[corners[i - 1]].pos, line = path[corners[i]].pos - a;
        if (const double length = lengthOf(line); length > 0.0)
            pieces.push_back({a, line / length, length, along[corners[i - 1]]});
    }
    return pieces;
}

// The edges of the stroke a path makes. Its directions are steadied over `steadied` of the brush's radius either way, or with none are
// its straight pieces' own.
Edges edgesAlong(const BrushSettings& brush, const std::vector<InputSample>& path, const std::vector<double>& along, double reach,
                 double steadied, const std::vector<Piece>& pieces = {}) {
    const int count = int(std::ceil(along.back() / Edges::stepFor(brush))) + 1;
    const double step = along.back() / std::max(count - 1, 1);
    const int before = int(std::ceil(reach / step));
    std::vector<Spot> spots = spotsAlong(brush, path, along, -before * step, step, count + 2 * before);
    if (steadied > 0.0)
        steady(spots, std::max(1, int(brush.sizePx() / 2.0 * steadied / step)));
    std::size_t i = 0;
    for (std::size_t k = 0; !pieces.empty() && k < spots.size(); ++k) {
        while (i + 1 < pieces.size() && pieces[i + 1].start <= (double(k) - before) * step)
            ++i;
        spots[k].way = pieces[i].way;
    }
    return Edges(spots, step, before);
}

// Narrows [from, to] to where a * x + b >= 0.
void keepWhere(double a, double b, double& from, double& to) {
    if (a > 0.0)
        from = std::max(from, -b / a);
    else if (a < 0.0)
        to = std::min(to, -b / a);
    else if (b < 0.0)
        to = from - 1.0;
}

// The first and last whole number in [from, to], and with none a last below the first. A piece a hair off upright leaves an end further
// away than an int holds, so an empty one is never cast.
int firstIn(double from, double to) {
    return from <= to ? int(std::ceil(from)) : 0;
}
int lastIn(double from, double to) {
    return from <= to ? int(std::floor(to)) : -1;
}

using Pixel = std::array<float, 4>;  // premultiplied, 0 to 1

// Reads a layer's pixels one near the last: it keeps the tile it's in.
class PixelReader {
public:
    explicit PixelReader(const TiledImage& image) : m_image(image) {}
    void add(int x, int y, float share, Pixel& to) {
        const int tx = x / Tile::kSize, ty = y / Tile::kSize;
        if (tx != m_tx || ty != m_ty) {
            m_tile = m_image.tile(tx, ty);
            m_tx = tx;
            m_ty = ty;
        }
        if (!m_tile)
            return;
        const Channel* p = m_tile->at(x % Tile::kSize, y % Tile::kSize);
        for (std::size_t c = 0; c < 4; ++c)
            to[c] += float(p[c]) * kChannelToFloat * share;
    }

private:
    const TiledImage& m_image;
    const Tile* m_tile = nullptr;
    int m_tx = -1, m_ty = -1;
};

// What a brush laid on a pixel, premultiplied: `is` with it, `was` without it. `density` is what it lays there by its pressure, for
// where the pixel can't say how much of it is the brush's. `replaced` is how much of what's under it a brush that melts it into its own
// paint takes up, which is all its tip's shape there: over solid paint, all that's there is its.
Pixel laidOn(const Pixel& was, const Pixel& is, const Pixel& ink, float density, LayMode mode, bool mixes, float replaced) {
    if (mode == LayMode::Erase)
        return {0.0f, 0.0f, 0.0f, was[3] > kTellable ? std::clamp(1.0f - is[3] / was[3], 0.0f, 1.0f) : density};
    Pixel under = was, now = is;
    if (mode == LayMode::KeepAlpha) {  // the brush's paint goes on as over a solid layer, and the layer's opacity thins both
        if (was[3] <= kTellable)
            return {ink[0] * density, ink[1] * density, ink[2] * density, density};
        for (std::size_t c = 0; c < 4; ++c) {
            under[c] = was[c] / was[3];
            now[c] = is[c] / was[3];
        }
    }
    float cover = density;
    if (const float open = 1.0f - under[3]; open > kTellable) {
        cover = std::clamp((now[3] - under[3]) / open, 0.0f, 1.0f);
        cover += (1.0f - cover) * under[3] * replaced;
    } else if (replaced > 0.0f) {
        cover = replaced;
    } else if (mixes) {
        // It picks up what's under it, so its colour isn't known: no less than what must have covered that colour to change it so.
        for (std::size_t c = 0; c < 3; ++c) {
            const float change = now[c] - under[c], room = change > 0.0f ? 1.0f - under[c] : under[c];
            if (room > kTellable)
                cover = std::max(cover, std::abs(change) / room);
        }
    } else {
        float change = 0.0f, whole = 0.0f;
        for (std::size_t c = 0; c < 3; ++c) {
            change += (now[c] - under[c]) * (ink[c] - under[c]);
            whole += (ink[c] - under[c]) * (ink[c] - under[c]);
        }
        if (whole > kColoursApart)
            cover = change / whole;
    }
    cover = std::clamp(cover, 0.0f, 1.0f);
    // Its opacity too, which is less than the cover where a brush that melts paint took some of the layer's away.
    Pixel laid{};
    for (const std::size_t c : {3, 0, 1, 2})
        laid[c] = std::clamp(now[c] - under[c] * (1.0f - cover), 0.0f, c == 3 ? 1.0f : laid[3]);
    return laid;
}

bool mixesPaint(ToolType tool) {
    return tool == ToolType::Brush || tool == ToolType::WaterColor || tool == ToolType::Marker;
}

}

int StrokeRibbon::texelFor(const BrushSettings& settings, int level) {
    const double most = settings.clamped().sizePx() / 2.0 / kTexelsInRadius;
    int texel = 1;
    while (level-- > 0 && texel * 2 <= most && texel * 2 <= Tile::kSize / 2)
        texel *= 2;
    return texel;
}

// How much of the stroke's paint the paper, or a blot map, let through where it was painted: by how dark its picture was there, how far
// out from the path, and how hard the pen pressed. It's the engine's own answer, read off its paint, so any paper and tool is right
// without its rules being repeated here.
class StrokeRibbon::Paper {
public:
    struct Place {
        float dark = 0.0f, out = 0.0f, pressure = 0.0f;  // each 0 to 1; `out` 0 on the path and 1 at the stroke's edge
    };

    explicit Paper(std::shared_ptr<const PaperGrain> grain) : m_grain(std::move(grain)) {}
    void add(const Place& place, float cover) {
        Bin& bin = m_bins[at(place.pressure, kPressures)][at(place.out, kOuts)][at(place.dark, kDarks)];
        bin.sum += cover;
        bin.count += 1.0f;
    }
    // Bins nothing fell in take the nearest's: in darkness, then further in or out, then in pressure. False with none filled.
    bool settle() {
        std::array<bool, kPressures> pressed{};
        for (std::size_t p = 0; p < kPressures; ++p) {
            std::array<bool, kOuts> reached{};
            for (std::size_t o = 0; o < kOuts; ++o) {
                const Darks<Bin>& bins = m_bins[p][o];
                Darks<float>& shares = m_share[p][o];
                reached[o] =
                    fillFromNearest<kDarks>([&](std::size_t d) { return bins[d].count > 0.0f; },
                                            [&](std::size_t d, std::size_t from) { shares[d] = bins[from].sum / bins[from].count; });
            }
            pressed[p] = fillFromNearest<kOuts>([&](std::size_t o) { return reached[o]; },
                                                [&](std::size_t o, std::size_t from) { m_share[p][o] = m_share[p][from]; });
        }
        return fillFromNearest<kPressures>([&](std::size_t p) { return pressed[p]; },
                                           [&](std::size_t p, std::size_t from) { m_share[p] = m_share[from]; });
    }
    float share(const Place& place) const {
        const auto& outs = m_share[at(place.pressure, kPressures)];
        const Between o(place.out, kOuts), d(place.dark, kDarks);
        const auto along = [&d](const Darks<float>& row) { return row[d.first] + (row[d.first + 1] - row[d.first]) * d.t; };
        const float inner = along(outs[o.first]);
        return inner + (along(outs[o.first + 1]) - inner) * o.t;
    }
    const PaperGrain& grain() const { return *m_grain; }

private:
    // Bins: enough for a smooth look, few enough that a short stroke fills them.
    static constexpr std::size_t kDarks = 32, kOuts = 8, kPressures = 8;
    struct Bin {
        float sum = 0.0f, count = 0.0f;
    };
    template <typename T> using Darks = std::array<T, kDarks>;
    // The two bins whose middles a share lies between, and how far from the first.
    struct Between {
        Between(float share, std::size_t bins) {
            const float x = std::clamp(share, 0.0f, 1.0f) * float(bins) - 0.5f;
            first = std::size_t(std::clamp(int(std::floor(x)), 0, int(bins) - 2));
            t = std::clamp(x - float(first), 0.0f, 1.0f);
        }
        std::size_t first = 0;
        float t = 0.0f;
    };
    static std::size_t at(float share, std::size_t bins) {
        return std::min(std::size_t(std::clamp(share, 0.0f, 1.0f) * float(bins)), bins - 1);
    }
    template <std::size_t kCount, typename Known, typename Copy> static bool fillFromNearest(const Known& known, const Copy& copy) {
        for (std::size_t i = 0; i < kCount; ++i) {
            bool found = false;
            for (std::size_t d = 0; d < kCount && !found; ++d)
                for (const std::size_t from : {i - d, i + d})  // past 0 it wraps, and is past kCount
                    if (!found && from < kCount && known(from)) {
                        copy(i, from);
                        found = true;
                    }
            if (!found)
                return false;
        }
        return true;
    }

    std::shared_ptr<const PaperGrain> m_grain;
    std::array<std::array<Darks<Bin>, kOuts>, kPressures> m_bins{};
    std::array<std::array<Darks<float>, kOuts>, kPressures> m_share{};
};

// How far out from the path a place is, for Paper: 1 at a round tip's edge, or as far as a picture's corners reach.
float outOf(float away, float edge, bool round) {
    const float most = round ? edge : edge * std::numbers::sqrt2_v<float>;
    return most > 0.0f ? std::min(std::abs(away) / most, 1.0f) : 0.0f;
}

StrokeRibbon StrokeRibbon::lifted(const BrushSettings& settings, const QColor& colour, const std::vector<InputSample>& path,
                                  const TiledImage& painted, const StrokePlace& place, int texel) {
    StrokeRibbon ribbon(settings);
    const std::vector<double> along = lengthsAlong(path);
    if (path.size() < 2 || along.back() <= 0.0 || place.mode == LayMode::Untouched)
        return ribbon;
    const BrushSettings& brush = ribbon.m_settings;
    const bool round = isRoundTip(brush);
    const double reach = reachOf(brush);
    ribbon.m_length = along.back();
    const double texels = (ribbon.m_length + 2.0 * reach) * 2.0 * reach;
    while (texels / (double(texel) * texel) > kMostTexels)
        texel *= 2;
    ribbon.m_texel = texel;
    ribbon.m_width = int(std::ceil((ribbon.m_length + 2.0 * reach) / texel)) + 1;
    ribbon.m_height = 2 * int(std::ceil(reach / texel)) + 1;
    ribbon.m_texels.resize(std::size_t(ribbon.m_width) * std::size_t(ribbon.m_height));

    const Edges edges = edgesAlong(brush, path, along, reach, kSteadiedOver);
    std::vector<Spot> spots = spotsAlong(brush, path, along, 0.5 * texel - reach, texel, ribbon.m_width);
    steady(spots, std::max(1, int(brush.sizePx() / 2.0 * kSteadiedOver / texel)));
    const Pixel ink{float(colour.redF()), float(colour.greenF()), float(colour.blueF()), 1.0f};
    const bool mixes = mixesPaint(brush.tool);
    const SoftEdge soft = softEdgeOf(brush);
    if (auto grain = RebuiltStroke::paperOf(brush, place.mode == LayMode::Erase))
        ribbon.m_paper = std::make_shared<Paper>(std::move(grain));

    // A place on the ribbon: the layer's pixel it's read at, how much of the stroke could go there, and what the brush lays there.
    struct Read {
        QPointF middle;
        QPoint pixel;
        float allowed = 0.0f;
        float shape = 0.0f, density = 0.0f;  // how much of its paint the tip lays there, and that at the pressure's density
        float out = 0.0f;  // as Paper has it
        bool inStroke = false;
        bool byCorner = false;
    };
    const auto readAt = [&](int x, double across) -> std::optional<Read> {
        const Spot& spot = spots[std::size_t(x)];
        const Edges::Sides sides = edges.at((x + 0.5) * texel - reach);
        const double edge = across < 0.0 ? sides.left : sides.right, away = std::abs(across);
        const double inside = round ? std::min(away, std::max(edge - kInsideEdge, 0.0)) : away;
        const QPointF middle = spot.at + acrossFrom(spot.way) * std::copysign(inside, across);
        const QPoint pixel(int(std::floor(middle.x())), int(std::floor(middle.y())));
        const float allowed = !painted.rect().contains(pixel) ? 0.0f
                              : place.selection               ? float(place.selection->at(pixel.x(), pixel.y())) * kChannelToFloat
                                                              : 1.0f;
        const float out = outOf(float(across), float(edge), round);
        const float shape = round ? softShare(soft, out) : away <= edge ? 1.0f : 0.0f;
        return Read{middle, pixel, allowed, shape, shape * float(spot.density), out, away <= edge || !round, round && sides.byCorner};
    };
    // What the stroke laid there. Through paper it's read a pixel at a time, as the paper lies.
    const auto laidAt = [&](const Read& read, PixelReader& before, PixelReader& after) {
        Pixel was{}, is{};
        const auto add = [&](int x, int y, float share) {
            x = std::clamp(x, 0, painted.size().width() - 1);
            y = std::clamp(y, 0, painted.size().height() - 1);
            before.add(x, y, share, was);
            after.add(x, y, share, is);
        };
        if (ribbon.m_paper) {
            add(read.pixel.x(), read.pixel.y(), 1.0f);
        } else if (texel == 1) {
            const double x = read.middle.x() - 0.5, y = read.middle.y() - 0.5;
            const int x0 = int(std::floor(x)), y0 = int(std::floor(y));
            const float tx = float(x - x0), ty = float(y - y0);
            add(x0, y0, (1.0f - tx) * (1.0f - ty));
            add(x0 + 1, y0, tx * (1.0f - ty));
            add(x0, y0 + 1, (1.0f - tx) * ty);
            add(x0 + 1, y0 + 1, tx * ty);
        } else {
            const float share = 1.0f / float(texel * texel);
            for (int y = 0; y < texel; ++y)
                for (int x = 0; x < texel; ++x)
                    add(read.pixel.x() + x - texel / 2, read.pixel.y() + y - texel / 2, share);
        }
        for (std::size_t c = 0; c < 4; ++c)
            is[c] = std::clamp(was[c] + (is[c] - was[c]) / read.allowed, 0.0f, 1.0f);
        return laidOn(was, is, ink, read.density, place.mode, mixes, brush.tool == ToolType::WaterColor ? read.shape : 0.0f);
    };
    const auto acrossAt = [&](int y) { return (y - ribbon.m_height / 2) * double(texel); };

    const auto paperAt = [&](int x, const Read& read) {
        return Paper::Place{ribbon.m_paper->grain().darkAt(read.pixel.x(), read.pixel.y()), read.out,
                            float(spots[std::size_t(x)].pressure)};
    };
    if (ribbon.m_paper) {
        PixelReader before(*place.layer), after(painted);
        for (int y = 0; y < ribbon.m_height; ++y)
            for (int x = 0; x < ribbon.m_width; ++x)
                if (const std::optional<Read> read = readAt(x, acrossAt(y)); read && read->inStroke && read->allowed > kTellable)
                    ribbon.m_paper->add(paperAt(x, *read), laidAt(*read, before, after)[3]);
        if (!ribbon.m_paper->settle())
            ribbon.m_paper.reset();
    }
    WorkerPool::shared().run(ribbon.m_height, [&](int y) {
        PixelReader before(*place.layer), after(painted);
        Texel* row = ribbon.m_texels.data() + std::size_t(y) * std::size_t(ribbon.m_width);
        for (int x = 0; x < ribbon.m_width; ++x) {
            const std::optional<Read> read = readAt(x, acrossAt(y));
            if (!read)
                continue;
            Pixel laid{ink[0] * read->density, ink[1] * read->density, ink[2] * read->density, read->density};
            if (read->allowed > kTellable)
                laid = laidAt(*read, before, after);
            if (read->byCorner && laid[3] > read->shape)
                for (float& value : laid)
                    value *= read->shape / laid[3];
            if (ribbon.m_paper && read->allowed > kTellable) {  // as it would be with nothing kept back by the paper
                const float through = ribbon.m_paper->share(paperAt(x, *read));
                if (laid[3] <= 0.0f && through <= kPaperTellable)
                    laid = ink;
                if (laid[3] > 0.0f) {
                    const float whole = through > kPaperTellable ? std::min(laid[3] / through, 1.0f) : 1.0f;
                    for (std::size_t c = 0; c < 3; ++c)
                        laid[c] *= whole / laid[3];
                    laid[3] = whole;
                }
            }
            for (std::size_t c = 0; c < 4; ++c)
                row[x].c[c] = std::uint8_t(laid[c] * 255.0f + 0.5f);
        }
    });
    return ribbon;
}

// The paint at `along` px from the ribbon's own start and `across` from its middle, or false where there's none.
bool StrokeRibbon::sample(double along, float across, float out[4]) const {
    const float x = float(along / m_texel) - 0.5f, y = across / float(m_texel) + float(m_height / 2);
    if (x < 0.0f || y < 0.0f || x >= float(m_width - 1) || y >= float(m_height - 1))
        return false;
    const int x0 = int(x), y0 = int(y);
    const float fx = x - float(x0), fy = y - float(y0);
    const Texel* row = m_texels.data() + std::size_t(y0) * std::size_t(m_width) + std::size_t(x0);
    const Texel* next = row + m_width;
    for (int c = 0; c < 4; ++c) {
        const float top = float(row[0].c[c]) + (float(row[1].c[c]) - float(row[0].c[c])) * fx;
        const float low = float(next[0].c[c]) + (float(next[1].c[c]) - float(next[0].c[c])) * fx;
        out[c] = (top + (low - top) * fy) * (1.0f / 255.0f);
    }
    return true;
}

TileMap StrokeRibbon::laidAlong(const std::vector<InputSample>& path, const StrokePlace& place, int texel) const {
    TileMap out;
    if (path.size() < 2 || m_texels.empty())
        return out;
    const std::vector<double> along = lengthsAlong(path);
    if (along.back() <= 0.0)
        return out;
    const double reach = reachOf(m_settings);
    const std::vector<Piece> pieces = piecesOf(path, along);
    const bool round = isRoundTip(m_settings);
    const bool wholePixels = m_settings.tool == ToolType::PixelArtPen;
    // For each px along the path, from `reach` before it starts to `reach` after it ends: where it lies on the ribbon, which stretches
    // with the path but not past its ends, so they stay round; and the stroke's edges there.
    struct Column {
        float at, left, right, radius, pressure;
    };
    const std::vector<Column> columns = [&] {
        const double length = along.back(), stretch = m_length / length;
        const Edges edges = edgesAlong(m_settings, path, along, reach, 0.0, pieces);
        const std::vector<Spot> spots = spotsAlong(m_settings, path, along, -reach, 1.0, int(std::ceil(length + 2.0 * reach)) + 2);
        std::vector<Column> all(spots.size());
        for (std::size_t x = 0; x < all.size(); ++x) {
            const double u = double(x) - reach, on = std::clamp(u, 0.0, length);
            const Edges::Sides sides = edges.at(u);
            all[x] = {float(on * stretch + u - on + reach), sides.left, sides.right, float(spots[x].radius), float(spots[x].pressure)};
        }
        return all;
    }();
    // Past the path's two ends, the stroke's own ends.
    const auto startOf = [&](std::size_t i) { return i == 0 ? -reach : 0.0; };
    const auto endOf = [&](std::size_t i) { return i + 1 == pieces.size() ? pieces[i].length + reach : pieces[i].length; };

    const TiledImage& layer = *place.layer;
    std::unordered_map<TileCoord, std::vector<std::uint32_t>, TileCoordHash> reached;
    for (std::size_t i = 0; i < pieces.size(); ++i) {
        const Piece& p = pieces[i];
        const QPointF side = acrossFrom(p.way) * reach;
        // The turn to the next piece lies within `reach` of its end, so the piece's own box is taken that much longer.
        const QPointF a = p.from + p.way * (startOf(i) - reach), b = p.from + p.way * (endOf(i) + reach);
        const double x0 = std::min({(a - side).x(), (a + side).x(), (b - side).x(), (b + side).x()});
        const double x1 = std::max({(a - side).x(), (a + side).x(), (b - side).x(), (b + side).x()});
        const double y0 = std::min({(a - side).y(), (a + side).y(), (b - side).y(), (b + side).y()});
        const double y1 = std::max({(a - side).y(), (a + side).y(), (b - side).y(), (b + side).y()});
        const QRect r = QRectF(QPointF(x0, y0), QPointF(x1, y1)).toAlignedRect() & layer.rect();
        if (r.isEmpty())
            continue;
        for (int ty = r.top() / Tile::kSize; ty <= r.bottom() / Tile::kSize; ++ty)
            for (int tx = r.left() / Tile::kSize; tx <= r.right() / Tile::kSize; ++tx) {
                // A slanting piece's box holds many tiles it doesn't touch: those whose middle is too far from its line.
                const QPointF middle = QRectF(TiledImage::tileRect(tx, ty)).center() - p.from;
                constexpr double kHalfDiagonal = Tile::kSize * std::numbers::sqrt2 / 2.0;
                if (std::abs(dot(middle, acrossFrom(p.way))) <= reach + kHalfDiagonal)
                    reached[TileCoord{tx, ty}].push_back(std::uint32_t(i));
            }
    }
    struct Job {
        TileCoord coord;
        const std::vector<std::uint32_t>* pieces;
        std::shared_ptr<Tile> tile;
    };
    std::vector<Job> jobs;
    jobs.reserve(reached.size());
    for (const auto& [coord, list] : reached)
        jobs.push_back({coord, &list, nullptr});

    const int cells = Tile::kSize / texel;  // the ribbon is read once for each square of `texel` pixels
    WorkerPool::shared().run(int(jobs.size()), [&](int j) {
        Job& job = jobs[std::size_t(j)];
        const SelectionTile* selected = place.selection ? place.selection->tile(job.coord.x, job.coord.y) : nullptr;
        const Tile* under = layer.tile(job.coord.x, job.coord.y);
        if ((place.selection && !selected) || (!under && place.mode != LayMode::Over))
            return;
        std::array<float, std::size_t(Tile::kValues)> laid{};
        std::array<Paper::Place, std::size_t(Tile::kSize * Tile::kSize)> papers{};
        bool any = false;
        const QPointF origin((job.coord.x * cells + 0.5) * texel, (job.coord.y * cells + 0.5) * texel);
        // Where the path lies over itself the denser paint shows, as within one stroke of the brush.
        // `turned` is the sine of how far round a turn the place is: the edge runs on straight past the piece until it meets the tip.
        const auto lay = [&](int x, int y, double at, float away, float turned) {
            const double c = std::max(at + reach, 0.0);
            const std::size_t i = std::min(std::size_t(c), columns.size() - 2);
            const Column &a = columns[i], &b = columns[i + 1];
            const float t = float(c - double(i));
            const auto between = [t](float from, float to) { return from + (to - from) * t; };
            float cover = 1.0f, edge = away < 0.0f ? between(a.left, b.left) : between(a.right, b.right);
            if (round) {
                if (edge <= 0.0f)  // past the stroke's round ends
                    return;
                if (const float tip = between(a.radius, b.radius); turned > 0.0f && tip < edge) {
                    // cos and sin of how far round the line leaves the tip.
                    const float leavesCos = tip / edge, leavesSin = std::sqrt(1.0f - leavesCos * leavesCos);
                    edge = turned < leavesSin ? tip / (leavesCos * std::sqrt(1.0f - turned * turned) + leavesSin * turned) : tip;
                }
                const float in = edge - std::abs(away);
                cover = wholePixels ? (in >= 0.0f ? 1.0f : 0.0f) : std::min((in - float(kEdgeInset)) / float(texel) + 0.5f, 1.0f);
                if (cover <= 0.0f)
                    return;
            }
            float paint[4];
            if (!sample(between(a.at, b.at), away, paint))
                return;
            const std::size_t cell = std::size_t(y * cells + x);
            float* to = laid.data() + cell * 4;
            if (paint[3] * cover > to[3]) {
                for (int k = 0; k < 4; ++k)
                    to[k] = paint[k] * cover;
                papers[cell] = {0.0f, outOf(away, edge, round), between(a.pressure, b.pressure)};
                any = true;
            }
        };
        for (const std::uint32_t i : *job.pieces) {
            const Piece& p = pieces[i];
            const QPointF n = acrossFrom(p.way), o = origin - p.from;
            const Piece* next = i + 1 < pieces.size() ? &pieces[i + 1] : nullptr;
            const QPointF turn = next ? next->from - p.from : QPointF();
            for (int y = 0; y < cells; ++y) {
                const QPointF row = o + QPointF(0.0, y * texel);
                const double t0 = dot(row, p.way), v0 = dot(row, n);
                double from = 0.0, to = cells - 1;
                keepWhere(p.way.x() * texel, t0 - startOf(i), from, to);
                keepWhere(-p.way.x() * texel, endOf(i) - t0, from, to);
                keepWhere(n.x() * texel, v0 + reach, from, to);
                keepWhere(-n.x() * texel, reach - v0, from, to);
                for (int x = firstIn(from, to); x <= lastIn(from, to); ++x)
                    lay(x, y, p.start + t0 + p.way.x() * texel * x, float(v0 + n.x() * texel * x), 0.0f);
                if (!next)
                    continue;
                // Outside the turn, between where this piece ends and the next starts: round, as a round tip leaves it.
                const QPointF q = row - turn;
                from = 0.0, to = cells - 1;
                keepWhere(p.way.x() * texel, dot(q, p.way), from, to);
                keepWhere(-next->way.x() * texel, -dot(q, next->way), from, to);
                for (int x = firstIn(from, to); x <= lastIn(from, to); ++x) {
                    const QPointF past = q + QPointF(x * texel, 0.0);
                    if (const double away = lengthOf(past); away <= reach && away > 0.0) {
                        // The sine of how far round it is from straight out of the nearer piece.
                        const double turned = std::clamp(std::min(dot(past, p.way), -dot(past, next->way)) / away, 0.0, 1.0);
                        lay(x, y, next->start, float(dot(past, n) < 0.0 ? -away : away), float(turned));
                    }
                }
            }
        }
        if (!any)
            return;
        auto tile = std::make_shared<Tile>();
        const float* darks = m_paper ? m_paper->grain().keptDarksOf(job.coord) : nullptr;
        for (int y = 0; y < Tile::kSize; ++y)
            for (int x = 0; x < Tile::kSize; ++x) {
                const std::size_t k = std::size_t(y * Tile::kSize + x);
                const std::size_t cell = std::size_t(y / texel * cells + x / texel);
                const float* paint = laid.data() + cell * 4;
                float share = selected ? float(selected->v[k]) * kChannelToFloat : 1.0f;
                if (darks && paint[3] > 0.0f)
                    share *= m_paper->share({darks[k], papers[cell].out, papers[cell].pressure});
                const float keep = 1.0f - paint[3] * share;
                const float whole = place.mode == LayMode::Erase       ? 0.0f
                                    : place.mode == LayMode::KeepAlpha ? float(under->px[k * 4 + 3])
                                                                       : float(kChannelOne);
                for (std::size_t c = 0; c < 4; ++c) {
                    const float was = under ? float(under->px[k * 4 + c]) : 0.0f;
                    tile->px[k * 4 + c] = Channel(std::min(paint[c] * share * whole + was * keep, float(kChannelOne)) + 0.5f);
                }
            }
        job.tile = std::move(tile);
    });
    for (Job& job : jobs)
        if (job.tile)
            out[job.coord] = std::move(job.tile);
    return out;
}

}
