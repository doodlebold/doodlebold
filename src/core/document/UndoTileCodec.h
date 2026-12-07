#pragma once

#include "core/raster/TiledImage.h"

#include <cstddef>
#include <cstdint>
#include <vector>

// How an undo step's tiles are packed in its file on disk (UndoDisk): each tile's pixels deflated with miniz on its own, so a
// step of any size is written and read a tile at a time, never held whole a second time.
namespace doodlebold::undo_codec {

// Packs tiles one after another with one compressor, made once: miniz's is about 300 KB, too much to make for every tile.
// One packer is used by one thread at a time.
class TilePacker {
public:
    TilePacker();
    ~TilePacker();
    TilePacker(const TilePacker&) = delete;
    TilePacker& operator=(const TilePacker&) = delete;

    // The tile's pixels packed; valid until the next call. Empty if miniz failed.
    const std::vector<std::uint8_t>& pack(const Tile& tile);

private:
    void* m_compressor;  // a tdefl_compressor, kept out of this header with miniz's
    std::vector<std::uint8_t> m_planes;
    std::vector<std::uint8_t> m_packed;
};

// The pixels `pack` packed, into `into`. False if the bytes aren't a whole packed tile.
bool unpack(const std::uint8_t* packed, std::size_t size, Tile& into);

}
