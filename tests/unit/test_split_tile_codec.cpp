#include "TileKinds.h"

#include "core/io/SplitTileCodec.h"
#include "core/raster/Channel.h"
#include "core/raster/TiledImage.h"

#include <QByteArray>
#include <QtGlobal>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

#include <gtest/gtest.h>

// The split tile codec (SplitTileCodec.h) on its own: every kind of tile comes back to the bit, every boundary of the format is
// met, and bytes it didn't make are refused without reading or writing out of bounds. The same tests are built twice: in the unit
// tests, with the codec built as the library is (-O2), and in doodlebold_split_codec_tests, with the codec built as test code
// (-O1), because GCC 16 miscompiled a prototype of it at -O1 only (lossless-codec research). Longer runs:
// DOODLEBOLD_SPLIT_TILES=<tiles of each kind> and DOODLEBOLD_SPLIT_FUZZ=<damaged blobs>.

using namespace doodlebold;
using namespace doodlebold::testing::tile_kinds;

namespace {

constexpr int kDefaultTilesEachKind = 40;
constexpr int kDefaultDamagedBlobs = 20000;
// The packed form's fields (SplitTileCodec.cpp): the form byte, the flags byte, then a byte for each channel.
constexpr int kFormByte = 0;
constexpr int kFlagsByte = 1;
constexpr int kFirstChannelByte = 2;
constexpr std::uint8_t kPlanned = 1;
constexpr std::uint8_t kStraightFlag = 1;
constexpr std::uint8_t kClearFlag = 2;
constexpr std::uint8_t kKindBits = 3;
enum Kind : std::uint8_t {
    Constant = 0,
    Levels = 1,
    Words = 2,
    Palette = 3
};

const std::uint8_t* bytesOf(const QByteArray& b) {
    return reinterpret_cast<const std::uint8_t*>(b.constData());
}

bool unpacksTo(const QByteArray& packed, const Values& v) {
    Values back{};
    back.fill(0xABCD);
    return split_codec::unpack(bytesOf(packed), std::size_t(packed.size()), back.data()) && back == v;
}

QByteArray header(std::uint8_t flags, std::array<std::uint8_t, kChannels> channels) {
    QByteArray h;
    h.append(char(kPlanned));
    h.append(char(flags));
    for (const auto c : channels)
        h.append(char(c));
    return h;
}

void appendU16(QByteArray& b, int v) {
    b.append(char(v & 0xFF));
    b.append(char(v >> 8));
}

// qUncompress warns on damaged input; thousands of warnings would only drown the test's own output.
struct QuietQt {
    QtMessageHandler old = qInstallMessageHandler([](QtMsgType, const QMessageLogContext&, const QString&) {});
    ~QuietQt() { qInstallMessageHandler(old); }
};

}  // namespace

TEST(SplitTileCodec, EveryKindRoundTrips) {
    const int each = envOr("DOODLEBOLD_SPLIT_TILES", kDefaultTilesEachKind);
    Random rnd(20261218);
    for (int kind = 0; kind < kTileKinds; ++kind)
        for (int n = 0; n < each; ++n) {
            const Values v = tileOfKind(kind, rnd);
            ASSERT_TRUE(unpacksTo(split_codec::pack(v.data()), v)) << "kind " << kind << ", tile " << n;
        }
}

TEST(SplitTileCodec, FlatTileIsOnePixel) {
    Random rnd(1);
    const Values v = tileOfKind(12, rnd);
    const QByteArray packed = split_codec::pack(v.data());
    EXPECT_EQ(packed.size(), 1 + kChannels * 2);
    EXPECT_TRUE(unpacksTo(packed, v));
}

TEST(SplitTileCodec, EightBitTilesCodeLevels) {
    Random rnd(2);
    const Values v = tileOfKind(5, rnd);
    const QByteArray packed = split_codec::pack(v.data());
    ASSERT_EQ(std::uint8_t(packed[kFormByte]), kPlanned);
    for (int c = 0; c < kAlpha; ++c)
        EXPECT_EQ(std::uint8_t(packed[kFirstChannelByte + c]) & kKindBits, Levels) << "channel " << c;
    EXPECT_EQ(std::uint8_t(packed[kFirstChannelByte + kAlpha]) & kKindBits, Constant);
    EXPECT_TRUE(unpacksTo(packed, v));
}

TEST(SplitTileCodec, StraightColourIsFound) {
    Random rnd(3);
    const Values v = tileOfKind(7, rnd);
    const QByteArray packed = split_codec::pack(v.data());
    EXPECT_TRUE(std::uint8_t(packed[kFlagsByte]) & kStraightFlag);
    EXPECT_TRUE(unpacksTo(packed, v));
}

TEST(SplitTileCodec, OneWordOffIsNotStraight) {
    Random rnd(4);
    const Values v = tileOfKind(8, rnd);
    const QByteArray packed = split_codec::pack(v.data());
    EXPECT_FALSE(std::uint8_t(packed[kFlagsByte]) & kStraightFlag);
    EXPECT_TRUE(unpacksTo(packed, v));
}

TEST(SplitTileCodec, ClearColourIsLeftOut) {
    Random rnd(5);
    const Values v = tileOfKind(9, rnd);
    const QByteArray packed = split_codec::pack(v.data());
    EXPECT_TRUE(std::uint8_t(packed[kFlagsByte]) & kClearFlag);
    EXPECT_TRUE(unpacksTo(packed, v));
}

TEST(SplitTileCodec, ColourUnderClearIsKept) {
    Random rnd(6);
    const Values v = tileOfKind(10, rnd);
    const QByteArray packed = split_codec::pack(v.data());
    EXPECT_FALSE(std::uint8_t(packed[kFlagsByte]) & kClearFlag);
    EXPECT_TRUE(unpacksTo(packed, v));
}

// Palettes of 2 and 256 entries are taken; 257 distinct values are coded as words.
TEST(SplitTileCodec, PaletteSizesAtTheirLimits) {
    for (const int count : {2, 3, 255, 256, 257}) {
        Values v{};
        for (int i = 0; i < kPixels; ++i) {
            v[std::size_t(i * kChannels)] = std::uint16_t((i % count) * 250);  // widely spaced: worth a palette
            v[std::size_t(i * kChannels + kAlpha)] = kTop;
        }
        const QByteArray packed = split_codec::pack(v.data());
        EXPECT_EQ(std::uint8_t(packed[kFirstChannelByte]) & kKindBits, count <= 256 ? Palette : Words) << count << " values";
        EXPECT_TRUE(unpacksTo(packed, v)) << count << " values";
    }
}

TEST(SplitTileCodec, LargestResidualsRoundTrip) {
    Random rnd(7);
    for (const int kind : {14, 17}) {
        const Values v = tileOfKind(kind, rnd);
        EXPECT_TRUE(unpacksTo(split_codec::pack(v.data()), v)) << "kind " << kind;
    }
}

TEST(SplitTileCodec, PackingIsTheSameEveryTime) {
    Random rnd(8);
    for (int kind = 0; kind < kTileKinds; ++kind) {
        const Values v = tileOfKind(kind, rnd);
        EXPECT_EQ(split_codec::pack(v.data()), split_codec::pack(v.data())) << "kind " << kind;
    }
}

// ---- Bytes the codec didn't make ----

TEST(SplitTileCodec, UnknownFormsAndFlagsRefused) {
    Values out{};
    const std::uint8_t unknownForm[] = {2, 0, 0, 0, 0, 0, 0, 0, 0};
    EXPECT_FALSE(split_codec::unpack(unknownForm, sizeof unknownForm, out.data()));
    const std::uint8_t shortFlat[] = {0, 1, 2, 3};
    EXPECT_FALSE(split_codec::unpack(shortFlat, sizeof shortFlat, out.data()));
    EXPECT_FALSE(split_codec::unpack(shortFlat, 0, out.data()));
    QByteArray badFlags = header(4, {Constant, Constant, Constant, Constant});
    for (int c = 0; c < kChannels; ++c)
        appendU16(badFlags, 1);
    badFlags += qCompress(QByteArray());
    EXPECT_FALSE(split_codec::unpack(bytesOf(badFlags), std::size_t(badFlags.size()), out.data()));
}

TEST(SplitTileCodec, StraightWordsRefused) {
    QByteArray b = header(kStraightFlag, {Words, Constant, Constant, Constant});
    for (int c = 1; c < kChannels; ++c)
        appendU16(b, 0);
    b += qCompress(QByteArray(kPixels * 2, '\0'));
    Values out{};
    EXPECT_FALSE(split_codec::unpack(bytesOf(b), std::size_t(b.size()), out.data()));
}

TEST(SplitTileCodec, PlaceOutsidePaletteRefused) {
    QByteArray b = header(0, {Palette, Constant, Constant, Constant});
    for (int c = 1; c < kChannels; ++c)
        appendU16(b, kTop);
    b.append(char(1));  // two entries
    QByteArray body;
    appendU16(body, 0);
    appendU16(body, 1000);
    QByteArray plane(kPixels, '\0');
    plane[100] = 5;  // place 5 of 2
    body += plane;
    b += qCompress(body);
    Values out{};
    EXPECT_FALSE(split_codec::unpack(bytesOf(b), std::size_t(b.size()), out.data()));
}

TEST(SplitTileCodec, FallingPaletteRefused) {
    QByteArray b = header(0, {Palette, Constant, Constant, Constant});
    for (int c = 1; c < kChannels; ++c)
        appendU16(b, kTop);
    b.append(char(1));
    QByteArray body;
    appendU16(body, 1000);
    appendU16(body, 0);
    body += QByteArray(kPixels, '\0');
    b += qCompress(body);
    Values out{};
    EXPECT_FALSE(split_codec::unpack(bytesOf(b), std::size_t(b.size()), out.data()));
}

TEST(SplitTileCodec, WrongBodyLengthsRefused) {
    Values out{};
    for (const int length : {0, kPixels - 1, kPixels + 1, 4 * kPixels * 2 + 1}) {
        QByteArray b = header(0, {Levels, Constant, Constant, Constant});
        for (int c = 1; c < kChannels; ++c)
            appendU16(b, 0);
        b += qCompress(QByteArray(length, '\0'));
        EXPECT_FALSE(split_codec::unpack(bytesOf(b), std::size_t(b.size()), out.data())) << length << " bytes";
    }
}

// A claimed size past the most a tile can hold is refused before anything is unpacked (and allocated).
TEST(SplitTileCodec, HugeClaimedSizeRefused) {
    QByteArray b = header(0, {Words, Words, Words, Words});
    QByteArray z = qCompress(QByteArray(kPixels * 2 * kChannels, '\0'));
    z[0] = char(0x7F);
    z[1] = z[2] = z[3] = char(0xFF);
    b += z;
    Values out{};
    EXPECT_FALSE(split_codec::unpack(bytesOf(b), std::size_t(b.size()), out.data()));
}

// A stream that holds more than its prefix claims (here 100 KB of zeros behind a claim of one plane) is refused: it is inflated
// into a tile's worth and no further, never into whatever it holds.
TEST(SplitTileCodec, StreamLongerThanClaimRefused) {
    QByteArray b = header(0, {Levels, Constant, Constant, Constant});
    for (int c = 1; c < kChannels; ++c)
        appendU16(b, 0);
    constexpr int kOverrun = 100000;
    QByteArray z = qCompress(QByteArray(kPixels + kOverrun, '\0'));
    z[0] = 0;  // the prefix claims one plane of bytes
    z[1] = 0;
    z[2] = char(kPixels >> 8);
    z[3] = char(kPixels & 0xFF);
    b += z;
    Values out{};
    EXPECT_FALSE(split_codec::unpack(bytesOf(b), std::size_t(b.size()), out.data()));
}

// Damaged blobs of every kind: cut short, bits flipped, bytes changed, lengths changed. Each must be refused or unpack to some
// tile, never crash, read or write out of bounds (the sanitizer presets run this), hang or allocate past a tile's worth.
TEST(SplitTileCodec, DamagedBlobsAreHandledSafely) {
    const QuietQt quiet;
    const int damaged = envOr("DOODLEBOLD_SPLIT_FUZZ", kDefaultDamagedBlobs);
    Random rnd(42);
    std::vector<QByteArray> blobs;
    for (int kind = 0; kind < kTileKinds; ++kind) {
        const Values v = tileOfKind(kind, rnd);
        blobs.push_back(split_codec::pack(v.data()));
    }
    Values out{};
    for (const QByteArray& blob : blobs)  // every cut short of the whole is refused
        for (qsizetype n = 0; n < blob.size(); n += 1 + blob.size() / 64)
            EXPECT_FALSE(split_codec::unpack(bytesOf(blob), std::size_t(n), out.data())) << "cut to " << n;
    for (int i = 0; i < damaged; ++i) {
        QByteArray b = blobs[std::size_t(rnd.below(int(blobs.size())))];
        switch (rnd.below(4)) {
        case 0:  // flip a few bits
            for (int k = 1 + rnd.below(4); k > 0; --k) {
                const int at = rnd.below(int(b.size()));
                b[at] = char(b[at] ^ (1 << rnd.below(8)));
            }
            break;
        case 1:  // change a byte of the header or of the claimed size
            b[rnd.below(std::min<int>(int(b.size()), 16))] = char(rnd.below(256));
            break;
        case 2:  // add bytes
            for (int k = 1 + rnd.below(8); k > 0; --k)
                b.append(char(rnd.below(256)));
            break;
        default:  // random bytes after a valid header
            for (qsizetype k = 6; k < b.size(); ++k)
                b[k] = char(rnd.below(256));
            break;
        }
        (void)split_codec::unpack(bytesOf(b), std::size_t(b.size()), out.data());
    }
}
