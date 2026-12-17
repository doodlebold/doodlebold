#pragma once

#include "core/raster/TiledImage.h"

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace doodlebold {

// A tile's pixels summed up in 128 bits, to tell tiles apart by content without keeping them: the frame store tells a tile at an
// address it knows from another one made there since (FrameStore::storedOf), and the .doodle writer finds a tile it has written
// before (DoodleFormat's SameAs). Two different tiles with the same sum are as likely as 2^-128.
struct TileSum {
    std::uint64_t a = 0;
    std::uint64_t b = 0;
    bool operator==(const TileSum&) const = default;
};

struct TileSumHash {
    std::size_t operator()(const TileSum& s) const { return std::size_t(s.a ^ std::rotl(s.b, 1)); }
};

// Two running sums of the tile's 64-bit words, each mixed by a multiplier (64-bit golden ratio and a large odd prime, as
// hash mixers use) so that no reordering or small change of the pixels gives the same pair.
inline constexpr std::uint64_t kSumMixA = 0x9e3779b97f4a7c15ULL;
inline constexpr std::uint64_t kSumMixB = 0xc2b2ae3d27d4eb4fULL;
inline constexpr int kSumRotate = 31;  // bits b is turned by each word, so its bits spread across the whole sum

inline TileSum sumOf(const Tile& tile) {
    TileSum s;
    const auto* bytes = reinterpret_cast<const unsigned char*>(tile.px.data());
    for (std::size_t i = 0; i < sizeof(tile.px); i += sizeof(std::uint64_t)) {
        std::uint64_t w = 0;
        std::memcpy(&w, bytes + i, sizeof w);
        s.a = (s.a ^ w) * kSumMixA;
        s.b = std::rotl(s.b + w, kSumRotate) * kSumMixB;
    }
    return s;
}

}
