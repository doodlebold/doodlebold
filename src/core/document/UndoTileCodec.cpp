#include "core/document/UndoTileCodec.h"

#include <miniz.h>

namespace doodlebold::undo_codec {

namespace {

constexpr std::size_t kValues = std::size_t(Tile::kValues);
constexpr std::size_t kTileBytes = sizeof(Tile::px);
constexpr int kByteBits = 8;
constexpr unsigned kLowByte = 0xffU;
// miniz's level, 1 (fastest) to 10. On six 300 px Brush, Marker and Water Color strokes (doodlebold_undo_disk_bench, one core of
// a 16-core Linux machine) 1 packs 173 MB/s to 36.4 % of their size; 2 packs 169 MB/s to 35.2 %, 3 151 MB/s to 34.0 %, 6 107 MB/s
// to 33.5 %. The writer must keep up with painting, so the fastest: the levels past it save little space.
constexpr int kLevel = 1;
// Raw deflate, without zlib's header and checksum: the file is read back only by this run, which knows each tile's size.
constexpr int kRawDeflateWindowBits = -MZ_DEFAULT_WINDOW_BITS;
// Room for what deflate makes of a tile it can't shrink: its stored blocks add 5 bytes for every 64 KiB, far under an eighth.
constexpr std::size_t kPackedRoom = kTileBytes + kTileBytes / 8;

tdefl_compressor* compressorOf(void* p) {
    return static_cast<tdefl_compressor*>(p);
}

}

TilePacker::TilePacker() : m_compressor(tdefl_compressor_alloc()), m_planes(kTileBytes), m_packed(kPackedRoom) {}

TilePacker::~TilePacker() {
    tdefl_compressor_free(compressorOf(m_compressor));
}

// The high bytes of every value first, then the low ones: the high bytes of neighbouring pixels are mostly alike, and deflate
// finds them far better apart from the low bytes' noise (at level 1, 36.4 % of the size at 173 MB/s, against 47.6 % at 120 MB/s
// with the bytes as they lie).
const std::vector<std::uint8_t>& TilePacker::pack(const Tile& tile) {
    for (std::size_t i = 0; i < kValues; ++i) {
        m_planes[i] = std::uint8_t(tile.px[i] >> kByteBits);
        m_planes[kValues + i] = std::uint8_t(tile.px[i] & kLowByte);
    }
    m_packed.resize(kPackedRoom);
    std::size_t in = m_planes.size();
    std::size_t out = m_packed.size();
    const mz_uint flags = tdefl_create_comp_flags_from_zip_params(kLevel, kRawDeflateWindowBits, MZ_DEFAULT_STRATEGY);
    if (!m_compressor || tdefl_init(compressorOf(m_compressor), nullptr, nullptr, int(flags)) != TDEFL_STATUS_OKAY ||
        tdefl_compress(compressorOf(m_compressor), m_planes.data(), &in, m_packed.data(), &out, TDEFL_FINISH) != TDEFL_STATUS_DONE)
        out = 0;
    m_packed.resize(out);
    return m_packed;
}

bool unpack(const std::uint8_t* packed, std::size_t size, Tile& into) {
    std::vector<std::uint8_t> planes(kTileBytes);
    if (tinfl_decompress_mem_to_mem(planes.data(), planes.size(), packed, size, 0) != kTileBytes)
        return false;
    for (std::size_t i = 0; i < kValues; ++i)
        into.px[i] = Channel((unsigned(planes[i]) << kByteBits) | planes[kValues + i]);
    return true;
}

}
