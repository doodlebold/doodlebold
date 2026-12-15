#include "core/animation/FrameTileCodec.h"

#include <miniz.h>

namespace doodlebold::frame_codec {

namespace {

constexpr int kChannels = 4;
constexpr std::size_t kPixels = std::size_t(Tile::kSize) * Tile::kSize;
constexpr std::size_t kPlaneBytes = std::size_t(Tile::kValues);  // one byte a value: the high bytes alone
constexpr int kByteBits = 8;
constexpr unsigned kLowByte = 0xffU;
// Raw deflate, without zlib's header and checksum: the bytes are read back knowing their size.
constexpr int kRawDeflateWindowBits = -MZ_DEFAULT_WINDOW_BITS;
// Room for what deflate makes of bytes it can't shrink: its stored blocks add 5 bytes for every 64 KiB, far under an eighth.
constexpr std::size_t kPackedRoom = kPlaneBytes + kPlaneBytes / 8;

tdefl_compressor* compressorOf(void* p) {
    return static_cast<tdefl_compressor*>(p);
}

std::size_t valueAt(std::size_t pixel, int channel) {
    return pixel * kChannels + std::size_t(channel);
}

std::uint8_t highByte(const Tile& tile, std::size_t pixel, int channel) {
    return std::uint8_t(tile.px[valueAt(pixel, channel)] >> kByteBits);
}

// A loop of each prediction's own, so the file's packing (Left) runs as it did before there was a choice.
void planesFromLeft(const Tile& tile, std::uint8_t* planes) {
    for (int ch = 0; ch < kChannels; ++ch)
        for (int y = 0; y < Tile::kSize; ++y) {
            std::uint8_t left = 0;
            for (int x = 0; x < Tile::kSize; ++x) {
                const std::size_t px = std::size_t(y * Tile::kSize + x);
                const std::uint8_t v = highByte(tile, px, ch);
                planes[std::size_t(ch) * kPixels + px] = std::uint8_t(v - left);
                left = v;
            }
        }
}

// A plane's differences made its high bytes again, in place.
void undoLeft(std::uint8_t* plane) {
    for (int y = 0; y < Tile::kSize; ++y)
        for (int x = 1; x < Tile::kSize; ++x)
            plane[y * Tile::kSize + x] = std::uint8_t(plane[y * Tile::kSize + x] + plane[y * Tile::kSize + x - 1]);
}

void undoAbove(std::uint8_t* plane) {
    for (std::size_t px = Tile::kSize; px < kPixels; ++px)
        plane[px] = std::uint8_t(plane[px] + plane[px - Tile::kSize]);
}

void planesFromAbove(const Tile& tile, std::uint8_t* planes) {
    for (int ch = 0; ch < kChannels; ++ch)
        for (std::size_t px = 0; px < kPixels; ++px) {
            const std::uint8_t above = px >= std::size_t(Tile::kSize) ? highByte(tile, px - Tile::kSize, ch) : 0;
            planes[std::size_t(ch) * kPixels + px] = std::uint8_t(highByte(tile, px, ch) - above);
        }
}

}

bool isEightBit(const Tile& tile) {
    for (const Channel v : tile.px)
        if ((v >> kByteBits) != (v & kLowByte))
            return false;
    return true;
}

EightBitPacker::EightBitPacker(int level, Prediction prediction)
    : m_compressor(tdefl_compressor_alloc()), m_level(level), m_prediction(prediction), m_planes(kPlaneBytes), m_packed(kPackedRoom) {}

EightBitPacker::~EightBitPacker() {
    tdefl_compressor_free(compressorOf(m_compressor));
}

// Each channel's plane, row by row, each byte the difference from the one on its left (the first of a row from 0), or from the
// one above (the first row from 0).
const std::vector<std::uint8_t>& EightBitPacker::pack(const Tile& tile) {
    if (m_prediction == Prediction::Left)
        planesFromLeft(tile, m_planes.data());
    else
        planesFromAbove(tile, m_planes.data());
    m_packed.resize(kPackedRoom);
    std::size_t in = m_planes.size();
    std::size_t out = m_packed.size();
    const mz_uint flags = tdefl_create_comp_flags_from_zip_params(m_level, kRawDeflateWindowBits, MZ_DEFAULT_STRATEGY);
    if (!m_compressor || tdefl_init(compressorOf(m_compressor), nullptr, nullptr, int(flags)) != TDEFL_STATUS_OKAY ||
        tdefl_compress(compressorOf(m_compressor), m_planes.data(), &in, m_packed.data(), &out, TDEFL_FINISH) != TDEFL_STATUS_DONE)
        out = 0;
    m_packed.resize(out);
    return m_packed;
}

bool unpackEightBit(const std::uint8_t* packed, std::size_t size, Tile& into, Prediction prediction) {
    return unpackEightBit(packed, size, into.px.data(), prediction);
}

bool unpackEightBit(const std::uint8_t* packed, std::size_t size, Channel* values, Prediction prediction) {
    std::vector<std::uint8_t> planes(kPlaneBytes);
    if (tinfl_decompress_mem_to_mem(planes.data(), planes.size(), packed, size, 0) != kPlaneBytes)
        return false;
    for (int ch = 0; ch < kChannels; ++ch) {
        std::uint8_t* plane = planes.data() + std::size_t(ch) * kPixels;
        if (prediction == Prediction::Above)
            undoAbove(plane);
        else
            undoLeft(plane);
        for (std::size_t px = 0; px < kPixels; ++px)
            values[valueAt(px, ch)] = Channel((unsigned(plane[px]) << kByteBits) | plane[px]);
    }
    return true;
}

}
