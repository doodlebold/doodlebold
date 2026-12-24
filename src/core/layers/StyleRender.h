#pragma once

#include "core/layers/LayerStack.h"
#include "core/layers/StylePlanes.h"

#include <QRect>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

// Layer Styles in the compositor: every style tile a picture needs is made before the picture is composited (prepare), kept from one
// picture to the next (StyleCache), and laid with its layer (layPattern, lay).
namespace doodlebold::styles {

using PatternTile = std::vector<std::uint8_t>;  // patternTile

// What is drawn for one layer in one tile; either may be missing.
struct Drawn {
    StyleTilePtr style;
    std::shared_ptr<const PatternTile> pattern;
};
using DrawnTiles = std::unordered_map<TileCoord, Drawn, TileCoordHash>;

// Every style tile one picture reads, by the layer's own node in the tree it was prepared for.
struct StyleFrame {
    std::unordered_map<const LayerNode*, DrawnTiles> byLayer;
    // Null where none of the layer's styles shows.
    const Drawn* find(const LayerNode& n, int tx, int ty) const;
};

// A running stroke's blocks for a zoomed-out picture, in place of the tiles of `layer` (Compositor::ReducedOverride).
struct StrokeBlocks {
    LayerId layer;
    const std::unordered_map<TileCoord, std::vector<float>, TileCoordHash>* blocks = nullptr;
};

// Style tiles kept between pictures. Each remembers the paint, masks and styles it was made from, and is made again when those there now
// are others. It holds what it remembers, so a tile of paint it was made from is copied when it is painted on, never written in place.
class StyleCache {
public:
    using MadeFrom = std::vector<std::shared_ptr<const void>>;

    // The most it keeps, bytes. The least recently drawn goes first; a picture that needs more is drawn all the same, and what it left
    // over is made again next time.
    explicit StyleCache(std::int64_t limit = kCanvasLimit) : m_limit(limit) {}
    // For the canvas: what a screen's tiles take with every style on, a few times over (docs/brush-engine/layer-styles.md).
    static constexpr std::int64_t kCanvasLimit = std::int64_t{64} << 20;

    std::int64_t bytes() const { return m_bytes; }
    void clear();
    // Tiles made and tiles found kept since the last call, for the tests and the bench.
    std::pair<int, int> takeCounts() { return std::exchange(m_counts, {}); }

private:
    friend class Preparer;
    enum class Kind : std::uint8_t {
        Style,
        Pattern,
        FolderShape
    };
    struct Key {
        LayerId layer;
        int level;
        Kind kind;
        TileCoord at;
        bool operator==(const Key&) const = default;
    };
    struct KeyHash {
        std::size_t operator()(const Key& k) const;
    };
    struct Entry {
        MadeFrom from;
        LayerStylesRef styles;
        bool paintCovers = false;
        std::shared_ptr<const void> tile;  // by its kind; null: made, and nothing shows
        std::int64_t bytes = 0;
        std::uint64_t used = 0;  // the last picture it was in
    };
    void keep(const Key& key, Entry entry);
    void trim();

    std::int64_t m_limit;
    std::int64_t m_bytes = 0;
    std::uint64_t m_picture = 0;
    std::unordered_map<Key, Entry, KeyHash> m_entries;
    // What each folder held when its shapes were made: they are good while this is the same one.
    std::map<LayerId, std::shared_ptr<const std::vector<LayerProps>>> m_folders;
    std::pair<int, int> m_counts;
};

// Whether any of these layers, or of those in the folders among them, shows a style.
bool anyShown(const std::vector<LayerNode>& nodes);

// A folder's layers composited on their own at a tile, premultiplied RGBA, with the styles in `frame`; false where nothing is.
using FolderPicture = std::function<bool(const LayerNode& folder, TileCoord at, const StyleFrame& frame, std::vector<float>& out)>;

// The style tiles `nodes` need for a picture's `tiles`, 2^level times reduced, made on the shared workers.
StyleFrame prepare(const std::vector<LayerNode>& nodes, const std::vector<TileCoord>& tiles, int level, const StrokeBlocks& stroke,
                   const FolderPicture& folderPicture, StyleCache* cache);

// The layer's Pattern Overlay laid on its paint.
void layPattern(const LayerStyles& styles, const Drawn& drawn, float* content, int pixels);
// The layer laid on what is below it, `below`, with its styles: `content` is its paint with the layers clipped to it, its mask taken, or
// null where it has none, and is changed. `coverage` is its mask for a mode that takes it apart (blend::coverageActsAsAlpha), or null.
void lay(const LayerNode& n, const Drawn& drawn, float* content, const float* coverage, float* below, int pixels);

// How far from changed paint of `id` the canvas changes, px on each side: as far as its styles reach, and then those of each folder it
// is in.
QMargins reachOf(const LayerStack& stack, LayerId id);
// That much round `area`; nothing round nothing.
QRect reached(const LayerStack& stack, LayerId id, const QRect& area);

// The layer, and every one inside it, without styles: its paint alone.
LayerNode unstyled(LayerNode n);

}
