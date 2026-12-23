#pragma once

#include "core/raster/TiledImage.h"

#include <QPointF>
#include <QRect>

#include <array>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

// docs/brush-engine/stroke-passes.md says what the named values here are for and how they were chosen.
namespace doodlebold {

// How often a mixing stroke has gone over a pixel, and how full a coat each time laid there.
struct PixelPasses {
    float times = 1.0f;  // 1 for a stroke that crosses it once
    float coat = 1.0f;  // on average, of a full coat's density (kPaperFullDensity), at most 1
};

// The same for a tile's pixels, and what of it there is to read.
struct TilePasses {
    std::array<float, Tile::kSize * Tile::kSize> times, coats;
    bool again = false;  // some pixel read has been gone over more than once: without, the paper lets through a single pass's share
    bool thin = false;  // some stamp on the tile laid less than a full coat: without, `coats` isn't filled in
};

// Counts a mixing stroke's passes over each pixel. Each stamp counts for its step's share of its width inside its circle, so a line
// adds one pass along its middle. Kept as what each pixel of a row adds to the one left of it: a stamp then writes two numbers a row and
// tile, whatever its width.
class StrokePasses {
public:
    void clear() { m_tiles.clear(); }

    // A stamp's circle, on the pixels of `canvas`: `share` of a pass, its paint `coat` of a full coat. Returns the tiles it reached.
    std::vector<TileCoord> add(const QPointF& centre, double radius, double share, double coat, const QRect& canvas);

    // A pixel's passes, by its place in the tile, less `spare`.
    PixelPasses at(TileCoord coord, int index, float spare) const;
    // Rows `top` to `bottom` of a tile, each pixel less `spare`.
    void read(TileCoord coord, float spare, int top, int bottom, TilePasses& out) const;

private:
    using Steps = std::array<std::int32_t, Tile::kSize * Tile::kSize>;
    struct Counted {
        std::unique_ptr<Steps> passes;
        std::unique_ptr<Steps> lacking;  // the passes' share short of a full coat; none until a stamp lays less
    };
    std::unordered_map<TileCoord, Counted, TileCoordHash> m_tiles;
};

}
