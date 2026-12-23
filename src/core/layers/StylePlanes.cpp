#include "core/layers/StylePlanes.h"

#include "core/util/Maths.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <optional>

// Every named value here: docs/brush-engine/layer-styles.md.
namespace doodlebold {

namespace {

constexpr int kT = Tile::kSize;
constexpr float kOne = static_cast<float>(kChannelOne);

// A soft edge is this many box blurs one after another. Three come within 3 % of a bell curve, and unlike one they end: a style
// never reaches past its size.
constexpr int kBoxes = 3;
// Pixels past a distance that its last, partly covered pixel and a slope read.
constexpr int kEdgeMargin = 1;
// What `distances` reads past the width it is asked about, px: the pixel only partly within the width, the nearest pixel past the edge,
// and that one's own neighbours, which say where between them the edge runs.
constexpr int kDistanceMargin = 3 * kEdgeMargin;

// The shape (shapeOf): how far round a pixel, in px at full size, the most and least solid paint are looked for. From anywhere in a rim
// this wide both its ends are seen, so nothing of the paper shows between the paint and its shadow. At 8 px, a rim of 12 px let 8 % of
// it through.
constexpr double kShapeReach = 12.0;
// Paint that fades from solid to nothing over this many px at full size, or fewer, is an edge, and a shadow shows through it as through
// an antialiased one; one that fades more slowly is so by degrees, and an even wash is none at all. A little more than kShapeReach, for
// the change from one to the other to begin past the rims that are seen whole.
constexpr double kEdgeWidth = 16.0;
// Paint more solid than this is a full shape. Fainter paint counts by its share of it, so specks and an eraser's last traces, which
// can't be seen, get no stroke of their own, and a soft brush's stroke lies near the paint that shows. Its shadow is as faint as it is,
// so what of it shows through is not seen either.
constexpr float kFaintPaint = 0.2f;
// Paint this share as solid as the most solid paint near it, or more, is no sign of an edge: a wash that only varies keeps a whole
// shape, and a shadow doesn't show through its thinner places. The rest, down to bare canvas, is an edge by degrees.
constexpr float kThinPaint = 0.25f;

// Shares of a bevel's size its height is softened by: Smooth rounds the whole slope, Chisel Soft only its ridges.
constexpr double kSmoothBevel = 0.5;
constexpr double kChiselSoftBevel = 0.15;
// A side lit straight on is as light as it gets, one lit from behind as dark: the first divides by what light can add over a flat
// surface; the second is chosen so that a 45 degree slope facing away from the default light (30 degrees up) is just fully dark.
constexpr float kLeastHeadroom = 0.001f;  // light from straight above adds nothing; keeps the division finite
constexpr float kDarkestSlope = 0.25f;

double radians(double degrees) {
    return degrees * std::numbers::pi / 180.0;
}

int boxReach(double size) {
    return kBoxes * static_cast<int>(std::ceil(size / kBoxes));
}

int shapeReach(double block) {
    return static_cast<int>(std::ceil(kShapeReach / block));
}

struct Soft {
    double solid, soft;  // px of the picture drawn: carried out whole, then fading
};

Soft softOf(int size, int spread, double block) {
    const double solid = size * (spread / 100.0) / block;
    return {solid, size / block - solid};
}

int softReach(const Soft& s) {
    return boxReach(s.soft) + (s.solid > 0.0 ? static_cast<int>(std::ceil(s.solid)) + kDistanceMargin : 0);
}

// How far the stroke goes past the shape's edge and into it, px.
struct StrokeWidths {
    double outside, inside;
};

StrokeWidths widthsOf(const LayerStyles::Stroke& s, double block) {
    const double size = s.size / block;
    switch (s.position) {
    case LayerStyles::StrokePosition::Outside: return {size, 0.0};
    case LayerStyles::StrokePosition::Inside: return {0.0, size};
    case LayerStyles::StrokePosition::Center: break;
    }
    return {size / 2.0, size / 2.0};
}

// How far each side of the edge a bevel's height changes, and how far its slope rises, px.
struct BevelWidths {
    double outside = 0.0, inside = 0.0, rise = 0.0;
};

BevelWidths widthsOf(const LayerStyles& s, double block) {
    const double size = s.bevel.size / block;
    switch (s.bevel.style) {
    case LayerStyles::BevelStyle::Outer: return {size, 0.0, size};
    case LayerStyles::BevelStyle::Inner: return {0.0, size, size};
    case LayerStyles::BevelStyle::Emboss: return {size / 2.0, size / 2.0, size};
    case LayerStyles::BevelStyle::PillowEmboss: return {size / 2.0, size / 2.0, size / 2.0};
    case LayerStyles::BevelStyle::StrokeEmboss: break;
    }
    const StrokeWidths band = widthsOf(s.stroke, block);
    return {band.outside, band.inside, std::min(size, (band.outside + band.inside) / 2.0)};
}

double heightSoftness(const LayerStyles::Bevel& b, double rise) {
    switch (b.technique) {
    case LayerStyles::BevelTechnique::Smooth: return rise * kSmoothBevel;
    case LayerStyles::BevelTechnique::ChiselSoft: return rise * kChiselSoftBevel;
    case LayerStyles::BevelTechnique::ChiselHard: break;
    }
    return 0.0;
}

QMargins united(const QMargins& a, const QMargins& b) {
    return {std::max(a.left(), b.left()), std::max(a.top(), b.top()), std::max(a.right(), b.right()), std::max(a.bottom(), b.bottom())};
}

QMargins evenly(int r) {
    return {r, r, r, r};
}

bool strokeShows(const LayerStyles& s) {
    return s.stroke.on && s.stroke.paint.opacity > 0;
}

bool bevelShows(const LayerStyles& s) {
    return s.bevel.on && s.bevel.size > 0 && (s.bevel.style != LayerStyles::BevelStyle::StrokeEmboss || s.stroke.on);
}

bool shadowShows(const LayerStyles::Shadow& s) {
    return s.on && s.paint.opacity > 0;
}

bool glowShows(const LayerStyles::Glow& g) {
    return g.on && g.paint.opacity > 0;
}

// What a shadow reads: its softness round the pixel its offset leads back to.
QMargins shadowReads(const LayerStyles::Shadow& s, double block) {
    const int soft = softReach(softOf(s.size, s.spread, block));
    const QPoint by = shadowOffset(s);
    const auto toward = [&](int d) { return std::max(0, soft + static_cast<int>(std::ceil(d / block)) + (block > 1.0 ? kEdgeMargin : 0)); };
    return {toward(by.x()), toward(by.y()), toward(-by.x()), toward(-by.y())};
}

}

QPoint shadowOffset(const LayerStyles::Shadow& s) {
    return {static_cast<int>(std::lround(-maths::cos(radians(s.light.angle)) * s.distance)),
            static_cast<int>(std::lround(maths::sin(radians(s.light.angle)) * s.distance))};
}

QMargins LayerStyles::reach() const {
    QMargins r;
    for (int level = 0; level <= styles::kMostReducedLevel; ++level)
        r = united(r, styles::readsAt(*this, level) * (1 << level));  // a picture made smaller reads whole blocks, a little further
    return {r.right(), r.bottom(), r.left(), r.top()};
}

namespace styles {

namespace {

constexpr int kHalf = kChannelOne / 2 + 1;  // the least coverage that counts as inside the shape

std::uint16_t rounded(float v) {
    return static_cast<std::uint16_t>(static_cast<int>(v + 0.5f));
}

float clamp01(float v) {
    return std::min(std::max(v, 0.0f), 1.0f);
}

// One box blur of half-width `half`, which may be a part of a pixel, across and then down; the result lacks its reach all round.
// The sums are whole numbers, so where a block starts changes no pixel.
Coverage boxed(const Coverage& in, double half) {
    const int k = static_cast<int>(half);
    const float edge = static_cast<float>(half - k);
    const int reach = static_cast<int>(std::ceil(half));
    const float share = 1.0f / (static_cast<float>(2 * k + 1) + 2.0f * edge);
    const int beyond = reach > k ? k + 1 : k;  // the pixel past the whole ones, or, with no part of one, any pixel there is
    Coverage across(in.rect.adjusted(reach, 0, -reach, 0));
    const int w = across.rect.width();
    std::vector<std::uint32_t> sum(static_cast<std::size_t>(in.rect.width()) + 1);
    for (int y = in.rect.top(); y <= in.rect.bottom(); ++y) {
        const std::uint16_t* s = in.row(y) + reach;
        std::uint32_t total = 0;
        for (int x = 0; x < in.rect.width(); ++x) {
            sum[static_cast<std::size_t>(x)] = total;
            total += in.row(y)[x];
        }
        sum[static_cast<std::size_t>(in.rect.width())] = total;
        const std::uint32_t* from = sum.data() + reach - k;
        const std::uint32_t* to = sum.data() + reach + k + 1;
        std::uint16_t* d = across.row(y);
        for (int x = 0; x < w; ++x)
            d[x] = rounded((static_cast<float>(static_cast<int>(to[x] - from[x])) +
                            edge * static_cast<float>(static_cast<int>(s[x - beyond]) + static_cast<int>(s[x + beyond]))) *
                           share);
    }
    Coverage out(across.rect.adjusted(0, reach, 0, -reach));
    std::vector<std::int32_t> columns(static_cast<std::size_t>(w), 0);
    for (int y = out.rect.top() - k; y < out.rect.top() + k; ++y) {
        const std::uint16_t* s = across.row(y);
        for (int x = 0; x < w; ++x)
            columns[static_cast<std::size_t>(x)] += s[x];
    }
    for (int y = out.rect.top(); y <= out.rect.bottom(); ++y) {
        const std::uint16_t* entering = across.row(y + k);
        const std::uint16_t* leaving = across.row(y - k);
        const std::uint16_t* above = across.row(y - beyond);
        const std::uint16_t* below = across.row(y + beyond);
        std::uint16_t* d = out.row(y);
        std::int32_t* c = columns.data();
        for (int x = 0; x < w; ++x) {
            const std::int32_t whole = c[x] + entering[x];
            d[x] = rounded(
                (static_cast<float>(whole) + edge * static_cast<float>(static_cast<int>(above[x]) + static_cast<int>(below[x]))) * share);
            c[x] = whole - leaving[x];
        }
    }
    return out;
}

Coverage part(const Coverage& in, const QRect& r) {
    if (in.rect == r)
        return in;
    Coverage out(r);
    for (int y = r.top(); y <= r.bottom(); ++y)
        std::copy_n(in.at(r.left(), y), r.width(), out.row(y));
    return out;
}

// `in` holds boxReach(size) round what is wanted.
Coverage softened(Coverage in, double size) {
    if (size > 0.0)
        for (int i = 0; i < kBoxes; ++i)
            in = boxed(in, size / kBoxes);
    return in;
}

// The largest (`most`) or least value within `radius` px of each pixel across and down, over `want`. Runs of twice the length are made
// from two of the length before, so a wide one costs hardly more than a narrow one.
Coverage extreme(const Coverage& in, const QRect& want, int radius, bool most) {
    Coverage a = part(in, want.adjusted(-radius, -radius, radius, radius));
    if (radius == 0)
        return a;
    const int length = 2 * radius + 1;
    const auto joined = [most](std::uint16_t* d, const std::uint16_t* other, int n) {
        if (most)
            for (int x = 0; x < n; ++x)
                d[x] = std::max(d[x], other[x]);
        else
            for (int x = 0; x < n; ++x)
                d[x] = std::min(d[x], other[x]);
    };
    // After each step a[x] stands for the run of `run` values starting there.
    for (int run = 1; run < length;) {
        const int step = std::min(run, length - run);
        for (int y = a.rect.top(); y <= a.rect.bottom(); ++y)
            joined(a.row(y), a.row(y) + step, a.rect.width() - step);
        for (int y = a.rect.top(); y + step <= a.rect.bottom(); ++y)
            joined(a.row(y), a.row(y + step), a.rect.width());
        run += step;
    }
    Coverage out(want);
    for (int y = want.top(); y <= want.bottom(); ++y)
        std::copy_n(a.at(want.left() - radius, y - radius), want.width(), out.row(y));
    return out;
}

// How much of each pixel the painted shape covers, as apart from how solid the paint on it is. Where the paint fades quickly with bare
// canvas near, the pixel is at an edge and covered by its share of the most solid paint near; elsewhere the shape covers it whole,
// however see-through the paint is. So the antialiased edge of a solid stroke keeps its coverage, half-transparent paint has an inside
// like any other, and a soft brush's rim is an edge as wide as it is soft. Never under the paint's own solidity.
Coverage shapeOf(const Coverage& paint, const QRect& want, double block) {
    const int reach = shapeReach(block);
    const Coverage most = extreme(paint, want, reach, true), least = extreme(paint, want, reach, false);
    Coverage out(want);
    constexpr float kFaint = kFaintPaint * kOne;
    const float steep = static_cast<float>(kEdgeWidth / block) / 2.0f;  // the slope is taken over two pixels
    for (int y = want.top(); y <= want.bottom(); ++y) {
        const std::uint16_t* a = paint.at(want.left(), y);
        const std::uint16_t* above = paint.at(want.left(), y - 1);
        const std::uint16_t* below = paint.at(want.left(), y + 1);
        const std::uint16_t* high = most.row(y);
        const std::uint16_t* low = least.row(y);
        std::uint16_t* d = out.row(y);
        for (int x = 0; x < want.width(); ++x) {
            const float here = static_cast<float>(a[x]), top = std::max(static_cast<float>(high[x]), 1.0f);
            const float gx = static_cast<float>(static_cast<int>(a[x + 1]) - static_cast<int>(a[x - 1]));
            const float gy = static_cast<float>(static_cast<int>(below[x]) - static_cast<int>(above[x]));
            const float fades = std::min(std::sqrt(gx * gx + gy * gy) * steep / top, 1.0f);
            const float bare = 1.0f - std::min(static_cast<float>(low[x]) / (kThinPaint * top), 1.0f);
            const float shape = (1.0f - (1.0f - here / top) * fades * bare) * std::min(here / kFaint, 1.0f);
            d[x] = std::max(a[x], rounded(clamp01(shape) * kOne));
        }
    }
    return out;
}

// To a step so fine it can't be seen, and so round that adding whole pixels to it as a float is exact: then a distance is the same
// however far down a block it was carried.
float inSteps(float v) {
    constexpr float kSteps = 4096.0f;  // to the pixel
    return std::nearbyint(v * kSteps) / kSteps;
}

// How far each pixel of `want` lies outside the shape's edge (`outside`) or inside it, in px, no more than `most`; 0 on the other
// side. The edge runs where the shape covers half, found between the pixels' middles, so a line's edge moves smoothly as the line
// does: each pixel beside it stands for the edge's point nearest it. A pixel's nearest point is looked for down the columns first, then
// along the rows.
Grid<float> distances(const Coverage& shape, const QRect& want, double most, bool outside) {
    const int reach = static_cast<int>(std::ceil(most)) + kEdgeMargin;
    const QRect read = want.adjusted(-reach, -reach, reach, reach);
    const int w = read.width(), h = read.height();
    const float far = static_cast<float>(2 * reach + h);  // past every distance asked for
    // The nearest point of each pixel's own column: how far down it is, and how far to the right of the column's middle.
    Grid<float> down(read, far), aside(read);
    bool any = false;
    for (int y = read.top(); y <= read.bottom(); ++y) {
        const std::uint16_t* s = shape.at(read.left(), y);
        const std::uint16_t* above = shape.at(read.left(), y - 1);
        const std::uint16_t* below = shape.at(read.left(), y + 1);
        float* d = down.row(y);
        float* r = aside.row(y);
        for (int x = 0; x < w; ++x) {
            const bool here = s[x] >= kHalf;
            if (here != outside)
                continue;
            any = true;
            constexpr float kNone = 2.0f;  // further than any crossing
            // To the nearer crossing towards two opposite neighbours, its sign the way it lies.
            const auto crossing = [&](std::uint16_t before, std::uint16_t after) {
                const float from = static_cast<float>(s[x]) - kOne / 2;
                float t = kNone;
                if ((after >= kHalf) != here)
                    t = from / (static_cast<float>(s[x]) - static_cast<float>(after));
                if ((before >= kHalf) != here)
                    if (const float b = from / (static_cast<float>(s[x]) - static_cast<float>(before)); b < std::abs(t))
                        t = -b;
                return t;
            };
            const float tx = crossing(s[x - 1], s[x + 1]), ty = crossing(above[x], below[x]);
            if (tx == kNone && ty == kNone)
                continue;
            // With both, the edge is the line through the two crossings, and its nearest point is the foot of the perpendicular.
            const float squares = std::max(tx * tx + ty * ty, 1.0f / kOne);
            d[x] = inSteps(ty == kNone ? 0.0f : tx == kNone ? ty : ty * tx * tx / squares);
            r[x] = inSteps(tx == kNone ? 0.0f : ty == kNone ? tx : tx * ty * ty / squares);
        }
    }
    Grid<float> out(want, static_cast<float>(most));
    if (!any)
        return out;
    const auto carried = [&](int y, int from, float step) {
        const float* nextDown = down.row(from);
        const float* nextAside = aside.row(from);
        float* d = down.row(y);
        float* r = aside.row(y);
        for (int x = 0; x < w; ++x) {
            const float other = nextDown[x] + step;
            const bool nearer = std::abs(other) < std::abs(d[x]);
            d[x] = nearer ? other : d[x];
            r[x] = nearer ? nextAside[x] : r[x];
        }
    };
    for (int y = read.top() + 1; y <= read.bottom(); ++y)
        carried(y, y - 1, -1.0f);
    for (int y = read.bottom() - 1; y >= read.top(); --y)
        carried(y, y + 1, 1.0f);
    const int n = want.width();
    std::vector<float> squared(static_cast<std::size_t>(w)), least(static_cast<std::size_t>(n));
    for (int y = want.top(); y <= want.bottom(); ++y) {
        const float* d = down.row(y);
        for (int x = 0; x < w; ++x)
            squared[static_cast<std::size_t>(x)] = d[x] * d[x];
        std::ranges::fill(least, far * far);
        for (int across = -reach; across <= reach; ++across) {
            const float* s = squared.data() + reach + across;
            const float* r = aside.row(y) + reach + across;
            float* l = least.data();
            const float by = static_cast<float>(across);
            for (int x = 0; x < n; ++x)
                l[x] = std::min(l[x], (r[x] + by) * (r[x] + by) + s[x]);
        }
        const std::uint16_t* own = shape.at(want.left(), y);
        float* o = out.row(y);
        for (int x = 0; x < n; ++x)
            o[x] = (own[x] >= kHalf) == outside ? 0.0f : std::min(std::sqrt(least[static_cast<std::size_t>(x)]), static_cast<float>(most));
    }
    return out;
}

// How much of a pixel lies nearer than `width` to the edge, `distance` px away.
float within(double width, float distance) {
    return clamp01(static_cast<float>(width) + 0.5f - distance);
}

// The paint carried out by the solid part of a shadow or glow, as solid as the paint it comes from, then softened.
Coverage softPaint(const Coverage& paint, const Coverage& shape, const QRect& want, const Soft& s) {
    const int reach = boxReach(s.soft);
    const QRect from = want.adjusted(-reach, -reach, reach, reach);
    Coverage base = part(paint, from);
    if (s.solid > 0.0) {
        const Grid<float> away = distances(shape, from, s.solid + kEdgeMargin, true);
        const Coverage solidity = extreme(paint, from, static_cast<int>(std::ceil(s.solid)), true);
        for (std::size_t i = 0; i < base.v.size(); ++i)
            base.v[i] = std::max(base.v[i], rounded(within(s.solid, away.v[i]) * static_cast<float>(solidity.v[i])));
    }
    return softened(std::move(base), s.soft);
}

// What lies round the shape, carried in and softened: an inner shadow or glow before it is moved.
Coverage softSurround(const Coverage& shape, const QRect& want, const Soft& s) {
    const int reach = boxReach(s.soft);
    const QRect from = want.adjusted(-reach, -reach, reach, reach);
    Coverage base = part(shape, from);
    for (std::uint16_t& v : base.v)
        v = static_cast<std::uint16_t>(kChannelOne - v);
    if (s.solid > 0.0) {
        const Grid<float> inside = distances(shape, from, s.solid + kEdgeMargin, false);
        for (std::size_t i = 0; i < base.v.size(); ++i)
            base.v[i] = std::max(base.v[i], rounded(within(s.solid, inside.v[i]) * kOne));
    }
    return softened(std::move(base), s.soft);
}

// Where a shadow at `want` is read, its offset taken back: whole pixels and the part of one left over.
struct Shift {
    QPoint whole;
    float x, y;
    QRect from;
};

Shift shiftOf(const LayerStyles::Shadow& s, const QRect& want, double block) {
    const QPoint by = shadowOffset(s);
    const double dx = -by.x() / block, dy = -by.y() / block;
    const QPoint whole(static_cast<int>(std::floor(dx)), static_cast<int>(std::floor(dy)));
    const float x = static_cast<float>(dx - whole.x()), y = static_cast<float>(dy - whole.y());
    return {whole, x, y, want.translated(whole).adjusted(0, 0, x > 0.0f ? 1 : 0, y > 0.0f ? 1 : 0)};
}

Coverage moved(const Coverage& in, const QRect& want, const Shift& by) {
    Coverage out(want);
    const int right = by.x > 0.0f ? 1 : 0, under = by.y > 0.0f ? 1 : 0;
    for (int y = want.top(); y <= want.bottom(); ++y) {
        const std::uint16_t* a = in.at(want.left() + by.whole.x(), y + by.whole.y());
        const std::uint16_t* b = in.at(want.left() + by.whole.x(), y + by.whole.y() + under);
        std::uint16_t* d = out.row(y);
        for (int x = 0; x < want.width(); ++x) {
            const float top = static_cast<float>(a[x]) * (1.0f - by.x) + static_cast<float>(a[x + right]) * by.x;
            const float bottom = static_cast<float>(b[x]) * (1.0f - by.x) + static_cast<float>(b[x + right]) * by.x;
            d[x] = rounded(top * (1.0f - by.y) + bottom * by.y);
        }
    }
    return out;
}

bool isClear(const Coverage& c) {
    return std::ranges::all_of(c.v, [](std::uint16_t v) { return v == 0; });
}

// Multiplies by a share of 0 to 1 a pixel and by an opacity in %.
void scale(Coverage& c, const Grid<float>* share, int opacity) {
    const float all = static_cast<float>(opacity) / static_cast<float>(LayerStyles::kMostPercent);
    for (std::size_t i = 0; i < c.v.size(); ++i)
        c.v[i] = rounded(static_cast<float>(c.v[i]) * (share ? share->v[i] * all : all));
}

// A bevel's height over `want`, 0 to 1 of its rise.
Coverage heightOf(const LayerStyles& s, const Coverage& shape, const QRect& want, const BevelWidths& w, double block) {
    std::optional<Grid<float>> out, in;
    if (w.outside > 0.0)
        out = distances(shape, want, w.outside, true);
    if (w.inside > 0.0)
        in = distances(shape, want, w.inside, false);
    const StrokeWidths band = widthsOf(s.stroke, block);
    const float size = static_cast<float>(w.rise);
    Coverage height(want);
    for (std::size_t i = 0; i < height.v.size(); ++i) {
        const float beyond = out ? out->v[i] : 0.0f, within = in ? in->v[i] : 0.0f;
        float h = 0.0f;
        switch (s.bevel.style) {
        case LayerStyles::BevelStyle::Outer: h = 1.0f - beyond / size; break;
        case LayerStyles::BevelStyle::Inner: h = within / size; break;
        case LayerStyles::BevelStyle::Emboss: h = 0.5f + (within - beyond) / size; break;
        case LayerStyles::BevelStyle::PillowEmboss: h = (within + beyond) / size; break;
        case LayerStyles::BevelStyle::StrokeEmboss:  // from the nearer of the stroke's two edges
            h = std::min(static_cast<float>(band.outside) - beyond + within, static_cast<float>(band.inside) - within + beyond) / size;
            break;
        }
        height.v[i] = rounded(clamp01(h) * kOne);
    }
    return height;
}

struct Shading {
    Coverage light, dark;
};

// How much lighter and darker than a flat surface each pixel of a bevel is lit.
Shading shadingOf(const LayerStyles& s, const Coverage& shape, const QRect& want, double block) {
    const LayerStyles::Bevel& b = s.bevel;
    const BevelWidths widths = widthsOf(s, block);
    const double soft = heightSoftness(b, widths.rise), soften = b.soften / block;
    const int softness = boxReach(soft), after = boxReach(soften);
    const QRect lit = want.adjusted(-after, -after, after, after);
    const QRect slopes = lit.adjusted(-kEdgeMargin, -kEdgeMargin, kEdgeMargin, kEdgeMargin);
    const Coverage height = softened(heightOf(s, shape, slopes.adjusted(-softness, -softness, softness, softness), widths, block), soft);
    // A height difference over two pixels as a slope.
    const float steep = static_cast<float>(widths.rise * (b.depth / 100.0) * (b.down ? -0.5 : 0.5)) * kChannelToFloat;
    const double angle = radians(b.light.angle), altitude = radians(b.altitude);
    const float up = static_cast<float>(maths::sin(altitude)), along = static_cast<float>(maths::cos(altitude));
    const float lx = static_cast<float>(maths::cos(angle)) * along, ly = -static_cast<float>(maths::sin(angle)) * along;
    const float lighter = 1.0f / (1.0f + kLeastHeadroom - up), darker = 1.0f / (up + kDarkestSlope);
    Shading out{Coverage(lit), Coverage(lit)};
    for (int y = lit.top(); y <= lit.bottom(); ++y) {
        const std::uint16_t* h = height.at(lit.left(), y);
        const std::uint16_t* above = height.at(lit.left(), y - 1);
        const std::uint16_t* below = height.at(lit.left(), y + 1);
        std::uint16_t* l = out.light.row(y);
        std::uint16_t* d = out.dark.row(y);
        for (int x = 0; x < lit.width(); ++x) {
            const float gx = static_cast<float>(static_cast<int>(h[x - 1]) - static_cast<int>(h[x + 1])) * steep;
            const float gy = static_cast<float>(static_cast<int>(above[x]) - static_cast<int>(below[x])) * steep;
            const float shade = (gx * lx + gy * ly + up) / std::sqrt(gx * gx + gy * gy + 1.0f) - up;
            l[x] = rounded(clamp01(shade * lighter) * kOne);
            d[x] = rounded(clamp01(-shade * darker) * kOne);
        }
    }
    out.light = softened(std::move(out.light), soften);
    out.dark = softened(std::move(out.dark), soften);
    return out;
}

// How the paint, its shape and the stroke share each pixel.
//
// With shape h, paint of solidity a, and a stroke covering C of the shape's inside: the finished pixel should hold C h of stroke,
// a (1 - C) of paint, and what lies below the layer in the rest, the styles under the paint in only (1 - h) of it, the part the shape
// leaves bare. Laid one over another, each covers what came before by its own solidity, so what is laid earlier is made stronger by
// just that much: the paint keeps (1 - C) / (1 - C h) of itself, and a style under it (1 - h) / ((1 - a kept) (1 - C h)).
struct Shares {
    Grid<float> under;  // of the styles laid before the paint
    Grid<float> bare;  // 1 - h
    Grid<float> inside;  // how solid the paint and the stroke over it are together
};

// Paint in another mode than Normal (`paintCovers` false) mixes with what is below it and covers nothing, so it asks for nothing more.
Shares sharesOf(const Coverage& paint, const Coverage& shape, const QRect& want, bool paintCovers, const Coverage* strokeOver,
                const Coverage* paintHidden) {
    Shares out{Grid<float>(want), Grid<float>(want), Grid<float>(want)};
    std::size_t i = 0;
    for (int y = want.top(); y <= want.bottom(); ++y) {
        const std::uint16_t* a = paint.at(want.left(), y);
        const std::uint16_t* h = shape.at(want.left(), y);
        for (int x = 0; x < want.width(); ++x, ++i) {
            const float kept = paintHidden ? 1.0f - static_cast<float>(paintHidden->v[i]) * kChannelToFloat : 1.0f;
            const float over = strokeOver && paintHidden ? static_cast<float>(strokeOver->v[i]) * kChannelToFloat : 0.0f;
            const float clear = 1.0f - static_cast<float>(a[x]) * kChannelToFloat * kept;
            const float through = (paintCovers ? clear : 1.0f) * (1.0f - over);
            const float bare = static_cast<float>(kChannelOne - h[x]) * kChannelToFloat;
            out.bare.v[i] = bare;
            out.inside.v[i] = 1.0f - clear * (1.0f - over);
            out.under.v[i] = bare <= 0.0f ? 0.0f : std::min(bare / std::max(through, bare), 1.0f);
        }
    }
    return out;
}

}

std::int64_t StyleTile::bytes() const {
    std::int64_t n = 0;
    for (const std::vector<std::uint16_t>& plane : planes)
        n += static_cast<std::int64_t>(plane.size() * sizeof(std::uint16_t));
    return n;
}

QMargins readsAt(const LayerStyles& s, int level) {
    const double block = 1 << level;
    const int shape = shapeReach(block);
    QMargins r;
    if (!s.shows())
        return r;
    if (shadowShows(s.dropShadow) || glowShows(s.outerGlow) || strokeShows(s) || bevelShows(s))
        r = evenly(shape);  // whether the paint covers them
    if (shadowShows(s.dropShadow))
        r = united(r, shadowReads(s.dropShadow, block) + evenly(s.dropShadow.spread > 0 ? shape : 0));
    if (shadowShows(s.innerShadow))
        r = united(r, shadowReads(s.innerShadow, block) + evenly(shape));
    for (const LayerStyles::Glow* g : {&s.outerGlow, &s.innerGlow})
        if (glowShows(*g))
            r = united(r, evenly(softReach(softOf(g->size, g->spread, block)) + shape));
    if (strokeShows(s)) {
        const StrokeWidths w = widthsOf(s.stroke, block);
        r = united(r, evenly(static_cast<int>(std::ceil(std::max(w.outside, w.inside))) + shape + kDistanceMargin));
    }
    if (bevelShows(s)) {
        const BevelWidths w = widthsOf(s, block);
        r = united(r, evenly(static_cast<int>(std::ceil(std::max(w.outside, w.inside))) + boxReach(heightSoftness(s.bevel, w.rise)) +
                             boxReach(s.bevel.soften / block) + shape + kDistanceMargin));
    }
    return r;
}

std::vector<StyleTilePtr> makeTiles(const LayerStyles& s, int level, const Coverage& paint, bool paintCovers,
                                    const std::vector<TileCoord>& coords) {
    const int side = kT >> level;
    const double block = 1 << level;
    std::vector<StyleTilePtr> out(coords.size());
    // A pattern alone: nothing here is made of the paint's edges, so nothing was read round the tiles to find them in.
    if (readsAt(s, level).isNull())
        return out;
    const auto [least, most] = std::ranges::minmax(paint.v);
    // No paint near, or nothing but solid paint: no edge for a style to show at. A glow from the center is at its fullest there.
    const bool fromCenter = glowShows(s.innerGlow) && s.innerGlow.source == LayerStyles::GlowSource::Center;
    if (most == 0 || (least == kChannelOne && !fromCenter))
        return out;
    QRect want;
    for (const TileCoord c : coords)
        want |= QRect(c.x * side, c.y * side, side, side);
    const int reach = shapeReach(block);
    const Coverage shape = shapeOf(paint, paint.rect.adjusted(reach, reach, -reach, -reach), block);

    std::array<Coverage, kPlanes> planes;
    if (strokeShows(s)) {
        const StrokeWidths w = widthsOf(s.stroke, block);
        const float opacity = static_cast<float>(s.stroke.paint.opacity) / static_cast<float>(LayerStyles::kMostPercent);
        if (w.outside > 0.0) {
            const Grid<float> away = distances(shape, want, w.outside + kEdgeMargin, true);
            Coverage& under = planes[StrokeUnderPlane] = Coverage(want);
            for (std::size_t i = 0; i < under.v.size(); ++i)
                under.v[i] = rounded(within(w.outside, away.v[i]) * opacity * kOne);
        }
        if (w.inside > 0.0) {
            const Grid<float> inside = distances(shape, want, w.inside + kEdgeMargin, false);
            const Coverage covered = part(shape, want);
            Coverage& over = planes[StrokeOverPlane] = Coverage(want);
            // Another mode mixes with the paint, which so has to stay.
            const bool hides = s.stroke.paint.mode == BlendMode::Normal;
            if (hides)
                planes[PaintHiddenPlane] = Coverage(want);
            for (std::size_t i = 0; i < over.v.size(); ++i) {
                const float stroke = within(w.inside, inside.v[i]) * opacity;
                const float laid = stroke * static_cast<float>(covered.v[i]) * kChannelToFloat;
                over.v[i] = rounded(laid * kOne);
                if (hides)
                    planes[PaintHiddenPlane].v[i] = rounded((1.0f - (laid < 1.0f ? (1.0f - stroke) / (1.0f - laid) : 0.0f)) * kOne);
            }
        }
    }
    const auto ifMade = [&](Plane p) { return planes[p].v.empty() ? nullptr : &planes[p]; };
    const Shares shares = sharesOf(paint, shape, want, paintCovers, ifMade(StrokeOverPlane), ifMade(PaintHiddenPlane));
    const bool anyUnder = std::ranges::any_of(shares.under.v, [](float v) { return v > 0.0f; });
    if (!anyUnder)
        planes[StrokeUnderPlane] = {};
    else if (ifMade(StrokeUnderPlane))
        scale(planes[StrokeUnderPlane], &shares.under, LayerStyles::kMostPercent);
    if (shadowShows(s.dropShadow) && anyUnder) {
        const Shift by = shiftOf(s.dropShadow, want, block);
        planes[DropShadowPlane] = moved(softPaint(paint, shape, by.from, softOf(s.dropShadow.size, s.dropShadow.spread, block)), want, by);
        scale(planes[DropShadowPlane], &shares.under, s.dropShadow.paint.opacity);
    }
    if (glowShows(s.outerGlow) && anyUnder) {
        planes[OuterGlowPlane] = softPaint(paint, shape, want, softOf(s.outerGlow.size, s.outerGlow.spread, block));
        scale(planes[OuterGlowPlane], &shares.under, s.outerGlow.paint.opacity);
    }
    if (glowShows(s.innerGlow)) {
        Coverage& glow = planes[InnerGlowPlane] = softSurround(shape, want, softOf(s.innerGlow.size, s.innerGlow.spread, block));
        if (s.innerGlow.source == LayerStyles::GlowSource::Center)
            for (std::uint16_t& v : glow.v)
                v = static_cast<std::uint16_t>(kChannelOne - v);
        scale(glow, nullptr, s.innerGlow.paint.opacity);
    }
    if (shadowShows(s.innerShadow)) {
        const Shift by = shiftOf(s.innerShadow, want, block);
        planes[InnerShadowPlane] = moved(softSurround(shape, by.from, softOf(s.innerShadow.size, s.innerShadow.spread, block)), want, by);
        scale(planes[InnerShadowPlane], nullptr, s.innerShadow.paint.opacity);
    }
    if (bevelShows(s)) {
        Shading shading = shadingOf(s, shape, want, block);
        Grid<float> on(want);
        const bool stroke = s.bevel.style == LayerStyles::BevelStyle::StrokeEmboss;
        const bool inside = s.bevel.style != LayerStyles::BevelStyle::Outer, outside = s.bevel.style != LayerStyles::BevelStyle::Inner;
        const Coverage *under = ifMade(StrokeUnderPlane), *over = ifMade(StrokeOverPlane);
        for (std::size_t i = 0; i < on.v.size(); ++i)
            on.v[i] = stroke ? clamp01(static_cast<float>((under ? under->v[i] : 0) + (over ? over->v[i] : 0)) * kChannelToFloat)
                             : clamp01((inside ? shares.inside.v[i] : 0.0f) + (outside ? shares.bare.v[i] : 0.0f));
        planes[BevelLightPlane] = std::move(shading.light);
        scale(planes[BevelLightPlane], &on, s.bevel.highlight.opacity);
        planes[BevelDarkPlane] = std::move(shading.dark);
        scale(planes[BevelDarkPlane], &on, s.bevel.shade.opacity);
    }
    for (std::size_t c = 0; c < coords.size(); ++c) {
        const QRect own(coords[c].x * side, coords[c].y * side, side, side);
        // The styles on the paint show only with paint under them.
        const bool painted = !isClear(part(paint, own));
        auto tile = std::make_shared<StyleTile>();
        bool any = false;
        for (std::size_t p = 0; p < kPlanes; ++p) {
            if (planes[p].v.empty() || (!painted && (p == InnerGlowPlane || p == InnerShadowPlane || p == PaintHiddenPlane)))
                continue;
            Coverage plane = part(planes[p], own);
            if (isClear(plane))
                continue;
            tile->planes[p] = std::move(plane.v);
            any = true;
        }
        if (any)
            out[c] = std::move(tile);
    }
    return out;
}

namespace {

// The picture's pixels one drawn pixel covers along a row or column, and each one's share.
struct Reads {
    std::vector<int> at;
    std::vector<float> share;
};

// Each drawn pixel is the average of what it covers in the picture, at least one whole pixel of it: enlarged, that mixes neighbours
// evenly; shrunk, it leaves nothing out; at 100 % it is the pixel itself.
std::vector<Reads> readsAlong(int first, int count, double step, double offset, int size) {
    std::vector<Reads> out(static_cast<std::size_t>(count));
    const double width = std::max(step, 1.0);
    for (int i = 0; i < count; ++i) {
        const double from = (first + i + 0.5) * step - offset - width / 2.0, to = from + width;
        Reads& r = out[static_cast<std::size_t>(i)];
        for (int p = static_cast<int>(std::floor(from)); p < to; ++p) {
            const double covered = std::min(to, p + 1.0) - std::max(from, static_cast<double>(p));
            if (covered <= 0.0)
                continue;
            r.at.push_back(((p % size) + size) % size);
            r.share.push_back(static_cast<float>(covered / width));
        }
    }
    return out;
}

}

std::vector<std::uint8_t> patternTile(const LayerStyles::Pattern& pattern, int level, TileCoord at) {
    const int side = kT >> level;
    const QImage& picture = pattern.picture->image;
    const double shrink = 100.0 / pattern.scale;
    const double step = (1 << level) * shrink;  // the picture's pixels to a drawn one
    const std::vector<Reads> xs = readsAlong(at.x * side, side, step, pattern.offset.x() * shrink, picture.width());
    const std::vector<Reads> ys = readsAlong(at.y * side, side, step, pattern.offset.y() * shrink, picture.height());
    std::vector<std::uint8_t> out(static_cast<std::size_t>(side) * static_cast<std::size_t>(side) * 4);
    std::vector<float> line(static_cast<std::size_t>(side) * 4);
    std::vector<float> across(static_cast<std::size_t>(side) * 4);
    int held = -1;  // the row `across` holds: enlarged, many drawn rows read the same one
    for (int y = 0; y < side; ++y) {
        std::ranges::fill(line, 0.0f);
        const Reads& rows = ys[static_cast<std::size_t>(y)];
        for (std::size_t r = 0; r < rows.at.size(); ++r) {
            if (rows.at[r] != held) {
                held = rows.at[r];
                const uchar* s = picture.constScanLine(held);
                for (int x = 0; x < side; ++x) {
                    const Reads& columns = xs[static_cast<std::size_t>(x)];
                    float* d = across.data() + static_cast<std::ptrdiff_t>(x) * 4;
                    std::fill(d, d + 4, 0.0f);
                    for (std::size_t c = 0; c < columns.at.size(); ++c) {
                        const uchar* p = s + columns.at[c] * 4;
                        const float share = columns.share[c], solid = share * static_cast<float>(p[3]) * (1.0f / 255.0f);
                        for (int channel = 0; channel < 3; ++channel)
                            d[channel] += static_cast<float>(p[channel]) * solid;
                        d[3] += static_cast<float>(p[3]) * share;
                    }
                }
            }
            for (std::size_t i = 0; i < line.size(); ++i)
                line[i] += across[i] * rows.share[r];
        }
        for (std::size_t i = 0; i < line.size(); ++i)
            out[static_cast<std::size_t>(y) * line.size() + i] = static_cast<std::uint8_t>(static_cast<int>(line[i] + 0.5f));
    }
    return out;
}

}

}
