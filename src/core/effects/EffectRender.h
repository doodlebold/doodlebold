#pragma once

#include "core/effects/EffectSettings.h"
#include "core/raster/TiledImage.h"
#include "core/selection/SelectionMask.h"

#include <QRect>
#include <QString>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace doodlebold {

// What an effect reads: the layer's pixels as they were before it, and where it may change them.
struct EffectSource {
    TiledImage pixels;                       // a copy of the layer's pixels (its tiles are shared, not copied)
    std::optional<SelectionMask> selection;  // only the selection changes, weighted by its coverage; none: all of the layer
    bool keepAlpha = false;                  // the layer's Preserve Opacity: every pixel keeps its alpha
    QSize canvas;                            // where Radial Blur's and Chromatic Aberration's centre lies
};

// Runs a job of n items, each item(i) once, possibly on several threads. The effect job passes its own, slower threads.
using ParallelRun = std::function<void(int n, const std::function<void(int)>& item)>;

class TileGrid;
class BlurField;

// One effect over one layer, tile by tile, so a job can cancel between tiles and show each finished tile at once. The colour
// effects change all of the layer; the ones that read their neighbours (the blurs, Sharpen, Chromatic Aberration) change the
// canvas, and read past its border as the border carried on, so a painted edge doesn't fade. The source must outlive
// the renderer.
class EffectRenderer {
public:
    // `cancelled`, a job's: a plugin's filter makes no call once it is set.
    EffectRenderer(const EffectSource& source, const EffectSettings& settings, const std::atomic<bool>* cancelled = nullptr);
    ~EffectRenderer();
    EffectRenderer(const EffectRenderer&) = delete;
    EffectRenderer& operator=(const EffectRenderer&) = delete;

    // What every tile shares: a large blur's reduced picture. Call once, before render(); `parallel` may be null.
    void prepare(const ParallelRun& parallel);
    // The tiles the effect may change, in no order.
    const std::vector<TileCoord>& tiles() const { return m_tiles; }
    // Puts `tiles` in the order to render them: orderTiles(focus), and for a plugin's filter with a reach, each of its blocks' tiles
    // together.
    void order(std::vector<TileCoord>& tiles, const QRect& focus) const;
    // A tile's new pixels: null when it ends transparent, the source's own tile when nothing in it changed. Thread-safe.
    TilePtr render(TileCoord c) const;
    // Why a plugin's filter failed: empty while it hasn't. After a failure every tile is left as it was.
    QString failure() const;

private:
    void planTiles();
    QRect reachArea() const;
    void effectPatch(TileCoord c, float* out) const;
    void pointPatch(TileCoord c, float* out) const;
    void motionPatch(TileCoord c, float* out) const;
    void radialPatch(TileCoord c, float* out) const;
    void chromaticPatch(TileCoord c, float* out) const;
    void unsharpPatch(TileCoord c, float* out) const;
    void pluginPatch(TileCoord c, float* out) const;
    QRect pluginBlockOf(TileCoord c) const;
    bool runPluginBlock(const QRect& block) const;
    void fail(int code, const QString& why) const;
    void coverageRow(int y, int x0, std::uint16_t* out) const;
    TilePtr finish(TileCoord c, float* effect) const;

    const EffectSource& m_source;
    EffectSettings m_settings;
    const std::atomic<bool>* m_cancelled;
    bool m_canvasOnly;  // reads its neighbours: changes only the canvas, and reads past its border as the border
    std::unique_ptr<TileGrid> m_grid;
    std::unique_ptr<BlurField> m_blur;
    std::vector<TileCoord> m_tiles;
    // A plugin filter with a reach is sent blocks of this many tiles a side, the largest rectangle format_plugin.h lets it be given
    // (DOODLEBOLD_MOST_FILTER_SIDE): its margin then goes once for 16 tiles. At reach 256, a 2048 px layer took 8.1 s a tile at a
    // time and 0.5 s in blocks. One with no reach is sent its tiles alone, as only the layer's own tiles change.
    static constexpr int kPluginBlockTiles = DOODLEBOLD_MOST_FILTER_SIDE / Tile::kSize;
    // The block the plugin's filter last filled, kept while its tiles are asked for: its pixels as sent, and as the filter gave them.
    struct PluginBlock {
        QRect rect;
        std::vector<std::uint16_t> in, out;
    };
    mutable std::mutex m_blockMutex;  // guards m_block
    mutable PluginBlock m_block;
    mutable std::atomic<bool> m_failed{false};
    mutable std::mutex m_failureMutex;  // guards m_failure
    mutable QString m_failure;
};

// The tiles in the order a preview should fill them: those in `focus` (the part of the canvas on screen) first, nearest its
// centre first.
void orderTiles(std::vector<TileCoord>& tiles, const QRect& focus);

// The whole effect at once, on the calling thread: the layer's new pixels (tests, and small layers).
TiledImage renderEffect(const EffectSource& source, const EffectSettings& settings);

}
