#include "core/io/Inflate.h"

#include <limits>

#include "miniz.h"

namespace doodlebold::io {

namespace {

// qCompress's prefix: the unpacked size, big-endian, before the zlib stream.
constexpr std::size_t kQCompressPrefix = 4;

// Whether miniz can be told `bytes`: its lengths are unsigned long, 32 bits on Windows.
bool fitsMiniz(std::size_t bytes) {
    return bytes <= std::numeric_limits<mz_ulong>::max();
}

}

bool inflateInto(std::uint8_t* out, std::size_t expected, const std::uint8_t* stream, std::size_t size) {
    if (expected == 0 || !fitsMiniz(expected) || !fitsMiniz(size))
        return false;
    // mz_uncompress fails when the stream would go on past the buffer, so it is never inflated further than `expected`.
    auto got = mz_ulong(expected);
    return mz_uncompress(out, &got, stream, mz_ulong(size)) == MZ_OK && got == expected;
}

std::optional<QByteArray> unpackQCompressed(const std::uint8_t* data, std::size_t size, std::size_t most) {
    if (size < kQCompressPrefix)
        return std::nullopt;
    const std::size_t claimed =
        (std::size_t(data[0]) << 24) | (std::size_t(data[1]) << 16) | (std::size_t(data[2]) << 8) | std::size_t(data[3]);
    if (claimed == 0 || claimed > most)
        return std::nullopt;
    QByteArray out(qsizetype(claimed), Qt::Uninitialized);
    if (!inflateInto(reinterpret_cast<std::uint8_t*>(out.data()), claimed, data + kQCompressPrefix, size - kQCompressPrefix))
        return std::nullopt;
    return out;
}

}
