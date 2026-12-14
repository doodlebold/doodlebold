#pragma once

#include "core/raster/TiledImage.h"

#include <cstddef>
#include <cstdint>
#include <vector>

// How the frame store packs an "8-bit tile": one whose every value came from 8 bits (fromUnorm8: v × 257), as every tile of a
// picture read from a video or an 8-bit image is. Its low bytes repeat its high bytes, so only the high bytes are kept, each
// channel apart, each byte as its difference from its left neighbour (as PNG's Sub filter does: neighbours in a photo are
// alike), deflated. On 1080p video frames (frames-off-memory research, run 2) this packs to 1.58 MB a frame for clean video
// and 4.05 MB for grainy, against 2.66 and 5.41 MB with the undo packing (undo_codec), and 35 to 45 % faster. Painted tiles are
// never 8-bit, and keep the undo packing.
namespace doodlebold::frame_codec {

// Whether every value of the tile is an 8-bit one, v × 257: its high and low bytes the same.
bool isEightBit(const Tile& tile);

// Packs 8-bit tiles one after another with one compressor, made once (miniz's is about 300 KB). One thread at a time.
class EightBitPacker {
public:
    // miniz's level, 1 (fastest) to 10.
    explicit EightBitPacker(int level);
    ~EightBitPacker();
    EightBitPacker(const EightBitPacker&) = delete;
    EightBitPacker& operator=(const EightBitPacker&) = delete;

    // The tile's high bytes packed; valid until the next call. Empty if miniz failed. Only for a tile isEightBit says is one.
    const std::vector<std::uint8_t>& pack(const Tile& tile);

private:
    void* m_compressor;  // a tdefl_compressor, kept out of this header with miniz's
    int m_level;
    std::vector<std::uint8_t> m_planes;
    std::vector<std::uint8_t> m_packed;
};

// The tile EightBitPacker packed, into `into`. False if the bytes aren't a whole packed tile.
bool unpackEightBit(const std::uint8_t* packed, std::size_t size, Tile& into);
// The same into a tile's Tile::kValues values.
bool unpackEightBit(const std::uint8_t* packed, std::size_t size, Channel* values);

}
