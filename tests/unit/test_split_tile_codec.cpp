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

namespace {

constexpr int kSide = Tile::kSize;
constexpr int kPixels = kSide * kSide;
constexpr int kChannels = 4;
constexpr int kAlpha = 3;
constexpr int kLevelStep = 257;
constexpr int kTop = 65535;
constexpr int kTileKinds = 18;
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

using Values = std::array<std::uint16_t, Tile::kValues>;

int envOr(const char* name, int fallback) {
    const QByteArray v = qgetenv(name);
    return v.isEmpty() ? fallback : v.toInt();
}

// A random number below n from the generator's raw output, so a seed gives the same tiles with every standard library.
struct Random {
    std::mt19937 g;
    explicit Random(std::uint32_t seed) : g(seed) {}
    int below(int n) { return int(g() % std::uint32_t(n)); }
};

std::uint16_t& at(Values& v, int x, int y, int c) {
    return v[std::size_t((y * kSide + x) * kChannels + c)];
}

std::uint16_t premultiplied(int level, int alphaLevel) {
    return std::uint16_t(mulChannel(level * kLevelStep, alphaLevel * kLevelStep));
}

void straightPixel(Values& v, int x, int y, int r, int g, int b, int a) {
    at(v, x, y, 0) = premultiplied(r, a);
    at(v, x, y, 1) = premultiplied(g, a);
    at(v, x, y, 2) = premultiplied(b, a);
    at(v, x, y, kAlpha) = std::uint16_t(a * kLevelStep);
}

// A tile of one of the kinds below, each aimed at a path of the codec.
Values tileOfKind(int kind, Random& rnd) {
    Values v{};
    const auto each = [&](auto f) {
        for (int y = 0; y < kSide; ++y)
            for (int x = 0; x < kSide; ++x)
                f(x, y);
    };
    switch (kind) {
    case 0:  // 16-bit noise, colour above alpha too: nothing to say, Raw packs smaller
        for (auto& w : v)
            w = std::uint16_t(rnd.below(kTop + 1));
        break;
    case 1:  // premultiplied noise
        each([&](int x, int y) {
            const int a = rnd.below(kTop + 1);
            for (int c = 0; c < kAlpha; ++c)
                at(v, x, y, c) = std::uint16_t(rnd.below(a + 1));
            at(v, x, y, kAlpha) = std::uint16_t(a);
        });
        break;
    case 2:  // a smooth 16-bit gradient with a little noise: what the median predictor is for
        each([&](int x, int y) {
            for (int c = 0; c < kChannels; ++c)
                at(v, x, y, c) = std::uint16_t(std::clamp(x * 700 + y * 300 * (c + 1) + rnd.below(40), 0, kTop));
        });
        break;
    case 3: {  // hard-edged blocks of a few 16-bit colours: palettes
        std::array<std::array<std::uint16_t, kChannels>, 5> colours{};
        for (auto& col : colours)
            for (auto& w : col)
                w = std::uint16_t(rnd.below(kTop + 1));
        each([&](int x, int y) {
            const auto& col = colours[std::size_t(((x / 9) + (y / 7) * 3) % 5)];
            for (int c = 0; c < kChannels; ++c)
                at(v, x, y, c) = col[std::size_t(c)];
        });
        break;
    }
    case 4:  // 8-bit levels, noise
        for (auto& w : v)
            w = std::uint16_t(rnd.below(256) * kLevelStep);
        break;
    case 5:  // 8-bit levels, a gradient, opaque
        each([&](int x, int y) {
            for (int c = 0; c < kAlpha; ++c)
                at(v, x, y, c) = std::uint16_t(((x * 3 + y * (c + 1)) % 256) * kLevelStep);
            at(v, x, y, kAlpha) = kTop;
        });
        break;
    case 6:  // 8-bit levels with one value one off: no longer levels
        for (auto& w : v)
            w = std::uint16_t(rnd.below(256) * kLevelStep);
        v[std::size_t(rnd.below(Tile::kValues))] ^= 1;
        break;
    case 7:  // 8-bit straight colour times 8-bit alpha, as an imported picture with transparency
        each([&](int x, int y) { straightPixel(v, x, y, rnd.below(256), rnd.below(256), rnd.below(256), rnd.below(256)); });
        break;
    case 8: {  // the same with one colour word one off where alpha is whole (so its words are levels): not straight any more
        each([&](int x, int y) { straightPixel(v, x, y, rnd.below(256), rnd.below(256), rnd.below(256), 1 + rnd.below(255)); });
        const int x = rnd.below(kSide), y = rnd.below(kSide);
        straightPixel(v, x, y, rnd.below(256), rnd.below(256), rnd.below(256), 255);
        std::uint16_t& w = at(v, x, y, rnd.below(kAlpha));
        w = std::uint16_t(w == 0 ? 1 : w - 1);
        break;
    }
    case 9:  // mostly clear: a soft blob, colour 0 where alpha is 0
        each([&](int x, int y) {
            const int d2 = (x - 30) * (x - 30) + (y - 34) * (y - 34);
            if (d2 < 400) {
                const int a = kTop - d2 * 150;
                at(v, x, y, 0) = std::uint16_t(a / 2);
                at(v, x, y, 2) = std::uint16_t(a / 3 + rnd.below(3));
                at(v, x, y, kAlpha) = std::uint16_t(a);
            }
        });
        break;
    case 10:  // the same with colour under a clear pixel: clear colour must be coded after all
        each([&](int x, int y) {
            if ((x + y) % 5 == 0) {
                at(v, x, y, 1) = std::uint16_t(rnd.below(kTop));
                at(v, x, y, kAlpha) = std::uint16_t(1 + rnd.below(kTop));
            }
        });
        at(v, 63, 63, 0) = 7;  // under alpha 0
        at(v, 63, 63, kAlpha) = 0;
        break;
    case 11:  // one pixel on an empty tile
        at(v, rnd.below(kSide), rnd.below(kSide), rnd.below(kChannels)) = std::uint16_t(1 + rnd.below(kTop));
        break;
    case 12: {  // flat: one pixel everywhere
        std::array<std::uint16_t, kChannels> p{};
        for (auto& w : p)
            w = std::uint16_t(rnd.below(kTop + 1));
        each([&](int x, int y) { std::memcpy(&at(v, x, y, 0), p.data(), sizeof p); });
        break;
    }
    case 13: {  // each channel from a set of 2 … 300 widely spaced values: palettes up to 256, words past it
        for (int c = 0; c < kChannels; ++c) {
            const int count = 2 + rnd.below(299);
            auto set = std::vector<std::uint16_t>(std::size_t(count));
            for (auto& w : set)
                w = std::uint16_t(rnd.below(kTop + 1));
            each([&](int x, int y) { at(v, x, y, c) = set[std::size_t(rnd.below(count))]; });
        }
        break;
    }
    case 14:  // values next to 0 and 65535: wrapping residuals
        for (auto& w : v)
            w = std::uint16_t(rnd.below(2) ? rnd.below(3) : kTop - rnd.below(3));
        break;
    case 15:  // constant channels beside noisy ones
        each([&](int x, int y) {
            at(v, x, y, 0) = 1234;
            at(v, x, y, 1) = std::uint16_t(rnd.below(kTop + 1));
            at(v, x, y, 2) = 0;
            at(v, x, y, kAlpha) = kTop;
        });
        break;
    case 16:  // every alpha level, straight colour
        each([&](int x, int y) { straightPixel(v, x, y, (x * 4) % 256, (y * 4) % 256, rnd.below(256), (y * kSide + x) % 256); });
        break;
    case 17:  // a checkerboard of 0 and 65535: the largest residuals both ways
        each([&](int x, int y) {
            for (int c = 0; c < kChannels; ++c)
                at(v, x, y, c) = std::uint16_t((x + y + c) % 2 ? kTop : 0);
        });
        break;
    default: break;
    }
    return v;
}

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
