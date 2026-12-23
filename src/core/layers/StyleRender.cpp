#include "core/layers/StyleRender.h"

#include "core/layers/BlendOps.h"
#include "core/util/WorkerPool.h"

#include <algorithm>
#include <unordered_set>

// Every named value here: docs/brush-engine/layer-styles.md.
namespace doodlebold::styles {

namespace {

constexpr int kT = Tile::kSize;

// Tiles are made this many px of the picture a side together: what they read round them is read, and softened, once for them all. Wider
// makes fewer, larger jobs, which a stroke's few tiles would leave to one core.
constexpr int kCellPixels = 256;

int floorDiv(int a, int b) {
    return a >= 0 ? a / b : -((-a + b - 1) / b);
}

// A folder's shape in one tile, as solid as its layers are together.
using ShapeTile = std::vector<std::uint16_t>;

template <typename F> void forTilesOf(const QRect& r, int side, const F& f) {
    for (int ty = floorDiv(r.top(), side); ty <= floorDiv(r.bottom(), side); ++ty)
        for (int tx = floorDiv(r.left(), side); tx <= floorDiv(r.right(), side); ++tx)
            f(TileCoord{tx, ty});
}

QRect pictureRect(TileCoord at, int side) {
    return QRect(at.x * side, at.y * side, side, side);
}

// Reads a tile's values, each the average of its block, into the part of `out` it covers.
template <typename Value> void readBlocks(const Value& value, TileCoord at, int level, const QRect& wanted, Coverage& out) {
    const int side = kT >> level, block = 1 << level;
    for (int y = wanted.top(); y <= wanted.bottom(); ++y) {
        std::uint16_t* d = out.row(y) + (wanted.left() - out.rect.left());
        const int top = (y - at.y * side) * block, first = (wanted.left() - at.x * side) * block;
        for (int x = 0; x < wanted.width(); ++x) {
            std::uint32_t sum = 0;
            for (int by = 0; by < block; ++by)
                for (int bx = 0; bx < block; ++bx)
                    sum += value((top + by) * kT + first + x * block + bx);
            d[x] = static_cast<std::uint16_t>((sum + static_cast<std::uint32_t>(block * block / 2)) >> (2 * level));
        }
    }
}

}

const Drawn* StyleFrame::find(const LayerNode& n, int tx, int ty) const {
    const auto layer = byLayer.find(&n);
    if (layer == byLayer.end())
        return nullptr;
    const auto tile = layer->second.find(TileCoord{tx, ty});
    return tile == layer->second.end() ? nullptr : &tile->second;
}

std::size_t StyleCache::KeyHash::operator()(const Key& k) const {
    constexpr std::size_t kMix = 0x9e3779b97f4a7c15ULL;  // the golden ratio's bits: spreads small numbers over the whole range
    std::size_t h = TileCoordHash{}(k.at);
    h = h * kMix + std::hash<LayerId>{}(k.layer);
    return h * kMix + static_cast<std::size_t>(k.level) * 3 + static_cast<std::size_t>(k.kind);
}

void StyleCache::clear() {
    m_entries.clear();
    m_folders.clear();
    m_bytes = 0;
}

void StyleCache::keep(const Key& key, Entry entry) {
    entry.used = m_picture;
    entry.bytes += static_cast<std::int64_t>(sizeof(Entry) + entry.from.size() * sizeof(entry.from.front()));
    Entry& slot = m_entries[key];
    m_bytes += entry.bytes - slot.bytes;
    slot = std::move(entry);
}

void StyleCache::trim() {
    if (m_bytes <= m_limit)
        return;
    std::vector<std::pair<std::uint64_t, Key>> oldest;
    oldest.reserve(m_entries.size());
    for (const auto& [key, entry] : m_entries)
        oldest.emplace_back(entry.used, key);
    std::ranges::sort(oldest, {}, [](const auto& e) { return e.first; });
    for (const auto& [used, key] : oldest) {
        const auto e = m_entries.find(key);
        m_bytes -= e->second.bytes;
        m_entries.erase(e);
        if (m_bytes <= m_limit)
            return;
    }
}

bool anyShown(const std::vector<LayerNode>& nodes) {
    return std::ranges::any_of(nodes,
                               [](const LayerNode& n) { return n.props.styles.shows() || (!n.children.empty() && anyShown(n.children)); });
}

// Makes one picture's style tiles: the layers inside a folder before the folder, whose shape they are part of.
class Preparer {
public:
    Preparer(int level, const StrokeBlocks& stroke, const FolderPicture& folderPicture, StyleCache* cache)
        : m_level(level), m_side(kT >> level), m_stroke(stroke), m_folderPicture(folderPicture), m_cache(cache) {
        if (m_cache)
            ++m_cache->m_picture;
    }

    StyleFrame made(const std::vector<LayerNode>& nodes, const std::vector<TileCoord>& tiles) {
        collect(nodes, tiles);
        for (const Styled& styled : m_styled) {
            if (styled.node->isFolder()) {
                runJobs();  // the folder's picture shows the styles inside it
                makeFolderShapes(styled);
            }
            addJobs(styled);
        }
        runJobs();
        if (m_cache)
            m_cache->trim();
        return std::move(m_frame);
    }

private:
    struct Styled {
        const LayerNode* node;
        std::vector<TileCoord> tiles;   // where its styles are drawn
        std::vector<TileCoord> around;  // and where they read its shape
    };
    struct Job {
        const Styled* styled;
        std::vector<TileCoord> coords;
        std::vector<StyleCache::MadeFrom> from;  // empty for a tile not to be kept: a running stroke's paint is in it
        std::vector<StyleTilePtr> made;
    };
    struct PatternJob {
        const LayerNode* node;
        TileCoord at;
        std::shared_ptr<const PatternTile> made;
    };
    struct FolderShape {
        std::shared_ptr<const ShapeTile> tile;  // null: nothing there
        bool stroke = false;  // a running stroke's paint is in it
    };
    using Shapes = std::unordered_map<TileCoord, FolderShape, TileCoordHash>;

    QRect window(TileCoord at, const LayerStyles& styles) const { return pictureRect(at, m_side).marginsAdded(readsAt(styles, m_level)); }

    void collect(const std::vector<LayerNode>& nodes, const std::vector<TileCoord>& tiles) {
        bool baseShown = true;
        for (std::size_t i = 0; i < nodes.size(); ++i) {
            const LayerNode& n = nodes[i];
            const bool shown = n.props.visible && n.props.opacity > 0;
            if (!n.props.clipping || i == 0)
                baseShown = shown;
            if (!shown || !baseShown)
                continue;
            if (!n.props.styles.shows()) {
                if (n.isFolder())
                    collect(n.children, tiles);
                continue;
            }
            Styled styled{&n, tiles, {}};
            std::unordered_set<TileCoord, TileCoordHash> around;
            for (const TileCoord t : tiles)
                forTilesOf(window(t, *n.props.styles), m_side, [&](TileCoord c) { around.insert(c); });
            styled.around.assign(around.begin(), around.end());
            if (n.isFolder())
                collect(n.children, styled.around);
            m_styled.push_back(std::move(styled));
        }
    }

    const std::vector<float>* strokeAt(const LayerNode& n, TileCoord at) const {
        if (!m_stroke.blocks || n.props.id != m_stroke.layer)
            return nullptr;
        const auto found = m_stroke.blocks->find(at);
        return found == m_stroke.blocks->end() ? nullptr : &found->second;
    }

    // Everything a folder's picture is made of at a tile; false when a running stroke's paint is among it.
    bool contentsOf(const LayerNode& folder, TileCoord at, StyleCache::MadeFrom& out) const {
        for (const LayerNode& n : folder.children) {
            if (!n.props.visible)
                continue;
            if (strokeAt(n, at))
                return false;
            if (n.isFolder() && !contentsOf(n, at, out))
                return false;
            if (!n.isFolder())
                out.push_back(n.pixels.tileShared(at.x, at.y));
            if (const SelectionMask* mask = n.activeMask())
                out.push_back(mask->tileShared(at.x, at.y));
            if (n.props.styles.shows()) {
                const Drawn* drawn = m_frame.find(n, at.x, at.y);
                out.push_back(drawn ? drawn->style : nullptr);
                out.push_back(drawn ? drawn->pattern : nullptr);
            }
        }
        return true;
    }

    static void propsWithin(const LayerNode& folder, std::vector<LayerProps>& out) {
        for (const LayerNode& n : folder.children) {
            if (!n.props.visible)
                continue;
            out.push_back(n.props);
            propsWithin(n, out);
        }
    }

    std::shared_ptr<const std::vector<LayerProps>> propsOf(const LayerNode& folder) {
        std::vector<LayerProps> props;
        propsWithin(folder, props);
        auto& kept = m_cache->m_folders[folder.props.id];
        if (!kept || *kept != props)
            kept = std::make_shared<const std::vector<LayerProps>>(std::move(props));
        return kept;
    }

    void makeFolderShapes(const Styled& styled) {
        const LayerNode& folder = *styled.node;
        Shapes& shapes = m_shapes[&folder];
        const auto props = m_cache ? propsOf(folder) : nullptr;
        struct Missing {
            TileCoord at;
            StyleCache::MadeFrom from;
            bool stroke;
            std::shared_ptr<const ShapeTile> made;
        };
        std::vector<Missing> missing;
        for (const TileCoord at : styled.around) {
            StyleCache::MadeFrom from{props};
            const bool stroke = !contentsOf(folder, at, from);
            if (!stroke)
                if (StyleCache::Entry* e = kept(folder, StyleCache::Kind::FolderShape, at); e && e->from == from) {
                    e->used = m_cache->m_picture;
                    shapes[at] = {std::static_pointer_cast<const ShapeTile>(e->tile), false};
                    continue;
                }
            missing.push_back({at, std::move(from), stroke, nullptr});
        }
        WorkerPool::shared().run(static_cast<int>(missing.size()), [&](int i) {
            Missing& m = missing[static_cast<std::size_t>(i)];
            std::vector<float> picture;
            if (!m_folderPicture(folder, m.at, m_frame, picture))
                return;
            auto shape = std::make_shared<ShapeTile>(picture.size() / 4);
            for (std::size_t p = 0; p < shape->size(); ++p)
                (*shape)[p] = fromUnit(picture[p * 4 + 3]);
            m.made = std::move(shape);
        });
        for (Missing& m : missing) {
            shapes[m.at] = {m.made, m.stroke};
            if (!m.stroke)
                keep(folder, StyleCache::Kind::FolderShape, m.at, std::move(m.from), m.made, m.made ? byteCount(*m.made) : 0);
        }
    }

    template <typename T> static std::int64_t byteCount(const std::vector<T>& v) { return static_cast<std::int64_t>(v.size() * sizeof(T)); }

    StyleCache::Entry* kept(const LayerNode& n, StyleCache::Kind kind, TileCoord at) const {
        if (!m_cache)
            return nullptr;
        const auto e = m_cache->m_entries.find({n.props.id, m_level, kind, at});
        return e == m_cache->m_entries.end() ? nullptr : &e->second;
    }

    void keep(const LayerNode& n, StyleCache::Kind kind, TileCoord at, StyleCache::MadeFrom from, std::shared_ptr<const void> tile,
              std::int64_t bytes) {
        if (!m_cache)
            return;
        m_cache->keep({n.props.id, m_level, kind, at}, {std::move(from), n.props.styles, paintCovers(n), std::move(tile), bytes, 0});
    }

    static bool paintCovers(const LayerNode& n) { return n.props.mode == BlendMode::Normal || n.props.mode == BlendMode::PassThrough; }

    std::shared_ptr<const void> shapeKey(const LayerNode& n, TileCoord at) const {
        if (!n.isFolder())
            return n.pixels.tileShared(at.x, at.y);
        return m_shapes.at(&n).at(at).tile;
    }

    // Whether a running stroke's paint is in the layer's shape at a tile: what is made from it is not worth keeping.
    bool holdsStroke(const LayerNode& n, TileCoord at) const {
        return n.isFolder() ? m_shapes.at(&n).at(at).stroke : strokeAt(n, at) != nullptr;
    }

    void addJobs(const Styled& styled) {
        const LayerNode& n = *styled.node;
        const LayerStyles& styles = *n.props.styles;
        const SelectionMask* mask = n.activeMask();
        const int cell = std::max(1, kCellPixels / m_side);
        std::unordered_map<TileCoord, std::size_t, TileCoordHash> cells;  // each cell's job
        DrawnTiles& own = m_frame.byLayer[&n];
        const bool patterned = styles.pattern.on && styles.pattern.picture && styles.pattern.opacity > 0;
        const bool patternAlone = readsAt(styles, m_level).isNull();
        for (const TileCoord at : styled.tiles) {
            StyleCache::MadeFrom from;
            bool any = false, stroke = false;
            forTilesOf(window(at, styles), m_side, [&](TileCoord c) {
                std::shared_ptr<const void> shape = shapeKey(n, c);
                const bool here = holdsStroke(n, c);
                stroke = stroke || here;
                any = any || shape || here;
                from.push_back(std::move(shape));
                if (mask)
                    from.push_back(mask->tileShared(c.x, c.y));
            });
            if (!any)
                continue;  // no paint near enough for a style to show
            if (patterned && (shapeKey(n, at) || strokeAt(n, at)))
                addPattern(n, at, own);
            if (patternAlone)
                continue;  // nothing is made from the paint's edge
            if (!stroke)
                if (StyleCache::Entry* e = kept(n, StyleCache::Kind::Style, at);
                    e && e->from == from && e->paintCovers == paintCovers(n) && e->styles == n.props.styles) {
                    e->used = m_cache->m_picture;
                    ++m_cache->m_counts.second;
                    if (e->tile)
                        own[at].style = std::static_pointer_cast<const StyleTile>(e->tile);
                    continue;
                }
            const auto [found, isNew] = cells.try_emplace({floorDiv(at.x, cell), floorDiv(at.y, cell)}, m_jobs.size());
            if (isNew)
                m_jobs.push_back({&styled, {}, {}, {}});
            Job& job = m_jobs[found->second];
            job.coords.push_back(at);
            job.from.push_back(stroke ? StyleCache::MadeFrom{} : std::move(from));
            if (m_cache)
                ++m_cache->m_counts.first;
        }
    }

    void addPattern(const LayerNode& n, TileCoord at, DrawnTiles& own) {
        if (StyleCache::Entry* e = kept(n, StyleCache::Kind::Pattern, at); e && e->styles->pattern == n.props.styles->pattern) {
            e->used = m_cache->m_picture;
            own[at].pattern = std::static_pointer_cast<const PatternTile>(e->tile);
            return;
        }
        m_patterns.push_back({&n, at, nullptr});
    }

    void readShape(const LayerNode& n, TileCoord at, Coverage& out) const {
        const QRect wanted = pictureRect(at, m_side) & out.rect;
        const auto shareAt = [&](int x, int y) { return static_cast<std::ptrdiff_t>(y - at.y * m_side) * m_side + x - at.x * m_side; };
        if (const std::vector<float>* blocks = strokeAt(n, at)) {
            for (int y = wanted.top(); y <= wanted.bottom(); ++y)
                for (int x = wanted.left(); x <= wanted.right(); ++x)
                    out.row(y)[x - out.rect.left()] = fromUnit((*blocks)[static_cast<std::size_t>(shareAt(x, y) * 4 + 3)]);
        } else if (n.isFolder()) {
            const std::shared_ptr<const ShapeTile>& shape = m_shapes.at(&n).at(at).tile;
            if (!shape)
                return;
            for (int y = wanted.top(); y <= wanted.bottom(); ++y)
                std::copy_n(shape->data() + shareAt(wanted.left(), y), wanted.width(), out.row(y) + (wanted.left() - out.rect.left()));
        } else if (const Tile* t = n.pixels.tile(at.x, at.y)) {
            readBlocks([px = t->px.data() + 3](int i) { return px[static_cast<std::ptrdiff_t>(i) * 4]; }, at, m_level, wanted, out);
        }
    }

    void takeMask(const SelectionMask& mask, TileCoord at, Coverage& out) const {
        const QRect wanted = pictureRect(at, m_side) & out.rect;
        const SelectionTile* t = mask.tile(at.x, at.y);
        Coverage coverage(wanted);
        if (t)
            readBlocks([v = t->v.data()](int i) { return v[i]; }, at, m_level, wanted, coverage);
        for (int y = wanted.top(); y <= wanted.bottom(); ++y) {
            std::uint16_t* d = out.row(y) + (wanted.left() - out.rect.left());
            const std::uint16_t* m = coverage.row(y);
            for (int x = 0; x < wanted.width(); ++x)
                d[x] = static_cast<std::uint16_t>(mulChannel(d[x], m[x]));
        }
    }

    void make(Job& job) const {
        const LayerNode& n = *job.styled->node;
        const LayerStyles& styles = *n.props.styles;
        QRect want;
        for (const TileCoord c : job.coords)
            want |= pictureRect(c, m_side);
        Coverage paint(want.marginsAdded(readsAt(styles, m_level)));
        const SelectionMask* mask = n.activeMask();
        // A cell's corner tiles may not be wanted, nor then what lies round them: only what the wanted ones read is there.
        std::unordered_set<TileCoord, TileCoordHash> read;
        for (const TileCoord c : job.coords)
            forTilesOf(window(c, styles), m_side, [&](TileCoord at) {
                if (!read.insert(at).second)
                    return;
                readShape(n, at, paint);
                if (mask)
                    takeMask(*mask, at, paint);
            });
        job.made = makeTiles(styles, m_level, paint, paintCovers(n), job.coords);
    }

    void runJobs() {
        const int tiles = static_cast<int>(m_jobs.size());
        WorkerPool::shared().run(tiles + static_cast<int>(m_patterns.size()), [&](int i) {
            if (i < tiles) {
                make(m_jobs[static_cast<std::size_t>(i)]);
                return;
            }
            PatternJob& p = m_patterns[static_cast<std::size_t>(i - tiles)];
            p.made = std::make_shared<const PatternTile>(patternTile(p.node->props.styles->pattern, m_level, p.at));
        });
        for (Job& job : m_jobs) {
            const LayerNode& n = *job.styled->node;
            for (std::size_t i = 0; i < job.coords.size(); ++i) {
                if (job.made[i])
                    m_frame.byLayer[&n][job.coords[i]].style = job.made[i];
                if (!job.from[i].empty())
                    keep(n, StyleCache::Kind::Style, job.coords[i], std::move(job.from[i]), job.made[i],
                         job.made[i] ? job.made[i]->bytes() : 0);
            }
        }
        for (PatternJob& p : m_patterns) {
            m_frame.byLayer[p.node][p.at].pattern = p.made;
            keep(*p.node, StyleCache::Kind::Pattern, p.at, {}, p.made, byteCount(*p.made));
        }
        m_jobs.clear();
        m_patterns.clear();
    }

    const int m_level, m_side;
    const StrokeBlocks m_stroke;
    const FolderPicture& m_folderPicture;
    StyleCache* const m_cache;
    std::vector<Styled> m_styled;  // the layers inside a folder before it
    std::vector<Job> m_jobs;
    std::vector<PatternJob> m_patterns;
    std::unordered_map<const LayerNode*, Shapes> m_shapes;
    StyleFrame m_frame;
};

StyleFrame prepare(const std::vector<LayerNode>& nodes, const std::vector<TileCoord>& tiles, int level, const StrokeBlocks& stroke,
                   const FolderPicture& folderPicture, StyleCache* cache) {
    return Preparer(level, stroke, folderPicture, cache).made(nodes, tiles);
}

namespace {

struct Colour {
    float r, g, b;
};

Colour colourOf(QRgb c) {
    return {static_cast<float>(fromUnorm8(qRed(c))) * kChannelToFloat, static_cast<float>(fromUnorm8(qGreen(c))) * kChannelToFloat,
            static_cast<float>(fromUnorm8(qBlue(c))) * kChannelToFloat};
}

// blend::blendSpan and blend::clipSpan for one colour, plain, at a coverage a pixel. In the three modes the styles start in, their
// formulas come down to what follows, with no division and nothing to choose between, so the compiler works on eight numbers at a time:
// all seven styles took most of a frame before (docs/brush-engine/layer-styles.md). The other modes go through a span of their own.
// `At` gives a pixel's channel of colour and its solidity.

// A mode of these three, as what a channel of the colour takes from and adds to the backdrop's, for a solidity k: with backdrop d of
// solidity b, both premultiplied, Normal gives d (1 - k) + s k, Multiply d (1 - k + k s) + s k (1 - b), Screen d + s k (1 - d).
enum class Quick {
    None,
    Normal,
    Multiply,
    Screen
};

Quick quickOf(BlendMode mode) {
    switch (mode) {
    case BlendMode::Normal: return Quick::Normal;
    case BlendMode::Multiply: return Quick::Multiply;
    case BlendMode::Screen: return Quick::Screen;
    default: return Quick::None;
    }
}

template <Quick mode> inline float over(float d, float b, float sk, float k) {
    if constexpr (mode == Quick::Normal)
        return d * (1.0f - k) + sk;
    else if constexpr (mode == Quick::Multiply)
        return d * (1.0f - k + sk) + sk * (1.0f - b);
    else
        return d + sk * (1.0f - d);
}

// The same on a base that keeps its solidity b, blended as if it were solid there (blend::clipSpan).
template <Quick mode> inline float onto(float d, float b, float sk, float k) {
    if constexpr (mode == Quick::Normal)
        return d * (1.0f - k) + sk * b;
    else if constexpr (mode == Quick::Multiply)
        return d * (1.0f - k + sk);
    else
        return d + sk * (b - d);
}

template <Quick mode, bool clipped> void layFlat(const Colour& c, const std::uint16_t* plane, float amount, float* d, int n) {
    const float share = amount * kChannelToFloat;
    for (int i = 0; i < n; ++i, d += 4) {
        const float k = static_cast<float>(plane[i]) * share, b = d[3];
        if constexpr (clipped) {
            d[0] = onto<mode>(d[0], b, c.r * k, k);
            d[1] = onto<mode>(d[1], b, c.g * k, k);
            d[2] = onto<mode>(d[2], b, c.b * k, k);
        } else {
            d[0] = over<mode>(d[0], b, c.r * k, k);
            d[1] = over<mode>(d[1], b, c.g * k, k);
            d[2] = over<mode>(d[2], b, c.b * k, k);
            d[3] = k + b * (1.0f - k);
        }
    }
}

template <bool clipped>
void layColour(const LayerStyles::Paint& paint, const std::vector<std::uint16_t>& plane, float amount, float* below, int n) {
    if (plane.empty())
        return;
    const Colour c = colourOf(paint.colour);
    switch (quickOf(paint.mode)) {
    case Quick::Normal: layFlat<Quick::Normal, clipped>(c, plane.data(), amount, below, n); return;
    case Quick::Multiply: layFlat<Quick::Multiply, clipped>(c, plane.data(), amount, below, n); return;
    case Quick::Screen: layFlat<Quick::Screen, clipped>(c, plane.data(), amount, below, n); return;
    case Quick::None: break;
    }
    std::vector<float> flat(static_cast<std::size_t>(n) * 4);
    for (int i = 0; i < n; ++i) {
        const float k = static_cast<float>(plane[static_cast<std::size_t>(i)]) * (amount * kChannelToFloat);
        float* p = flat.data() + static_cast<std::ptrdiff_t>(i) * 4;
        p[0] = c.r * k, p[1] = c.g * k, p[2] = c.b * k, p[3] = k;
    }
    if constexpr (clipped)
        blend::clipSpan(paint.mode, flat.data(), 1.0f, nullptr, below, n);
    else
        blend::blendSpan(paint.mode, flat.data(), 1.0f, below, n);
}

template <Quick mode> void layPicture(const std::uint8_t* picture, float opacity, float* d, int n) {
    const float share = opacity / 255.0f;
    for (int i = 0; i < n; ++i, d += 4, picture += 4) {
        const float k = static_cast<float>(picture[3]) * share, b = d[3];
        d[0] = onto<mode>(d[0], b, static_cast<float>(picture[0]) * share, k);
        d[1] = onto<mode>(d[1], b, static_cast<float>(picture[1]) * share, k);
        d[2] = onto<mode>(d[2], b, static_cast<float>(picture[2]) * share, k);
    }
}

// The paint gives way to a stroke laid over it (PaintHiddenPlane).
void hidePaint(const std::vector<std::uint16_t>& hidden, float* content, int n) {
    if (hidden.empty())
        return;
    for (int i = 0; i < n; ++i, content += 4) {
        const float left = 1.0f - static_cast<float>(hidden[static_cast<std::size_t>(i)]) * kChannelToFloat;
        for (int c = 0; c < 4; ++c)
            content[c] *= left;
    }
}

}

void layPattern(const LayerStyles& styles, const Drawn& drawn, float* content, int pixels) {
    if (!drawn.pattern)
        return;
    const float opacity = static_cast<float>(styles.pattern.opacity) / static_cast<float>(LayerStyles::kMostPercent);
    switch (quickOf(styles.pattern.mode)) {
    case Quick::Normal: layPicture<Quick::Normal>(drawn.pattern->data(), opacity, content, pixels); return;
    case Quick::Multiply: layPicture<Quick::Multiply>(drawn.pattern->data(), opacity, content, pixels); return;
    case Quick::Screen: layPicture<Quick::Screen>(drawn.pattern->data(), opacity, content, pixels); return;
    case Quick::None: break;
    }
    std::vector<float> picture(drawn.pattern->size());
    for (std::size_t i = 0; i < picture.size(); ++i)
        picture[i] = static_cast<float>((*drawn.pattern)[i]) * (1.0f / 255.0f);
    blend::clipSpan(styles.pattern.mode, picture.data(), opacity, nullptr, content, pixels);
}

void lay(const LayerNode& n, const Drawn& drawn, float* content, const float* coverage, float* below, int pixels) {
    static const StyleTile kNone;
    const LayerStyles& s = *n.props.styles;
    const auto& planes = (drawn.style ? *drawn.style : kNone).planes;
    // The layer's opacity fades the finished whole, so its styles don't show through one another. A mode that pushes less where the layer
    // is less solid takes the opacity as the paint's own, as it does without styles; each style is then faded by itself.
    const float opacity = n.props.opacityFraction();
    const bool whole = blend::coverageActsAsAlpha(n.props.mode);
    const float each = whole ? 1.0f : opacity;
    std::vector<float> before;
    if (whole && opacity < 1.0f)
        before.assign(below, below + static_cast<std::ptrdiff_t>(pixels) * 4);

    layColour<false>(s.dropShadow.paint, planes[DropShadowPlane], each, below, pixels);
    layColour<false>(s.outerGlow.paint, planes[OuterGlowPlane], each, below, pixels);
    layColour<false>(s.stroke.paint, planes[StrokeUnderPlane], each, below, pixels);
    if (content) {
        layColour<true>(s.innerGlow.paint, planes[InnerGlowPlane], 1.0f, content, pixels);
        layColour<true>(s.innerShadow.paint, planes[InnerShadowPlane], 1.0f, content, pixels);
        hidePaint(planes[PaintHiddenPlane], content, pixels);
        if (coverage)
            blend::blendSpanCovered(n.props.mode, content, each, coverage, below, pixels);
        else
            blend::blendSpan(n.props.mode, content, each, below, pixels);
    }
    layColour<false>(s.stroke.paint, planes[StrokeOverPlane], each, below, pixels);
    layColour<false>(s.bevel.highlight, planes[BevelLightPlane], each, below, pixels);
    layColour<false>(s.bevel.shade, planes[BevelDarkPlane], each, below, pixels);
    if (!before.empty())
        blend::crossFade(before.data(), nullptr, opacity, below, pixels);
}

QMargins reachOf(const LayerStack& stack, LayerId id) {
    QMargins out;
    for (const LayerNode* n = stack.find(id); n && n->props.id != kNoLayer; n = stack.parentOf(n->props.id))
        if (n->props.styles.shows())
            out += n->props.styles->reach();
    return out;
}

QRect reached(const LayerStack& stack, LayerId id, const QRect& area) {
    return area.isEmpty() ? QRect() : area.marginsAdded(reachOf(stack, id));
}

LayerNode unstyled(LayerNode n) {
    n.props.styles = {};
    for (LayerNode& child : n.children)
        child = unstyled(std::move(child));
    return n;
}

}
