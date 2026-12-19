#include "core/io/FileLimits.h"

#include "core/paint/StrokeMemory.h"

#include <QHashFunctions>

#include <cstring>

namespace doodlebold::file_limits {

namespace {

// What a tile still counts for once its pixels are shared, in bytes: its place in the layer's list, about 56 bytes on a 64-bit system,
// rounded up. Were it free, a small file of huge layers in one colour could fill the memory with the lists alone.
constexpr std::int64_t kSharedTileBytes = 64;

}

std::int64_t decodeBudgetBytes() {
    if (const std::int64_t own = decodeBudgetOverride().load(); own != 0)
        return own;
    return stroke_memory::allowedBytes();
}

TilePtr DecodeBudget::kept(TilePtr tile) {
    const std::size_t hash = qHashBits(tile->px.data(), sizeof(tile->px), QHashSeed::globalSeed());
    TilePtr first;
    {
        const std::scoped_lock lock(m_mutex);
        first = m_kept.try_emplace(hash, tile).first->second;
    }
    if (first == tile || std::memcmp(first->px.data(), tile->px.data(), sizeof(tile->px)) != 0)
        return tile;
    giveBack(std::int64_t{sizeof(Tile)} - kSharedTileBytes);
    return first;
}

void DecodeBudget::forgetKept() {
    const std::scoped_lock lock(m_mutex);
    m_kept.clear();
}

}
