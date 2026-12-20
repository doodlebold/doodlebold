// The bounded inflate (core/io/Inflate) and the readers that inflate file data with it: a stream that goes on past the size it must
// unpack to is refused without the memory it would take.

#include "core/io/ByteIO.h"
#include "core/io/DoodleFormat.h"
#include "core/io/Inflate.h"
#include "core/io/PsdFormat.h"
#include "core/timelapse/Timelapse.h"

#include <QBuffer>
#include <QFile>

#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

using namespace doodlebold;

namespace {

constexpr std::int64_t kBytesPerKib = 1024;
constexpr std::int64_t kKibPerMib = 1024;
constexpr int kBestCompression = 9;

// What a crafted stream inflates to, in bytes: far past what its header claims, and small enough that the test runs within the test
// runner's memory cap under the address sanitizer, which keeps freed memory a while.
constexpr qsizetype kBombBytes = qsizetype(256) * kKibPerMib * kBytesPerKib;
// The most this process's resident memory may grow while a reader refuses one such stream, in MiB: one that stops at the size it
// expects stays far below it; one that inflates the whole stream (qUncompress did) grew by about 780 MiB under the address sanitizer.
constexpr std::int64_t kMostGrowthMib = 64;

// qCompress's prefix: the unpacked size, big-endian, before the zlib stream.
constexpr int kQCompressPrefix = 4;

// `bytes` packed as qCompress packs them, its size field saying `claimed`.
QByteArray packedClaiming(const QByteArray& bytes, std::uint32_t claimed) {
    QByteArray z = qCompress(bytes, kBestCompression);
    io::ByteWriter size(io::ByteOrder::Big);
    size.u32(claimed);
    z.replace(0, kQCompressPrefix, size.data());
    return z;
}

// A stream of kBombBytes zeros whose size field says `claimed`.
QByteArray bombClaiming(std::uint32_t claimed) {
    return packedClaiming(QByteArray(kBombBytes, '\0'), claimed);
}

// A line of /proc/self/status in KiB: VmRSS (resident now) or VmHWM (the peak since resetPeakResident); -1 where there is none.
std::int64_t statusKib(const QByteArray& field) {
    QFile status(QStringLiteral("/proc/self/status"));
    if (!status.open(QIODevice::ReadOnly | QIODevice::Text))
        return -1;
    for (const QByteArray& line : status.readAll().split('\n'))
        if (line.startsWith(field + ':'))
            return line.mid(field.size() + 1).trimmed().split(' ').value(0).toLongLong();
    return -1;
}

// Linux resets VmHWM to VmRSS when 5 is written to clear_refs.
bool resetPeakResident() {
    QFile refs(QStringLiteral("/proc/self/clear_refs"));
    return refs.open(QIODevice::WriteOnly) && refs.write("5") == 1;
}

// How far the resident memory peaked above where it was while `run` ran, in MiB; -1 where Linux's counters aren't there.
template <typename F> std::int64_t peakGrowthMib(F&& run) {
    if (!resetPeakResident())
        return -1;
    const std::int64_t before = statusKib("VmRSS");
    run();
    const std::int64_t peak = statusKib("VmHWM");
    return before < 0 || peak < 0 ? -1 : (peak - before) / kKibPerMib;
}

// A PSD of one 1 × 1 layer whose red, green and blue channels are each `channel` (its compression field and data).
QByteArray psdOfOnePixelLayer(const QByteArray& channel) {
    constexpr int kColourChannels = 3;
    constexpr int kRgbMode = 3;
    constexpr int kBitsPerChannel = 8;
    constexpr int kOpaque = 255;
    constexpr int kVisibleFlags = 8;
    io::ByteWriter info(io::ByteOrder::Big);
    info.i16(1);  // one layer
    info.i32(0);  // top, left, bottom, right
    info.i32(0);
    info.i32(1);
    info.i32(1);
    info.u16(kColourChannels);
    for (int id = 0; id < kColourChannels; ++id) {
        info.i16(id);
        info.u32(std::uint32_t(channel.size()));
    }
    info.bytes("8BIMnorm", 8);
    info.u8(kOpaque);
    info.u8(0);
    info.u8(kVisibleFlags);
    info.u8(0);
    io::ByteWriter extra(io::ByteOrder::Big);
    extra.u32(0);  // no mask
    extra.u32(0);  // no blending ranges
    extra.u8(0);   // an empty name, padded to 4
    extra.padTo(4);
    info.u32(std::uint32_t(extra.size()));
    info.bytes(extra.data());
    for (int c = 0; c < kColourChannels; ++c)
        info.bytes(channel);
    info.padTo(2);

    io::ByteWriter out(io::ByteOrder::Big);
    out.bytes("8BPS", 4);
    out.u16(1);
    out.zeros(6);
    out.u16(kColourChannels);
    out.u32(1);  // height, width
    out.u32(1);
    out.u16(kBitsPerChannel);
    out.u16(kRgbMode);
    out.u32(0);  // no colour mode data
    out.u32(0);  // no image resources
    out.u32(std::uint32_t(info.size() + 2 * sizeof(std::uint32_t)));
    out.u32(std::uint32_t(info.size()));
    out.bytes(info.data());
    out.u32(0);  // no global layer mask
    out.u16(0);  // merged image: raw
    return out.take();
}

// A PSD channel packed with ZIP: its compression field, then the zlib stream.
QByteArray zipChannel(const QByteArray& qCompressed) {
    constexpr int kZipCompression = 2;
    io::ByteWriter channel(io::ByteOrder::Big);
    channel.u16(kZipCompression);
    channel.bytes(qCompressed.mid(kQCompressPrefix));  // PSD keeps no size before the stream
    return channel.take();
}

FileResult<LoadedDocument> readPsd(const QByteArray& bytes) {
    QBuffer buffer;
    buffer.setData(bytes);
    buffer.open(QIODevice::ReadOnly);
    return PsdFormat().read(buffer);
}

}

TEST(Inflate, ExactSizeComesBack) {
    const QByteArray bytes = QByteArrayLiteral("a stream that inflates to exactly what it must");
    const QByteArray z = qCompress(bytes);
    std::vector<std::uint8_t> out(std::size_t(bytes.size()));
    ASSERT_TRUE(io::inflateInto(out.data(), out.size(), reinterpret_cast<const std::uint8_t*>(z.constData()) + kQCompressPrefix,
                                std::size_t(z.size() - kQCompressPrefix)));
    EXPECT_EQ(QByteArray(reinterpret_cast<const char*>(out.data()), qsizetype(out.size())), bytes);
    const auto unpacked = io::unpackQCompressed(reinterpret_cast<const std::uint8_t*>(z.constData()), std::size_t(z.size()),
                                                std::size_t(bytes.size()));
    ASSERT_TRUE(unpacked.has_value());
    EXPECT_EQ(*unpacked, bytes);
}

TEST(Inflate, LongerOrShorterIsRefused) {
    const QByteArray bytes(1000, 'x');
    const QByteArray z = qCompress(bytes);
    const auto* stream = reinterpret_cast<const std::uint8_t*>(z.constData()) + kQCompressPrefix;
    const std::size_t size = std::size_t(z.size() - kQCompressPrefix);
    // A guard past the buffer the stream is told it has: it must stay untouched.
    constexpr std::uint8_t kGuard = 0xA5;
    std::vector<std::uint8_t> out(bytes.size() + 1, kGuard);
    EXPECT_FALSE(io::inflateInto(out.data(), out.size() - 2, stream, size)) << "a stream longer than expected";
    EXPECT_EQ(out.back(), kGuard);
    EXPECT_FALSE(io::inflateInto(out.data(), out.size(), stream, size)) << "a stream shorter than expected";
}

TEST(Inflate, DamagedOrClaimedPastIsRefused) {
    const QByteArray bytes(1000, 'x');
    QByteArray z = qCompress(bytes);
    const auto unpack = [](const QByteArray& packed, std::size_t most) {
        return io::unpackQCompressed(reinterpret_cast<const std::uint8_t*>(packed.constData()), std::size_t(packed.size()), most);
    };
    EXPECT_FALSE(unpack(z, std::size_t(bytes.size()) - 1).has_value()) << "a size past `most`";
    EXPECT_FALSE(unpack(packedClaiming(bytes, 0), std::size_t(bytes.size())).has_value()) << "a size of 0";
    EXPECT_FALSE(unpack(packedClaiming(bytes, 999), std::size_t(bytes.size())).has_value()) << "a size smaller than the stream";
    EXPECT_FALSE(unpack(z.left(kQCompressPrefix - 1), std::size_t(bytes.size())).has_value()) << "no room for the size";
    EXPECT_FALSE(unpack(z.left(z.size() / 2), std::size_t(bytes.size())).has_value()) << "a cut stream";
    z[z.size() - 1] = char(z[z.size() - 1] ^ 0xFF);  // the stream's checksum
    EXPECT_FALSE(unpack(z, std::size_t(bytes.size())).has_value()) << "a damaged checksum";
}

// A PSD channel packed with ZIP: a 1 × 1 layer's channel that goes on to kBombBytes is refused at its first byte too many.
TEST(Inflate, PsdZipChannelIsBounded) {
    const QByteArray file = psdOfOnePixelLayer(zipChannel(bombClaiming(1)));
    bool refused = false;
    const std::int64_t grew = peakGrowthMib([&] { refused = !readPsd(file).ok(); });
    if (grew < 0)
        GTEST_SKIP() << "no /proc/self memory counters here";
    EXPECT_TRUE(refused);
    EXPECT_LT(grew, kMostGrowthMib) << "a " << file.size() / kBytesPerKib << " KiB PSD took " << grew << " MiB to refuse";
}

// The same channel at its true size still opens.
TEST(Inflate, PsdZipChannelOfItsSizeOpens) {
    const QByteArray pixel(1, char(200));
    const auto loaded = readPsd(psdOfOnePixelLayer(zipChannel(qCompress(pixel))));
    ASSERT_TRUE(loaded.ok()) << qPrintable(loaded.error().describe());
    EXPECT_EQ(loaded.value().content.state.layers.layerCount(), 1);
}

// The .doodle manifest: its claimed size was checked, and is now also where inflating stops.
TEST(Inflate, DoodleManifestIsBounded) {
    // A .doodle file's first 8 bytes (DoodleFormat.cpp, kMagic), then its version.
    constexpr std::uint8_t kDoodleMagic[] = {0x89, 'D', 'O', 'O', 'D', 'L', 'E', 0x1A};
    constexpr std::uint32_t kClaimedManifestBytes = 100;
    QBuffer buffer;
    buffer.open(QIODevice::ReadWrite);
    buffer.write(reinterpret_cast<const char*>(kDoodleMagic), sizeof kDoodleMagic);
    io::ByteWriter version(io::ByteOrder::Little);
    version.u32(DoodleFormat::kModelledTilesVersion);
    buffer.write(version.data());
    ASSERT_TRUE(doodle_file::writeChunk(buffer, "MNFT", bombClaiming(kClaimedManifestBytes)));
    buffer.seek(0);
    bool refused = false;
    const std::int64_t grew = peakGrowthMib([&] { refused = !DoodleFormat().read(buffer).ok(); });
    if (grew < 0)
        GTEST_SKIP() << "no /proc/self memory counters here";
    EXPECT_TRUE(refused);
    EXPECT_LT(grew, kMostGrowthMib) << "a " << buffer.size() / kBytesPerKib << " KiB .doodle took " << grew << " MiB to refuse";
}

// A timelapse tile, decoded when the recording plays or is exported.
TEST(Inflate, TimelapseTileIsBounded) {
    constexpr int kSide = kTimelapseTileSize;
    constexpr int kRgbBytes = 3;
    constexpr int kRgbaBytes = 4;
    constexpr char kRowDeltaCodec = 1;  // Timelapse.cpp, Codec::RowDelta
    QByteArray blob = bombClaiming(std::uint32_t(kSide) * kSide * kRgbBytes);
    blob.prepend(kRowDeltaCodec);
    ASSERT_TRUE(isTimelapseBlob(blob, kSide, kSide));
    std::vector<std::uint8_t> rgba(std::size_t(kSide) * kSide * kRgbaBytes);
    bool decoded = true;
    const std::int64_t grew = peakGrowthMib([&] { decoded = decodeTimelapseTile(blob, kSide, kSide, rgba.data(), kSide * kRgbaBytes); });
    if (grew < 0)
        GTEST_SKIP() << "no /proc/self memory counters here";
    EXPECT_FALSE(decoded);
    EXPECT_LT(grew, kMostGrowthMib) << "a " << blob.size() / kBytesPerKib << " KiB tile took " << grew << " MiB to refuse";
}
