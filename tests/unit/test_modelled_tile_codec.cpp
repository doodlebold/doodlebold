#include "ThreadCheck.h"
#include "TileKinds.h"

#include "core/io/ModelledTileCodec.h"

#include <QByteArray>

#include <array>
#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

// The Modelled tile codec (ModelledTileCodec.h) on its own: every kind of tile comes back to the bit, every bit length at every
// width of value and the range coder's extremes are met, and bytes it didn't make are refused without reading or writing out of
// bounds. The same tests are built twice: in the unit tests, with the codec built as the library is (-O2), and in
// doodlebold_modelled_codec_tests, with the codec built as test code (-O1), as the Split codec's are. Longer runs:
// DOODLEBOLD_MODELLED_TILES=<tiles of each kind> and DOODLEBOLD_MODELLED_FUZZ=<damaged blobs>.

using namespace doodlebold;
using namespace doodlebold::testing::tile_kinds;

namespace {

constexpr int kDefaultTilesEachKind = 40;
constexpr int kDefaultDamagedBlobs = thread_check::rounds(20000, 10000);
// The packed form's fields (ModelledTileCodec.cpp): the form byte, the flags byte, a byte for each channel, then constants and
// palettes, then the coder's length (u32) and bytes, then the raw bits.
constexpr int kFormByte = 0;
constexpr int kFlagsByte = 1;
constexpr int kFirstChannelByte = 2;
constexpr int kAfterChannelBytes = kFirstChannelByte + kChannels;
constexpr std::uint8_t kFlat = 0;
constexpr std::uint8_t kPlanned = 1;
constexpr std::uint8_t kStraightFlag = 1;
constexpr std::uint8_t kGreenFlag = 4;
constexpr int kFlatBytes = 1 + kChannels * 2;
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
    return modelled_codec::unpack(bytesOf(packed), std::size_t(packed.size()), back.data()) && back == v;
}

bool refused(const QByteArray& packed) {
    Values back{};
    return !modelled_codec::unpack(bytesOf(packed), std::size_t(packed.size()), back.data());
}

void appendU16(QByteArray& b, int v) {
    b.append(char(v & 0xFF));
    b.append(char(v >> 8));
}

// Where a planned blob's coder length is: after its header's constants and palettes.
int streamLengthAt(const QByteArray& b) {
    int at = kAfterChannelBytes;
    for (int c = 0; c < kChannels; ++c)
        if (std::uint8_t(b[kFirstChannelByte + c]) == Constant)
            at += 2;
    for (int c = 0; c < kChannels; ++c)
        if (std::uint8_t(b[kFirstChannelByte + c]) == Palette)
            at += 1 + 2 * (std::uint8_t(b[at]) + 1);
    return at;
}

std::uint32_t streamLength(const QByteArray& b) {
    const int at = streamLengthAt(b);
    std::uint32_t n = 0;
    for (int k = 0; k < 4; ++k)
        n |= std::uint32_t(std::uint8_t(b[at + k])) << (8 * k);
    return n;
}

void setStreamLength(QByteArray& b, std::uint32_t n) {
    const int at = streamLengthAt(b);
    for (int k = 0; k < 4; ++k)
        b[at + k] = char((n >> (8 * k)) & 0xFF);
}

// An opaque tile whose first row, in each colour channel, steps by every power of two below `bits`, up and down, wrapping past the
// top: so every bit length a residual can have, 0 … bits, is coded (the first row is predicted from the left alone). `scale` turns
// a coded value into the word (257 for levels); the rest of the colour is 0.
Values everyStep(int bits, int scale) {
    Values v{};
    for (int i = 0; i < kPixels; ++i)
        v[std::size_t(i * kChannels + kAlpha)] = kTop;
    const int span = 1 << bits;
    int value = 0, x = 0;
    for (int k = 0; k < bits && x < kSide; ++k)
        for (const int sign : {1, -1})
            if (x < kSide) {
                value = ((value + sign * (1 << k)) % span + span) % span;
                for (int c = 0; c < kAlpha; ++c)
                    at(v, x, 0, c) = std::uint16_t(value * scale);
                ++x;
            }
    return v;
}

}  // namespace

TEST(ModelledTileCodec, EveryKindRoundTrips) {
    const int each = envOr("DOODLEBOLD_MODELLED_TILES", kDefaultTilesEachKind);
    Random rnd(5);
    for (int kind = 0; kind < kTileKinds; ++kind)
        for (int n = 0; n < each; ++n) {
            const Values v = tileOfKind(kind, rnd);
            ASSERT_TRUE(unpacksTo(modelled_codec::pack(v.data()), v)) << "kind " << kind << ", tile " << n;
        }
}

TEST(ModelledTileCodec, FlatTileIsOnePixel) {
    Values v{};
    for (int i = 0; i < kPixels; ++i)
        std::memcpy(v.data() + i * kChannels, std::array<std::uint16_t, kChannels>{1, 2, 3, 4}.data(), 8);
    const QByteArray packed = modelled_codec::pack(v.data());
    EXPECT_EQ(packed.size(), kFlatBytes);
    EXPECT_EQ(std::uint8_t(packed[kFormByte]), kFlat);
    EXPECT_TRUE(unpacksTo(packed, v));
}

// Every residual bit length, 0 to the channel's width, as words, as 8-bit levels and as places in palettes of every size.
TEST(ModelledTileCodec, EveryBitLengthRoundTrips) {
    for (const auto& [bits, scale] : std::vector<std::pair<int, int>>{{16, 1}, {8, kLevelStep}}) {
        const Values v = everyStep(bits, scale);
        EXPECT_TRUE(unpacksTo(modelled_codec::pack(v.data()), v)) << bits << " bits";
    }
    // An opaque tile whose colour is a palette of `entries` values spread over the words, its places running through every
    // residual a place can have.
    for (int entries = 2; entries <= 256; entries = entries < 16 ? entries + 1 : entries * 2) {
        Values v{};
        const int placeBits = int(std::bit_width(unsigned(entries - 1)));
        for (int y = 0; y < kSide; ++y)
            for (int x = 0; x < kSide; ++x) {
                const int place = (x * 37 + y * 11 + (x >> 2) * (1 << (placeBits - 1))) % entries;
                for (int c = 0; c < kAlpha; ++c)
                    at(v, x, y, c) = std::uint16_t(place * (kTop / entries));  // not 8-bit levels, which a span of 256 would be
                at(v, x, y, kAlpha) = kTop;
            }
        const QByteArray packed = modelled_codec::pack(v.data());
        EXPECT_EQ(std::uint8_t(packed[kFirstChannelByte]), Palette) << entries << " entries";
        EXPECT_TRUE(unpacksTo(packed, v)) << entries << " entries";
    }
}

// The largest residuals both ways, 0 next to 65535, in every channel: the longest tokens and the wrap.
TEST(ModelledTileCodec, LargestResidualsRoundTrip) {
    Values v{};
    for (int y = 0; y < kSide; ++y)
        for (int x = 0; x < kSide; ++x)
            for (int c = 0; c < kChannels; ++c)
                at(v, x, y, c) = std::uint16_t((x + y + c) % 2 ? kTop : 0);
    EXPECT_TRUE(unpacksTo(modelled_codec::pack(v.data()), v));
}

// Long runs the model comes to expect almost surely, broken now and then by the least expected value: the probabilities at their
// limits, the range at its narrowest, and runs of bytes the coder carries into.
TEST(ModelledTileCodec, ExtremeProbabilitiesRoundTrip) {
    constexpr int kEvery = 509;  // a prime, so the breaks fall at every place in a row
    for (const int surprise : {1, kTop, kTop / 2, 2}) {
        Values v{};
        for (int i = 0; i < kPixels; ++i)
            for (int c = 0; c < kChannels; ++c)
                v[std::size_t(i * kChannels + c)] = std::uint16_t(i % kEvery == kEvery - 1 ? surprise : kTop);
        EXPECT_TRUE(unpacksTo(modelled_codec::pack(v.data()), v)) << surprise;
    }
}

// Red and blue leaning on green's residual is taken where it packs smaller (green-led noise), and comes back.
TEST(ModelledTileCodec, GreenLeaningRoundTrips) {
    Random rnd(9);
    Values v{};
    for (int y = 0; y < kSide; ++y)
        for (int x = 0; x < kSide; ++x) {
            const int g = rnd.below(kTop - 2000);
            at(v, x, y, 0) = std::uint16_t(g + 1000 + rnd.below(30));
            at(v, x, y, 1) = std::uint16_t(g);
            at(v, x, y, 2) = std::uint16_t(g + 500 + rnd.below(30));
            at(v, x, y, kAlpha) = kTop;
        }
    const QByteArray packed = modelled_codec::pack(v.data());
    EXPECT_TRUE(std::uint8_t(packed[kFlagsByte]) & kGreenFlag);
    EXPECT_TRUE(unpacksTo(packed, v));
}

TEST(ModelledTileCodec, PackingIsTheSameEveryTime) {
    Random rnd(11);
    for (int kind = 0; kind < kTileKinds; ++kind) {
        const Values v = tileOfKind(kind, rnd);
        EXPECT_EQ(modelled_codec::pack(v.data()), modelled_codec::pack(v.data())) << kind;
    }
}

// ---- Bytes the codec didn't make ----

TEST(ModelledTileCodec, UnknownFormsAndFlagsRefused) {
    Random rnd(3);
    const Values v = tileOfKind(2, rnd);  // a gradient: planned, every channel as words
    const QByteArray good = modelled_codec::pack(v.data());
    ASSERT_EQ(std::uint8_t(good[kFormByte]), kPlanned);
    QByteArray b = good;
    b[kFormByte] = char(2);
    EXPECT_TRUE(refused(b)) << "form";
    b = good;
    b[kFlagsByte] = char(good[kFlagsByte] | 8);
    EXPECT_TRUE(refused(b)) << "flag";
    b = good;
    b[kFirstChannelByte] = char(4);
    EXPECT_TRUE(refused(b)) << "kind";
    b = good;
    b[kFlagsByte] = char(good[kFlagsByte] | kStraightFlag);  // straight colour is levels, never words
    EXPECT_TRUE(refused(b)) << "straight words";
    b = good;
    b[kFirstChannelByte + 1] = char(Levels);  // green coded otherwise than red and blue: it can't lead
    b[kFlagsByte] = char(good[kFlagsByte] | kGreenFlag);
    EXPECT_TRUE(refused(b)) << "green leading channels unlike it";
}

TEST(ModelledTileCodec, FlatOfOtherLengthsRefused) {
    QByteArray flat;
    flat.append(char(kFlat));
    for (int c = 0; c < kChannels; ++c)
        appendU16(flat, c);
    Values out{};
    ASSERT_TRUE(modelled_codec::unpack(bytesOf(flat), std::size_t(flat.size()), out.data()));
    EXPECT_TRUE(refused(flat.left(kFlatBytes - 1)));
    EXPECT_TRUE(refused(flat + QByteArray(1, '\0')));
}

// A palette of one entry, entries not rising, an entry or a constant past an 8-bit level in a straight tile: refused.
TEST(ModelledTileCodec, BadPalettesAndConstantsRefused) {
    const auto planned = [](std::uint8_t flags, std::array<std::uint8_t, kChannels> kinds) {
        QByteArray b;
        b.append(char(kPlanned));
        b.append(char(flags));
        for (const auto k : kinds)
            b.append(char(k));
        return b;
    };
    const auto withEnd = [](QByteArray b) {  // an empty coder stream and no raw bits: refused or not by the header alone
        b.append(QByteArray(4, '\0'));
        return b;
    };
    QByteArray one = planned(0, {Palette, Constant, Constant, Constant});
    one.append(char(0));  // a single entry
    appendU16(one, 5);
    for (int c = 0; c < 3; ++c)
        appendU16(one, 0);
    EXPECT_TRUE(refused(withEnd(one))) << "one entry";
    for (const auto& [a, b] : std::vector<std::pair<int, int>>{{9, 9}, {9, 3}}) {
        QByteArray p = planned(0, {Constant, Constant, Constant, Palette});
        for (int c = 0; c < 3; ++c)
            appendU16(p, 0);
        p.append(char(1));
        appendU16(p, a);
        appendU16(p, b);
        EXPECT_TRUE(refused(withEnd(p))) << a << ", " << b;
    }
    QByteArray straight = planned(kStraightFlag, {Constant, Constant, Constant, Constant});
    appendU16(straight, 256);  // past the last level
    for (int c = 0; c < 3; ++c)
        appendU16(straight, 0);
    EXPECT_TRUE(refused(withEnd(straight))) << "straight constant";
}

// The coder's stream must end exactly where its length says, and the raw bits exactly at the blob's end: a length one off either
// way, a byte added or taken away, a first coder byte that isn't 0 (the encoder's always is), all refused.
TEST(ModelledTileCodec, StreamsMustEndExactly) {
    Random rnd(4);
    const Values v = tileOfKind(2, rnd);
    const QByteArray good = modelled_codec::pack(v.data());
    ASSERT_TRUE(unpacksTo(good, v));
    const std::uint32_t length = streamLength(good);
    for (const std::uint32_t wrong : {length - 1, length + 1, 0u, 0xFFFFFFFFu}) {
        QByteArray b = good;
        setStreamLength(b, wrong);
        EXPECT_TRUE(refused(b)) << "length " << wrong;
    }
    EXPECT_TRUE(refused(good + QByteArray(1, '\0'))) << "a byte added";
    EXPECT_TRUE(refused(good.left(good.size() - 1))) << "a byte taken away";
    QByteArray first = good;
    const int coderAt = streamLengthAt(good) + 4;
    first[coderAt] = char(1);
    EXPECT_TRUE(refused(first)) << "first coder byte";
}

// Damaged blobs of every kind: cut short, bits flipped, bytes changed, bytes added, lengths changed. Each must be refused or
// unpack to some tile, never crash, read or write out of bounds (the sanitizer presets run this) or hang. Every cut short of the
// whole is refused.
TEST(ModelledTileCodec, DamagedBlobsAreHandledSafely) {
    const int damaged = envOr("DOODLEBOLD_MODELLED_FUZZ", kDefaultDamagedBlobs);
    Random rnd(42);
    std::vector<QByteArray> blobs;
    for (int kind = 0; kind < kTileKinds; ++kind) {
        const Values v = tileOfKind(kind, rnd);
        blobs.push_back(modelled_codec::pack(v.data()));
    }
    for (const QByteArray& blob : blobs)
        for (qsizetype n = 0; n < blob.size(); n += 1 + blob.size() / 64)
            EXPECT_TRUE(refused(blob.left(n))) << "cut to " << n << " of " << blob.size();
    Values out{};
    for (int i = 0; i < damaged; ++i) {
        QByteArray b = blobs[std::size_t(rnd.below(int(blobs.size())))];
        switch (rnd.below(5)) {
        case 0:  // flip a few bits
            for (int k = 1 + rnd.below(4); k > 0; --k) {
                const int at = rnd.below(int(b.size()));
                b[at] = char(b[at] ^ (1 << rnd.below(8)));
            }
            break;
        case 1:  // change a byte of the header or the coder's length
            b[rnd.below(std::min<int>(int(b.size()), 24))] = char(rnd.below(256));
            break;
        case 2:  // add bytes
            for (int k = 1 + rnd.below(8); k > 0; --k)
                b.append(char(rnd.below(256)));
            break;
        case 3:  // the coder's length changed
            if (std::uint8_t(b[kFormByte]) == kPlanned)
                setStreamLength(b, std::uint32_t(rnd.below(int(b.size()) + 64)));
            break;
        default:  // random bytes after a valid header
            for (qsizetype k = kAfterChannelBytes; k < b.size(); ++k)
                b[k] = char(rnd.below(256));
            break;
        }
        (void)modelled_codec::unpack(bytesOf(b), std::size_t(b.size()), out.data());
    }
}
