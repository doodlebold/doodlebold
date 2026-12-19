// Research for a lossless tile packing of Doodlebold's own (phase 1: prototype and measure; no file format is changed).
//
//   doodlebold_lossless_tile_bench [--repeat <n>] [--only <variant>] [--parallel] <file.tiles>...
//   doodlebold_lossless_tile_bench --convert <plugin folder> <helper> <picture> <out.doodle>
//   doodlebold_lossless_tile_bench --frames <folder of pictures> <every nth> <out.tiles>
//   doodlebold_lossless_tile_bench --file <in.doodle> <folder> [<runs>]
//
// --file opens a .doodle, saves it as the builds before kSplitTilesVersion did and as this one does (Split tiles), opens both
// again and compares every layer's every tile with what was first opened, timing each (best of the runs, on every core and on one).
// It also keeps the first opening's tiles, layer by layer, as .tiles in the folder, to compare with another reader's.
//
// --convert opens a picture through the format plugins in the folder (each run in the helper given, as Doodlebold runs them) and
// saves it as .doodle, to make a corpus; run it with a home folder of its own, as it keeps the plugins' copies and settings there.
// --parallel also times decoding all of a file's tiles on every core, through parallelFor as the reader decodes them (wall clock,
// best of --repeat).
// --frames writes every nth picture into a layer of its size as Add Video does (TiledImage::writeImage) and keeps the tiles.
// For an animation's 8-bit tiles today's file takes EightBitPlanes where it saves kLeastEightBitSaving: the "today-anim" row.
// A .tiles file is what doodlebold_brush_pixels --dump writes: for each tile its place (two i32) and its 64 × 64 premultiplied
// RGBA pixels (16-bit words, interleaved). Every tile is packed by every variant, unpacked again and checked value for value,
// and both ways are timed on one thread (best of --repeat runs, default 3). Today's packing (DoodleFormat.cpp's encodeValues: the
// smaller of qCompress of the raw words or of per-channel horizontal deltas as low and high byte planes) is rebuilt here as the
// baseline. The variants, each built on the one before:
//   today      encodeValues as it is
//   split      the transforms below (flat tiles, constant channels, 8-bit channels, straight 8-bit colour, no colour where
//              alpha is 0), then today's deltas and planes and qCompress
//   med-zlib   the transforms, the median edge predictor (LOCO-I / JPEG-LS), residuals as byte planes, qCompress
//   pal-zlib   med-zlib with the palettes below
//   rc-nopal   the transforms, the predictor, residuals as bit-length tokens in an adaptive binary range coder (contexts from
//              the local gradient) and their remaining bits raw; per pixel "same as left / above / above right / above left"
//              decisions; red's and blue's residuals taken from green's or not, whichever is smaller
//   rc         rc-nopal, and a channel with few distinct values coded as places in a list of them (a palette per channel)
//   ans        rc's model with static per-tile tables and rANS (Duda) in place of the adaptive range coder, for speed
//   ans-no…    ans without one of its parts: the split (straight colour, 8-bit channels, clear colour), the palettes, the copy
//              decisions, or red and blue from green
//   x|today    per tile the smaller of x and today
// The methods are textbook ones (LOCO-I's predictor, Golomb-style bit-length classes, binary range coding as in Martin's 1979
// paper and the public LZMA specification), written here from their descriptions.

#include "core/animation/FrameLayers.h"
#include "core/animation/FrameTileCodec.h"
#include "core/io/DoodleFormat.h"
#include "core/io/FileIo.h"
#include "core/util/CpuCores.h"
#include "core/io/FormatRegistry.h"
#include "core/io/PluginHost.h"
#include "core/io/PluginLoader.h"
#include "core/io/SplitTileCodec.h"
#include "core/raster/Channel.h"
#include "core/raster/TiledImage.h"
#include "core/util/ParallelFor.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QString>
#include <QStringList>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

using namespace doodlebold;

namespace {

constexpr int kSide = Tile::kSize;
constexpr int kPixels = kSide * kSide;
constexpr int kChannels = 4;
constexpr int kRed = 0, kGreen = 1, kBlue = 2, kAlpha = 3;
constexpr int kEightBitStep = 257;  // a 16-bit word that is exactly an 8-bit level: level × 257
constexpr int kWideBits = 16;
constexpr int kNarrowBits = 8;
constexpr int kDefaultRepeats = 3;

using Pixels = std::array<std::uint16_t, Tile::kValues>;

struct TileRecord {
    std::int32_t x = 0, y = 0;
    Pixels px{};
};

std::vector<TileRecord> readTiles(const QString& path) {
    QFile f(path);
    std::vector<TileRecord> out;
    if (!f.open(QIODevice::ReadOnly))
        return out;
    TileRecord r;
    std::array<std::int32_t, 2> place{};
    while (f.read(reinterpret_cast<char*>(place.data()), sizeof place) == sizeof place) {
        if (f.read(reinterpret_cast<char*>(r.px.data()), sizeof r.px) != qint64(sizeof r.px))
            break;
        r.x = place[0];
        r.y = place[1];
        out.push_back(r);
    }
    return out;
}

// ---- Today's packing, rebuilt (DoodleFormat.cpp's encodeValues / decodeValues, four channels) ----

QByteArray todayEncode(const Pixels& v) {
    QByteArray raw(Tile::kValues * 2, Qt::Uninitialized);
    for (int i = 0; i < Tile::kValues; ++i) {
        raw[2 * i] = char(v[std::size_t(i)] & 0xFF);
        raw[2 * i + 1] = char(v[std::size_t(i)] >> 8);
    }
    QByteArray planes(Tile::kValues * 2, Qt::Uninitialized);
    char* lo = planes.data();
    for (int c = 0; c < kChannels; ++c) {
        char* hi = lo + kPixels;
        for (int i = 0; i < kPixels; ++i) {
            const std::uint16_t left = (i % kSide) ? v[std::size_t((i - 1) * kChannels + c)] : 0;
            const auto d = std::uint16_t(v[std::size_t(i * kChannels + c)] - left);
            lo[i] = char(d & 0xFF);
            hi[i] = char(d >> 8);
        }
        lo += 2 * kPixels;
    }
    QByteArray a = qCompress(raw), b = qCompress(planes);
    if (b.size() < a.size()) {
        b.prepend(char(1));
        return b;
    }
    a.prepend(char(0));
    return a;
}

bool todayDecode(const QByteArray& blob, Pixels& v) {
    const QByteArray d = qUncompress(reinterpret_cast<const uchar*>(blob.constData()) + 1, blob.size() - 1);
    if (d.size() != Tile::kValues * 2)
        return false;
    const auto* p = reinterpret_cast<const std::uint8_t*>(d.constData());
    if (blob[0] == 0) {
        for (int i = 0; i < Tile::kValues; ++i)
            v[std::size_t(i)] = std::uint16_t(p[2 * i] | (p[2 * i + 1] << 8));
        return true;
    }
    for (int c = 0; c < kChannels; ++c) {
        const std::uint8_t* lo = p + std::size_t(c) * 2 * kPixels;
        const std::uint8_t* hi = lo + kPixels;
        std::uint16_t left = 0;
        for (int i = 0; i < kPixels; ++i) {
            if (i % kSide == 0)
                left = 0;
            left = std::uint16_t(left + (lo[i] | (hi[i] << 8)));
            v[std::size_t(i * kChannels + c)] = left;
        }
    }
    return true;
}

// An animation's tile as DoodleFormat.cpp's tileBlob writes it: EightBitPlanes for an 8-bit tile where that saves 1 KB or more.
constexpr int kFileEightBitLevel = 6;           // DoodleFormat.cpp's
constexpr qsizetype kLeastEightBitSaving = 1024;  // DoodleFormat.cpp's
constexpr char kEightBitCodec = 2;

QByteArray todayAnimEncode(const Pixels& v) {
    QByteArray blob = todayEncode(v);
    Tile t(Tile::Unset{});
    std::memcpy(t.px.data(), v.data(), sizeof v);
    if (!frame_codec::isEightBit(t))
        return blob;
    thread_local frame_codec::EightBitPacker packer(kFileEightBitLevel);
    const std::vector<std::uint8_t>& packed = packer.pack(t);
    if (packed.empty() || blob.size() - qsizetype(packed.size()) - 1 < kLeastEightBitSaving)
        return blob;
    blob = QByteArray(1, kEightBitCodec);
    blob.append(reinterpret_cast<const char*>(packed.data()), qsizetype(packed.size()));
    return blob;
}

bool todayAnimDecode(const QByteArray& blob, Pixels& v);

// ---- Phase 2: the real split codec (core/io/SplitTileCodec), with today's codecs as fallbacks ----

constexpr char kSplitCodec = 4;  // DoodleFormat.cpp's Codec::Split

QByteArray splitBlob(const Pixels& v) {
    QByteArray b = split_codec::pack(v.data());
    b.prepend(kSplitCodec);
    return b;
}

QByteArray rawBlob(const Pixels& v) {
    QByteArray raw(Tile::kValues * 2, Qt::Uninitialized);
    for (int i = 0; i < Tile::kValues; ++i) {
        raw[2 * i] = char(v[std::size_t(i)] & 0xFF);
        raw[2 * i + 1] = char(v[std::size_t(i)] >> 8);
    }
    QByteArray z = qCompress(raw);
    z.prepend(char(0));
    return z;
}

// Split, or Raw where Raw packs smaller, as DoodleFormat.cpp's splitOrRawBlob; or, with `today`, today's two codecs too.
QByteArray splitWithFallback(const Pixels& v, bool raw, bool today) {
    QByteArray best = splitBlob(v);
    const auto take = [&best](QByteArray other) {
        if (other.size() < best.size())
            best = std::move(other);
    };
    if (raw)
        take(rawBlob(v));
    if (today)
        take(todayEncode(v));
    return best;
}

bool splitOrTodayDecode(const QByteArray& b, Pixels& v) {
    if (!b.isEmpty() && b[0] == kSplitCodec)
        return split_codec::unpack(reinterpret_cast<const std::uint8_t*>(b.constData()) + 1, std::size_t(b.size() - 1), v.data());
    return todayAnimDecode(b, v);
}

// ---- Byte streams ----

struct Writer {
    std::vector<std::uint8_t> bytes;
    void u8(int b) { bytes.push_back(std::uint8_t(b)); }
    void u16(int v) {
        u8(v & 0xFF);
        u8(v >> 8);
    }
    void u32(std::uint32_t v) {
        for (int i = 0; i < 4; ++i)
            u8(int((v >> (8 * i)) & 0xFF));
    }
    void append(const std::vector<std::uint8_t>& b) { bytes.insert(bytes.end(), b.begin(), b.end()); }
};

struct Reader {
    const std::uint8_t* p;
    const std::uint8_t* end;
    bool ok = true;
    int u8() {
        if (p >= end) {
            ok = false;
            return 0;
        }
        return *p++;
    }
    int u16() {
        const int a = u8();
        return a | (u8() << 8);
    }
    std::uint32_t u32() {
        std::uint32_t v = 0;
        for (int i = 0; i < 4; ++i)
            v |= std::uint32_t(u8()) << (8 * i);
        return v;
    }
};

// Raw bits, least significant first.
struct BitWriter {
    std::vector<std::uint8_t> bytes;
    std::uint64_t acc = 0;
    int n = 0;
    void put(std::uint32_t v, int bits) {
        if (bits == 0)
            return;
        acc |= std::uint64_t(v) << n;
        n += bits;
        while (n >= 8) {
            bytes.push_back(std::uint8_t(acc & 0xFF));
            acc >>= 8;
            n -= 8;
        }
    }
    void flush() {
        if (n > 0)
            bytes.push_back(std::uint8_t(acc & 0xFF));
        acc = 0;
        n = 0;
    }
};

struct BitReader {
    const std::uint8_t* p;
    const std::uint8_t* end;
    std::uint64_t acc = 0;
    int n = 0;
    std::uint32_t get(int bits) {
        if (bits == 0)
            return 0;
        while (n < bits) {
            acc |= std::uint64_t(p < end ? *p++ : 0) << n;
            n += 8;
        }
        const auto v = std::uint32_t(acc & ((std::uint64_t(1) << bits) - 1));
        acc >>= bits;
        n -= bits;
        return v;
    }
};

// ---- Binary range coder (Martin 1979; carries as the LZMA specification describes) ----

constexpr int kProbBits = 12;                    // a probability is out of 4096
constexpr std::uint16_t kProbHalf = 1 << (kProbBits - 1);
constexpr int kAdaptShift = 4;                   // each bit moves its probability 1/16 of the way: fast for 4096-pixel tiles
constexpr std::uint32_t kRangeTop = 1u << 24;    // renormalise when the range falls under this
constexpr int kCoderTailBytes = 5;               // the low word's bytes still to write at the end

struct RangeEncoder {
    std::vector<std::uint8_t> out;
    std::uint64_t low = 0;
    std::uint32_t range = 0xFFFFFFFFu;
    std::uint8_t cache = 0;
    std::uint64_t cacheSize = 1;
    void shiftLow() {
        if (std::uint32_t(low) < 0xFF000000u || (low >> 32) != 0) {
            const auto carry = std::uint8_t(low >> 32);
            std::uint8_t temp = cache;
            do {
                out.push_back(std::uint8_t(temp + carry));
                temp = 0xFF;
            } while (--cacheSize != 0);
            cache = std::uint8_t(low >> 24);
        }
        ++cacheSize;
        low = (low & 0x00FFFFFFu) << 8;
    }
    void bit(std::uint16_t& p, int b) {
        const std::uint32_t bound = (range >> kProbBits) * p;
        if (!b) {
            range = bound;
            p = std::uint16_t(p + (((1 << kProbBits) - p) >> kAdaptShift));
        } else {
            low += bound;
            range -= bound;
            p = std::uint16_t(p - (p >> kAdaptShift));
        }
        while (range < kRangeTop) {
            range <<= 8;
            shiftLow();
        }
    }
    void finish() {
        for (int i = 0; i < kCoderTailBytes; ++i)
            shiftLow();
    }
};

struct RangeDecoder {
    const std::uint8_t* p;
    const std::uint8_t* end;
    std::uint32_t range = 0xFFFFFFFFu;
    std::uint32_t code = 0;
    int next() { return p < end ? *p++ : 0; }
    void start() {
        for (int i = 0; i < kCoderTailBytes; ++i)
            code = (code << 8) | std::uint32_t(next());
    }
    int bit(std::uint16_t& p16) {
        const std::uint32_t bound = (range >> kProbBits) * p16;
        int b;
        if (code < bound) {
            range = bound;
            p16 = std::uint16_t(p16 + (((1 << kProbBits) - p16) >> kAdaptShift));
            b = 0;
        } else {
            code -= bound;
            range -= bound;
            p16 = std::uint16_t(p16 - (p16 >> kAdaptShift));
            b = 1;
        }
        while (range < kRangeTop) {
            range <<= 8;
            code = (code << 8) | std::uint32_t(next());
        }
        return b;
    }
};

bool todayAnimDecode(const QByteArray& blob, Pixels& v) {
    if (!blob.isEmpty() && blob[0] == kEightBitCodec)
        return frame_codec::unpackEightBit(reinterpret_cast<const std::uint8_t*>(blob.constData()) + 1, std::size_t(blob.size() - 1),
                                           v.data());
    return todayDecode(blob, v);
}

// ---- What a tile holds, and the domain each channel is coded in ----

// Constant: one value for the whole tile. Narrow: every value is an 8-bit level (v × 257), coded as the level. Wide: 16-bit.
// Palette: the tile's few distinct values, listed once in order, and each value coded as its place in that list.
enum class ChannelKind : std::uint8_t {
    Constant = 0,
    Narrow = 1,
    Wide = 2,
    Palette = 3
};

// A channel takes a palette when it has at most this many distinct values: a drawn layer's tile has a few dozen.
constexpr int kPaletteMostEntries = 256;
// … and when its places need at least this many bits fewer than the span of its values: a list costs bytes, and places in
// a list of close values (a picture's levels) predict worse than the values, so a channel the list barely narrows keeps them.
constexpr int kPaletteLeastBitsSaved = 2;

// What a packing may use; the bench turns each off in turn to see what it brings.
struct PlanOptions {
    bool palette = true;
    bool split = true;          // straight 8-bit colour, 8-bit channels, no colour where alpha is 0
    bool copies = true;         // the copy decisions (rANS packing)
    bool subtractGreen = true;  // red and blue from green tried (rANS packing)
};

struct TilePlan {
    bool flat = false;             // every pixel the same: the pixel alone
    bool straight8 = false;        // every pixel is an 8-bit straight colour times an 8-bit alpha (as pictures are imported)
    bool skipClearColour = false;  // colour is 0 wherever alpha is 0, so it isn't coded there
    std::array<ChannelKind, kChannels> kind{};
    std::array<int, kChannels> constant{};
    std::array<std::vector<int>, kChannels> palette;
    std::array<int, kChannels> bits{};  // the bits of a coded value
};

// The 8-bit straight colour whose premultiplied word (TiledImage::premultiplied's rounding) is v under alpha a; -1 if none.
int straightLevel(int v, int a) {
    if (a == 0)
        return v == 0 ? 0 : -1;
    const int guess = int((std::int64_t(v) * 255 + a / 2) / a);
    for (int c = std::max(0, guess - 1); c <= std::min(255, guess + 1); ++c)
        if (mulChannel(c * kEightBitStep, a) == v)
            return c;
    return -1;
}

// The tile in its coding domain: per channel, the values coded.
struct Domain {
    std::array<std::array<std::int32_t, kPixels>, kChannels> v;
};

bool isFlat(const Pixels& px) {
    for (int i = 1; i < kPixels; ++i)
        if (std::memcmp(&px[std::size_t(i * kChannels)], &px[0], kChannels * sizeof(std::uint16_t)) != 0)
            return false;
    return true;
}

TilePlan planTile(const Pixels& px, Domain& d, PlanOptions opt) {
    TilePlan plan;
    plan.flat = isFlat(px);
    if (plan.flat)
        return plan;
    plan.skipClearColour = opt.split;
    plan.straight8 = opt.split;
    for (int i = 0; i < kPixels; ++i) {
        const int a = px[std::size_t(i * kChannels + kAlpha)];
        if (a % kEightBitStep != 0)
            plan.straight8 = false;
        for (int c = 0; c < kAlpha; ++c) {
            const int v = px[std::size_t(i * kChannels + c)];
            if (a == 0 && v != 0)
                plan.skipClearColour = false;
            if (plan.straight8 && straightLevel(v, a) < 0)
                plan.straight8 = false;
        }
    }
    for (int c = 0; c < kChannels; ++c)
        for (int i = 0; i < kPixels; ++i) {
            const int v = px[std::size_t(i * kChannels + c)];
            const int a = px[std::size_t(i * kChannels + kAlpha)];
            d.v[std::size_t(c)][std::size_t(i)] = plan.straight8 ? (c == kAlpha ? v / kEightBitStep : straightLevel(v, a)) : v;
        }
    for (int c = 0; c < kChannels; ++c) {
        const auto cs = std::size_t(c);
        auto& ch = d.v[cs];
        bool narrow = !plan.straight8 && opt.split;
        for (int i = 0; i < kPixels && narrow; ++i)
            narrow = ch[std::size_t(i)] % kEightBitStep == 0;
        std::vector<int> distinct(ch.begin(), ch.end());
        std::ranges::sort(distinct);
        distinct.erase(std::unique(distinct.begin(), distinct.end()), distinct.end());
        if (distinct.size() == 1) {
            plan.kind[cs] = ChannelKind::Constant;
            plan.constant[cs] = ch[0];
            plan.bits[cs] = 0;
            continue;
        }
        if (narrow)
            for (auto& v : ch)
                v /= kEightBitStep;
        const int valueBits = plan.straight8 || narrow ? kNarrowBits : kWideBits;
        const int placeBits = int(std::bit_width(unsigned(distinct.size() - 1)));
        const int span = (distinct.back() - distinct.front()) / (narrow && !plan.straight8 ? kEightBitStep : 1);
        const int spanBits = int(std::bit_width(unsigned(span)));
        if (opt.palette && int(distinct.size()) <= kPaletteMostEntries && placeBits + kPaletteLeastBitsSaved <= spanBits) {
            plan.kind[cs] = ChannelKind::Palette;
            plan.bits[cs] = placeBits;
            plan.palette[cs] = distinct;  // as 16-bit words, or as levels for straight colour
            for (auto& v : ch)
                v = int(std::ranges::lower_bound(distinct, plan.straight8 || !narrow ? v : v * kEightBitStep) - distinct.begin());
        } else {
            plan.kind[cs] = narrow || plan.straight8 ? ChannelKind::Narrow : ChannelKind::Wide;
            plan.bits[cs] = valueBits;
        }
    }
    return plan;
}

void putVarint(Writer& w, std::uint32_t v) {
    while (v >= 0x80) {
        w.u8(int(v & 0x7F) | 0x80);
        v >>= 7;
    }
    w.u8(int(v));
}

std::uint32_t getVarint(Reader& r) {
    std::uint32_t v = 0;
    for (int shift = 0; shift < 21; shift += 7) {
        const int b = r.u8();
        v |= std::uint32_t(b & 0x7F) << shift;
        if (!(b & 0x80))
            break;
    }
    return v;
}

void writePlan(const TilePlan& plan, Writer& w) {
    int flags = (plan.straight8 ? 1 : 0) | (plan.skipClearColour ? 2 : 0);
    for (int c = 0; c < kChannels; ++c)
        flags |= int(plan.kind[std::size_t(c)]) << (2 + 2 * c);
    w.u16(flags);
    for (int c = 0; c < kChannels; ++c) {
        const auto cs = std::size_t(c);
        if (plan.kind[cs] == ChannelKind::Constant)
            w.u16(plan.constant[cs]);
        if (plan.kind[cs] == ChannelKind::Palette) {
            putVarint(w, std::uint32_t(plan.palette[cs].size() - 1));
            int last = -1;
            for (const int v : plan.palette[cs]) {
                putVarint(w, std::uint32_t(v - last - 1));
                last = v;
            }
        }
    }
}

TilePlan readPlan(Reader& r) {
    TilePlan plan;
    const int flags = r.u16();
    plan.straight8 = flags & 1;
    plan.skipClearColour = flags & 2;
    for (int c = 0; c < kChannels; ++c) {
        const auto cs = std::size_t(c);
        plan.kind[cs] = ChannelKind((flags >> (2 + 2 * c)) & 3);
        switch (plan.kind[cs]) {
        case ChannelKind::Constant:
            plan.constant[cs] = r.u16();
            plan.bits[cs] = 0;
            break;
        case ChannelKind::Narrow: plan.bits[cs] = kNarrowBits; break;
        case ChannelKind::Wide: plan.bits[cs] = kWideBits; break;
        case ChannelKind::Palette: {
            const std::uint32_t n = getVarint(r) + 1;
            if (n > std::uint32_t(kPaletteMostEntries)) {
                r.ok = false;
                return plan;
            }
            int last = -1;
            for (std::uint32_t k = 0; k < n; ++k) {
                last += int(getVarint(r)) + 1;
                plan.palette[cs].push_back(last);
            }
            plan.bits[cs] = int(std::bit_width(unsigned(n - 1)));
            break;
        }
        }
    }
    return plan;
}

// TiledImage::premultiplied's word for every 8-bit straight colour and alpha: [colour][alpha].
const std::vector<std::uint16_t>& premultipliedTable() {
    static const std::vector<std::uint16_t> table = [] {
        std::vector<std::uint16_t> t(256 * 256);
        for (int c = 0; c < 256; ++c)
            for (int a = 0; a < 256; ++a)
                t[std::size_t(c * 256 + a)] = std::uint16_t(mulChannel(c * kEightBitStep, a * kEightBitStep));
        return t;
    }();
    return table;
}

// Back from the domain to the pixels: `at(c, i)` is channel c's coded value at pixel i.
template <class At> void restoreWith(const TilePlan& plan, const At& at, Pixels& px) {
    for (int c = 0; c < kChannels; ++c) {
        const auto cs = std::size_t(c);
        std::uint16_t* out = px.data() + c;
        switch (plan.kind[cs]) {
        case ChannelKind::Constant:
            for (int i = 0; i < kPixels; ++i)
                out[i * kChannels] = std::uint16_t(plan.constant[cs]);
            break;
        case ChannelKind::Palette: {
            const auto& list = plan.palette[cs];
            const int last = int(list.size()) - 1;
            for (int i = 0; i < kPixels; ++i)
                out[i * kChannels] = std::uint16_t(list[std::size_t(std::min(at(c, i), last))]);
            break;
        }
        case ChannelKind::Narrow: {
            const int scale = plan.straight8 ? 1 : kEightBitStep;
            for (int i = 0; i < kPixels; ++i)
                out[i * kChannels] = std::uint16_t(at(c, i) * scale);
            break;
        }
        case ChannelKind::Wide:
            for (int i = 0; i < kPixels; ++i)
                out[i * kChannels] = std::uint16_t(at(c, i));
            break;
        }
    }
    if (plan.straight8) {
        const std::uint16_t* table = premultipliedTable().data();
        for (int i = 0; i < kPixels; ++i) {
            std::uint16_t* p = px.data() + i * kChannels;
            const int a = std::min<int>(p[kAlpha], 255);
            for (int c = 0; c < kAlpha; ++c)
                p[c] = table[std::min<int>(p[c], 255) * 256 + a];
            p[kAlpha] = std::uint16_t(a * kEightBitStep);
        }
    }
}

void restore(const TilePlan& plan, const Domain& d, Pixels& px) {
    restoreWith(plan, [&](int c, int i) { return int(d.v[std::size_t(c)][std::size_t(i)]); }, px);
}

// ---- Prediction ----

struct Neighbours {
    int w, n, nw, ne;
};

// Neighbours past the tile's edges are 0, as if the tile had a border of zeros: with the median predictor that predicts the
// first row from the left and the first column from above (LOCO-I's rule), and the decoder can keep a zero border instead of
// testing for edges. A tile is packed alone, so it can be read alone (SameAs, frames read on demand, decoding in parallel).
inline Neighbours neighbours(const std::int32_t* ch, int x, int y) {
    const int i = y * kSide + x;
    const int w = x ? ch[i - 1] : 0;
    if (y == 0)
        return {w, 0, 0, 0};
    return {w, ch[i - kSide], x ? ch[i - kSide - 1] : 0, x + 1 < kSide ? ch[i - kSide + 1] : 0};
}

inline int medPredict(const Neighbours& q) {
    const int mx = std::max(q.w, q.n), mn = std::min(q.w, q.n);
    if (q.nw >= mx)
        return mn;
    if (q.nw <= mn)
        return mx;
    return q.w + q.n - q.nw;
}

// The residual wrapped into the channel's bits, as a signed value, and its zigzag code (0, -1, 1, -2, 2, …: 0, 1, 2, 3, 4, …).
inline int wrapResidual(int r, int bits) {
    const int m = 1 << bits;
    r &= m - 1;
    return r >= m / 2 ? r - m : r;
}
inline std::uint32_t zigzag(int r) {
    return r >= 0 ? std::uint32_t(r) << 1 : (std::uint32_t(-r) << 1) - 1;
}
inline int unzigzag(std::uint32_t u) {
    return (u & 1) ? -int((u + 1) >> 1) : int(u >> 1);
}

inline int activityBucket(const Neighbours& q) {
    const int g = std::abs(q.w - q.nw) + std::abs(q.n - q.nw) + std::abs(q.ne - q.n);
    return int(std::bit_width(std::uint32_t(g)));
}

// ---- zlib on residual planes ----

enum class Filter {
    Left,
    Med
};

// Packs the planned tile with a filter and qCompress: the colour channels' residuals (skipping clear pixels when allowed), then
// alpha's; per channel the low bytes, then (channels of more than 8 bits) the high bytes.
QByteArray zlibPack(const Pixels& px, Filter f, PlanOptions opt) {
    Domain d{};
    const TilePlan plan = planTile(px, d, opt);
    Writer w;
    w.u8(plan.flat ? 0 : 1);
    if (plan.flat) {
        for (int c = 0; c < kChannels; ++c)
            w.u16(px[std::size_t(c)]);
        return QByteArray(reinterpret_cast<const char*>(w.bytes.data()), qsizetype(w.bytes.size()));
    }
    writePlan(plan, w);
    const int clearPlace = plan.kind[kAlpha] == ChannelKind::Palette ? (plan.palette[kAlpha].front() == 0 ? 0 : -1) : 0;
    const auto isClear = [&](int i) {
        return plan.kind[kAlpha] == ChannelKind::Constant ? plan.constant[kAlpha] == 0 : d.v[kAlpha][std::size_t(i)] == clearPlace;
    };
    std::vector<std::uint8_t> planes;
    for (int c = 0; c < kChannels; ++c) {
        const auto cs = std::size_t(c);
        if (plan.kind[cs] == ChannelKind::Constant)
            continue;
        const auto* ch = d.v[cs].data();
        std::vector<int> r;
        for (int y = 0; y < kSide; ++y)
            for (int x = 0; x < kSide; ++x) {
                const int i = y * kSide + x;
                if (c != kAlpha && plan.skipClearColour && isClear(i))
                    continue;
                const int p = f == Filter::Left ? (x ? ch[i - 1] : 0) : medPredict(neighbours(ch, x, y));
                r.push_back(wrapResidual(ch[i] - p, plan.bits[cs]));
            }
        for (const int v : r)
            planes.push_back(std::uint8_t(v & 0xFF));
        if (plan.bits[cs] > kNarrowBits)
            for (const int v : r)
                planes.push_back(std::uint8_t((v >> 8) & 0xFF));
    }
    const QByteArray z = qCompress(planes.data(), qsizetype(planes.size()));
    QByteArray out(reinterpret_cast<const char*>(w.bytes.data()), qsizetype(w.bytes.size()));
    out += z;
    return out;
}

void fillFlat(Reader& r, Pixels& px) {
    std::array<int, kChannels> v{};
    for (auto& c : v)
        c = r.u16();
    for (int i = 0; i < kPixels; ++i)
        for (int c = 0; c < kChannels; ++c)
            px[std::size_t(i * kChannels + c)] = std::uint16_t(v[std::size_t(c)]);
}

bool zlibUnpack(const QByteArray& blob, Filter f, Pixels& px) {
    const auto* begin = reinterpret_cast<const std::uint8_t*>(blob.constData());
    Reader r{begin, begin + blob.size()};
    if (r.u8() == 0) {
        fillFlat(r, px);
        return r.ok;
    }
    const TilePlan plan = readPlan(r);
    const QByteArray planesBytes = qUncompress(r.p, qsizetype(r.end - r.p));
    const auto* q = reinterpret_cast<const std::uint8_t*>(planesBytes.constData());
    const auto* qend = q + planesBytes.size();
    Domain d{};
    // Alpha's plane is last and never skipped, so its length is known: it is read first, then the colour planes it decides.
    const bool alphaCoded = plan.kind[kAlpha] != ChannelKind::Constant;
    const std::size_t alphaBytes = alphaCoded ? std::size_t(kPixels) * (plan.bits[kAlpha] > kNarrowBits ? 2 : 1) : 0;
    if (std::size_t(qend - q) < alphaBytes)
        return false;
    const std::uint8_t* aPlane = qend - alphaBytes;
    const int clearPlace = plan.kind[kAlpha] == ChannelKind::Palette ? (plan.palette[kAlpha].front() == 0 ? 0 : -1) : 0;
    const auto isClear = [&](int i) { return alphaCoded ? d.v[kAlpha][std::size_t(i)] == clearPlace : plan.constant[kAlpha] == 0; };
    const auto decodeChannel = [&](int c, const std::uint8_t* lo, std::size_t count, bool skip) {
        const auto cs = std::size_t(c);
        const int bits = plan.bits[cs];
        const std::uint8_t* hi = lo + count;
        auto& ch = d.v[cs];
        std::size_t k = 0;
        for (int y = 0; y < kSide; ++y)
            for (int x = 0; x < kSide; ++x) {
                const int i = y * kSide + x;
                if (skip && isClear(i)) {
                    ch[std::size_t(i)] = 0;
                    continue;
                }
                const int p = f == Filter::Left ? (x ? ch[std::size_t(i - 1)] : 0) : medPredict(neighbours(ch.data(), x, y));
                int res = lo[k];
                if (bits > kNarrowBits)
                    res |= hi[k] << 8;
                ++k;
                ch[std::size_t(i)] = (p + res) & ((1 << bits) - 1);
            }
    };
    if (alphaCoded)
        decodeChannel(kAlpha, aPlane, kPixels, false);
    std::size_t pos = 0;
    for (int c = 0; c < kAlpha; ++c) {
        const auto cs = std::size_t(c);
        if (plan.kind[cs] == ChannelKind::Constant)
            continue;
        std::size_t count = 0;
        for (int i = 0; i < kPixels; ++i)
            count += !(plan.skipClearColour && isClear(i));
        const std::size_t bytes = count * (plan.bits[cs] > kNarrowBits ? 2 : 1);
        if (std::size_t(aPlane - (q + pos)) < bytes)
            return false;
        decodeChannel(c, q + pos, count, plan.skipClearColour);
        pos += bytes;
    }
    restore(plan, d, px);
    return r.ok;
}

// ---- The pixel loop shared by the entropy coders ----

constexpr int kTokens = kWideBits + 1;          // a residual's bit length after zigzag: 0 … 16
constexpr int kTokenTreeBits = 5;               // the range coder's token tree: 32 leaves for the 17 tokens
constexpr int kTokenLeaves = 1 << kTokenTreeBits;
constexpr int kActivityBuckets = kWideBits + 2;  // the local gradient's bit length, 0 … 17
constexpr int kCopySources = 4;                 // same as left, above, above right, above left
constexpr int kCopySymbols = kCopySources + 1;  // or new
constexpr int kCopyContexts = 16;               // which neighbours are alike, and whether the last pixel was copied
// Copy decisions are coded when at least this share of a tile's pixels equals a neighbour: under it they cost more than they save.
constexpr double kCopyWorthShare = 0.02;
// Table classes: residual tables are kept apart for alpha, for green, and for red and blue together.
constexpr int kClasses = 3;

inline int classOf(int c) {
    return c == kAlpha ? 0 : c == kGreen ? 1 : 2;
}

// The coding order of a pixel's channels: alpha first (colour depends on it), then green (red and blue may lean on it).
constexpr std::array<int, kChannels> kOrder = {kAlpha, kGreen, kRed, kBlue};

struct PixelState {
    const TilePlan& plan;
    Domain& d;
    bool subtractGreen = false;
    bool copyModes = false;
    std::array<bool, kChannels> coded{};

    PixelState(const TilePlan& p, Domain& dom, bool green) : plan(p), d(dom) {
        for (int c = 0; c < kChannels; ++c)
            coded[std::size_t(c)] = plan.kind[std::size_t(c)] != ChannelKind::Constant;
        const auto k = plan.kind[kGreen];
        subtractGreen = green && coded[kRed] && coded[kGreen] && coded[kBlue] && k != ChannelKind::Palette && plan.kind[kRed] == k &&
                        plan.kind[kBlue] == k;
    }
    // The coded alpha that means clear: 0, or a palette's first place when its list starts at 0 (-1: no clear pixels).
    int clearAlpha() const {
        if (plan.kind[kAlpha] == ChannelKind::Palette)
            return plan.palette[kAlpha].front() == 0 ? 0 : -1;
        return 0;
    }
    bool colourSkipped(int i) const {
        if (!plan.skipClearColour)
            return false;
        return coded[kAlpha] ? d.v[kAlpha][std::size_t(i)] == clearAlpha() : plan.constant[kAlpha] == 0;
    }
    std::uint64_t pixelKey(int i) const {
        std::uint64_t k = 0;
        for (int c = 0; c < kChannels; ++c)
            k = (k << 16) | std::uint32_t(d.v[std::size_t(c)][std::size_t(i)]);
        return k;
    }
};

// The pixels a pixel may be a copy of: left, above, above right, above left (edges as in `neighbours`); -1 where there is none.
inline std::array<int, kCopySources> copySources(int x, int y) {
    const int i = y * kSide + x;
    if (y == 0)
        return {x ? i - 1 : -1, -1, -1, -1};
    return {x ? i - 1 : i - kSide, i - kSide, x + 1 < kSide ? i - kSide + 1 : -1, x ? i - kSide - 1 : -1};
}

bool worthCopying(const PixelState& ps) {
    int same = 0;
    for (int y = 0; y < kSide; ++y)
        for (int x = 0; x < kSide; ++x)
            for (const int s : copySources(x, y))
                if (s >= 0 && ps.pixelKey(s) == ps.pixelKey(y * kSide + x)) {
                    ++same;
                    break;
                }
    return same >= int(kCopyWorthShare * kPixels);
}

// Runs over the pixels in order. A Sink codes (encoding) or reads (decoding) the copy decisions and the residuals:
//   int copy(int context, int symbol, const std::array<bool, kCopySources>& allowed)  0 = new, k = a copy of source k - 1
//   int residual(int channelClass, int channel, int bucket, int r, int bits)
template <bool Encode, class Sink> void codePixels(PixelState& ps, Sink& sink) {
    int lastCopied = 0;
    for (int y = 0; y < kSide; ++y) {
        for (int x = 0; x < kSide; ++x) {
            const int i = y * kSide + x;
            if (ps.copyModes) {
                const auto src = copySources(x, y);
                std::array<std::uint64_t, kCopySources> keys{};
                std::array<bool, kCopySources> allowed{};
                for (int k = 0; k < kCopySources; ++k) {
                    const auto ks = std::size_t(k);
                    if (src[ks] < 0)
                        continue;
                    keys[ks] = ps.pixelKey(src[ks]);
                    allowed[ks] = true;
                    for (int j = 0; j < k; ++j)  // a source equal to an earlier one says nothing new
                        if (allowed[std::size_t(j)] && keys[std::size_t(j)] == keys[ks])
                            allowed[ks] = false;
                }
                const int ctx = int(allowed[0] && src[1] >= 0 && keys[0] == keys[1]) |
                                (int(allowed[1] && src[2] >= 0 && keys[1] == keys[2]) << 1) |
                                (int(src[3] >= 0 && keys[0] == keys[3]) << 2) | (lastCopied << 3);
                int symbol = 0;
                if constexpr (Encode) {
                    const std::uint64_t self = ps.pixelKey(i);
                    for (int k = 0; k < kCopySources && !symbol; ++k)
                        if (allowed[std::size_t(k)] && keys[std::size_t(k)] == self)
                            symbol = k + 1;
                }
                symbol = sink.copy(ctx, symbol, allowed);
                lastCopied = symbol != 0;
                if (symbol) {
                    if constexpr (!Encode)
                        for (int c = 0; c < kChannels; ++c)
                            ps.d.v[std::size_t(c)][std::size_t(i)] = ps.d.v[std::size_t(c)][std::size_t(src[std::size_t(symbol - 1)])];
                    continue;
                }
            }
            int greenResidual = 0;
            for (const int c : kOrder) {
                const auto cs = std::size_t(c);
                if (!ps.coded[cs])
                    continue;
                if (c != kAlpha && ps.colourSkipped(i)) {
                    if constexpr (!Encode)
                        ps.d.v[cs][std::size_t(i)] = 0;
                    continue;
                }
                auto* ch = ps.d.v[cs].data();
                const Neighbours q = neighbours(ch, x, y);
                const int bits = ps.plan.bits[cs];
                const int p = medPredict(q);
                const bool lean = ps.subtractGreen && (c == kRed || c == kBlue);
                int r = 0;
                if constexpr (Encode) {
                    r = wrapResidual(ch[i] - p, bits);
                    if (lean)
                        r = wrapResidual(r - greenResidual, bits);
                }
                r = sink.residual(classOf(c), c, activityBucket(q), r, bits);
                if constexpr (!Encode) {
                    const int full = lean ? wrapResidual(r + greenResidual, bits) : r;
                    int v = (p + full) & ((1 << bits) - 1);
                    if (ps.plan.kind[cs] == ChannelKind::Palette)
                        v = std::min<int>(v, int(ps.plan.palette[cs].size()) - 1);  // a damaged tile can't index past its list
                    ch[i] = v;
                }
                if (c == kGreen)
                    greenResidual = wrapResidual(ch[i] - p, bits);
            }
        }
    }
}

// ---- Adaptive binary range coding of the tokens ----

struct RcModels {
    std::array<std::array<std::array<std::uint16_t, kTokenLeaves>, kActivityBuckets>, kChannels> token;
    std::array<std::array<std::uint16_t, kCopySources>, kCopyContexts> copy;
    void reset() {
        for (auto& ch : token)
            for (auto& b : ch)
                b.fill(kProbHalf);
        for (auto& c : copy)
            c.fill(kProbHalf);
    }
};

template <bool Encode> struct RcSink {
    RcModels m;
    RangeEncoder* enc = nullptr;
    RangeDecoder* dec = nullptr;
    BitWriter* bw = nullptr;
    BitReader* br = nullptr;

    int bit(std::uint16_t& p, int b) {
        if constexpr (Encode) {
            enc->bit(p, b);
            return b;
        } else {
            (void)b;
            return dec->bit(p);
        }
    }
    int copy(int ctx, int symbol, const std::array<bool, kCopySources>& allowed) {
        for (int k = 0; k < kCopySources; ++k) {
            if (!allowed[std::size_t(k)])
                continue;
            if (bit(m.copy[std::size_t(ctx)][std::size_t(k)], symbol == k + 1))
                return k + 1;
        }
        return 0;
    }
    int residual(int, int c, int bucket, int r, int bits) {
        auto& tree = m.token[std::size_t(c)][std::size_t(std::min(bucket, kActivityBuckets - 1))];
        std::uint32_t u = 0;
        int t = 0;
        if constexpr (Encode) {
            u = zigzag(r);
            t = int(std::bit_width(u));
        }
        int node = 1;
        for (int k = kTokenTreeBits - 1; k >= 0; --k)
            node = (node << 1) | bit(tree[std::size_t(node)], (t >> k) & 1);
        t = std::min(node - kTokenLeaves, bits);
        if (t <= 1)
            return Encode ? r : unzigzag(std::uint32_t(t));
        const int extra = t - 1;
        if constexpr (Encode) {
            bw->put(u - (1u << extra), extra);
            return r;
        } else {
            return unzigzag((1u << extra) + br->get(extra));
        }
    }
};

QByteArray flatBlob(const Pixels& px) {
    Writer w;
    w.u8(0);
    for (int c = 0; c < kChannels; ++c)
        w.u16(px[std::size_t(c)]);
    return QByteArray(reinterpret_cast<const char*>(w.bytes.data()), qsizetype(w.bytes.size()));
}

QByteArray rcPackWith(const TilePlan& plan, Domain d, bool green) {
    Writer w;
    w.u8(1);
    writePlan(plan, w);
    PixelState ps(plan, d, green);
    ps.copyModes = worthCopying(ps);
    w.u8((ps.copyModes ? 1 : 0) | (ps.subtractGreen ? 2 : 0));
    RangeEncoder enc;
    BitWriter bw;
    RcSink<true> sink;
    sink.m.reset();
    sink.enc = &enc;
    sink.bw = &bw;
    codePixels<true>(ps, sink);
    enc.finish();
    bw.flush();
    w.u32(std::uint32_t(enc.out.size()));
    w.append(enc.out);
    w.append(bw.bytes);
    return QByteArray(reinterpret_cast<const char*>(w.bytes.data()), qsizetype(w.bytes.size()));
}

// Red and blue taken from green or not: whichever packs smaller.
QByteArray rcPack(const Pixels& px, PlanOptions opt) {
    Domain d{};
    const TilePlan plan = planTile(px, d, opt);
    if (plan.flat)
        return flatBlob(px);
    QByteArray a = rcPackWith(plan, d, false);
    if (plan.kind[kGreen] != ChannelKind::Palette) {
        QByteArray b = rcPackWith(plan, d, true);
        if (b.size() < a.size())
            return b;
    }
    return a;
}

bool rcUnpack(const QByteArray& blob, Pixels& px) {
    const auto* begin = reinterpret_cast<const std::uint8_t*>(blob.constData());
    Reader r{begin, begin + blob.size()};
    if (r.u8() == 0) {
        fillFlat(r, px);
        return r.ok;
    }
    const TilePlan plan = readPlan(r);
    const int modes = r.u8();
    const std::uint32_t rcBytes = r.u32();
    if (!r.ok || rcBytes > std::uint32_t(r.end - r.p))
        return false;
    Domain d{};
    for (int c = 0; c < kChannels; ++c)
        if (plan.kind[std::size_t(c)] == ChannelKind::Constant)
            d.v[std::size_t(c)].fill(plan.constant[std::size_t(c)]);
    RangeDecoder dec{r.p, r.p + rcBytes};
    dec.start();
    BitReader br{r.p + rcBytes, r.end};
    RcSink<false> sink;
    sink.m.reset();
    sink.dec = &dec;
    sink.br = &br;
    PixelState ps(plan, d, (modes & 2) != 0);
    ps.copyModes = (modes & 1) != 0;
    codePixels<false>(ps, sink);
    restore(plan, d, px);
    return true;
}

// ---- Static rANS coding of the tokens (Duda's asymmetric numeral systems, byte-wise renormalisation) ----

constexpr int kAnsScaleBits = 10;                 // a table's frequencies add up to 1024: its lookup is 1 KB
constexpr std::uint32_t kAnsTotal = 1u << kAnsScaleBits;
constexpr std::uint32_t kAnsLow = 1u << 16;       // the state stays in [2^16, 2^32), renormalised 16 bits at a time
constexpr int kAnsWordBits = 16;                  // so a symbol reads at most one word, and needs no loop
constexpr int kAnsStates = 2;                     // two states in turn, so one symbol's decoding needn't wait for the last's
constexpr int kAnsStateWords = 2;                 // a state, written at the end: two words
// Zero bytes after a stream the decoder copies, so it reads 8 at a time: a refill may run 7 bytes ahead of what it has used,
// and then reads 8.
constexpr int kStreamPadding = 16;
// The copy decisions' tables: whether left and above are alike, and whether the last pixel was a copy.
constexpr int kCopyTables = 4;
// The most groups of activity buckets a class's residuals may be split into, each group with its own table.
constexpr int kMostGroups = 8;
constexpr int kGroupCountBits = 3;   // a class's group count less one
constexpr int kBucketBits = 5;       // a boundary between groups: a bucket
constexpr int kFrequencyLengthBits = 4;  // a frequency's bit length, 0 … 10

inline int copyTableOf(int ctx) {
    return (ctx & 1) | ((ctx >> 3) << 1);
}

struct AnsTable {
    std::vector<std::uint32_t> freq, start;  // per symbol
    std::vector<std::uint8_t> lookup;       // a slot's symbol
};

// Frequencies for `counts` adding up to kAnsTotal, every symbol that occurs at least 1.
std::vector<std::uint32_t> normalise(const std::vector<std::uint32_t>& counts) {
    std::uint64_t total = 0;
    for (const auto c : counts)
        total += c;
    std::vector<std::uint32_t> f(counts.size(), 0);
    if (total == 0)
        return f;
    std::uint32_t sum = 0;
    std::size_t largest = 0;
    for (std::size_t s = 0; s < counts.size(); ++s) {
        if (!counts[s])
            continue;
        f[s] = std::max<std::uint32_t>(1, std::uint32_t((std::uint64_t(counts[s]) * kAnsTotal + total / 2) / total));
        sum += f[s];
        if (counts[s] > counts[largest])
            largest = s;
    }
    // Take what is over (or give what is short) from the largest; if it would fall under 1, from every symbol above 1 in turn.
    while (sum != kAnsTotal) {
        if (sum < kAnsTotal) {
            f[largest] += kAnsTotal - sum;
            sum = kAnsTotal;
        } else {
            const std::uint32_t over = sum - kAnsTotal;
            const std::uint32_t take = std::min(over, f[largest] - 1);
            f[largest] -= take;
            sum -= take;
            if (sum != kAnsTotal)
                for (std::size_t s = 0; s < f.size() && sum != kAnsTotal; ++s)
                    if (f[s] > 1) {
                        --f[s];
                        --sum;
                    }
        }
    }
    return f;
}

void finishTable(AnsTable& t, bool withLookup) {
    t.start.assign(t.freq.size(), 0);
    std::uint32_t at = 0;
    for (std::size_t s = 0; s < t.freq.size(); ++s) {
        t.start[s] = at;
        at += t.freq[s];
    }
    if (withLookup) {
        t.lookup.assign(kAnsTotal, 0);
        for (std::size_t s = 0; s < t.freq.size(); ++s)
            std::fill_n(t.lookup.begin() + t.start[s], t.freq[s], std::uint8_t(s));
    }
}

// A table's frequencies: the last symbol that occurs, then each one before it (bit length, then the bits under the top one);
// the last one's is what is left of the total.
void writeTable(const std::vector<std::uint32_t>& f, BitWriter& w) {
    int last = 0;
    for (std::size_t s = 0; s < f.size(); ++s)
        if (f[s])
            last = int(s);
    w.put(std::uint32_t(last), kBucketBits);
    for (int s = 0; s < last; ++s) {
        const std::uint32_t v = f[std::size_t(s)];
        const int len = int(std::bit_width(v));
        w.put(std::uint32_t(len), kFrequencyLengthBits);
        if (len > 1)
            w.put(v - (1u << (len - 1)), len - 1);
    }
}

bool readTable(BitReader& r, int symbols, AnsTable& t) {
    const int last = int(r.get(kBucketBits));
    if (last >= symbols)
        return false;
    t.freq.assign(std::size_t(symbols), 0);
    std::uint32_t sum = 0;
    for (int s = 0; s < last; ++s) {
        const int len = int(r.get(kFrequencyLengthBits));
        if (len > kAnsScaleBits)
            return false;
        const std::uint32_t v = len == 0 ? 0 : len == 1 ? 1 : (1u << (len - 1)) + r.get(len - 1);
        t.freq[std::size_t(s)] = v;
        sum += v;
    }
    if (sum >= kAnsTotal)
        return false;
    t.freq[std::size_t(last)] = kAnsTotal - sum;
    finishTable(t, true);
    return true;
}

double entropyBits(const std::vector<std::uint32_t>& counts) {
    std::uint64_t total = 0;
    for (const auto c : counts)
        total += c;
    double bits = 0;
    for (const auto c : counts)
        if (c)
            bits -= double(c) * std::log2(double(c) / double(total));
    return bits;
}

// One class's grouping of activity buckets: `edges` are the first buckets of groups 1 … n-1.
struct Grouping {
    std::vector<int> edges;
    int groupOf(int bucket) const {
        int g = 0;
        while (g < int(edges.size()) && bucket >= edges[std::size_t(g)])
            ++g;
        return g;
    }
};

// Splits the buckets that occur into n groups of about equal counts.
Grouping splitEvenly(const std::array<std::uint32_t, kActivityBuckets>& perBucket, int n) {
    Grouping g;
    std::uint64_t total = 0;
    for (const auto c : perBucket)
        total += c;
    std::uint64_t run = 0;
    int made = 1;
    for (int b = 0; b < kActivityBuckets && made < n; ++b) {
        run += perBucket[std::size_t(b)];
        if (run * std::uint64_t(n) >= total * std::uint64_t(made) && b + 1 < kActivityBuckets && run < total) {
            g.edges.push_back(b + 1);
            ++made;
        }
    }
    return g;
}

constexpr double kTableBitsGuess = 60;  // about what a written table costs, for choosing a class's group count

struct AnsEvent {
    std::uint8_t table;  // copy tables first, then residual tables by class and group (filled in once groupings are chosen)
    std::uint8_t symbol;
    std::uint8_t cls;
    std::uint8_t bucket;
};

struct AnsEncodeSink {
    std::vector<AnsEvent> events;
    BitWriter* bw = nullptr;
    int copy(int ctx, int symbol, const std::array<bool, kCopySources>&) {
        events.push_back({std::uint8_t(copyTableOf(ctx)), std::uint8_t(symbol), 0xFF, 0});
        return symbol;
    }
    int residual(int cls, int, int bucket, int r, int) {
        const std::uint32_t u = zigzag(r);
        const int t = int(std::bit_width(u));
        events.push_back({0, std::uint8_t(t), std::uint8_t(cls), std::uint8_t(std::min(bucket, kActivityBuckets - 1))});
        if (t > 1)
            bw->put(u - (1u << (t - 1)), t - 1);
        return r;
    }
};

QByteArray ansPackWith(const TilePlan& plan, Domain d, bool green, bool copies) {
    Writer w;
    w.u8(1);
    writePlan(plan, w);
    PixelState ps(plan, d, green);
    ps.copyModes = copies && worthCopying(ps);
    w.u8((ps.copyModes ? 1 : 0) | (ps.subtractGreen ? 2 : 0));
    BitWriter raw;
    AnsEncodeSink sink;
    sink.bw = &raw;
    codePixels<true>(ps, sink);
    raw.flush();

    // Each class's grouping: the group count whose tables and symbols together are estimated smallest.
    std::array<std::array<std::array<std::uint32_t, kTokens>, kActivityBuckets>, kClasses> hist{};
    std::array<std::array<std::uint32_t, kActivityBuckets>, kClasses> perBucket{};
    std::array<std::vector<std::uint32_t>, kCopyTables> copyCounts;
    for (auto& c : copyCounts)
        c.assign(kCopySymbols, 0);
    for (const auto& e : sink.events) {
        if (e.cls == 0xFF) {
            ++copyCounts[e.table][e.symbol];
        } else {
            ++hist[e.cls][e.bucket][e.symbol];
            ++perBucket[e.cls][e.bucket];
        }
    }
    BitWriter head;
    std::array<Grouping, kClasses> groupings;
    std::array<std::array<AnsTable, kMostGroups>, kClasses> tables;
    for (int cls = 0; cls < kClasses; ++cls) {
        double best = 1e300;
        for (int n = 1; n <= kMostGroups; ++n) {
            const Grouping g = splitEvenly(perBucket[std::size_t(cls)], n);
            std::vector<std::vector<std::uint32_t>> counts(g.edges.size() + 1, std::vector<std::uint32_t>(kTokens, 0));
            for (int b = 0; b < kActivityBuckets; ++b)
                for (int t = 0; t < kTokens; ++t)
                    counts[std::size_t(g.groupOf(b))][std::size_t(t)] += hist[std::size_t(cls)][std::size_t(b)][std::size_t(t)];
            double bits = 0;
            for (const auto& c : counts)
                bits += entropyBits(c) + kTableBitsGuess;
            if (bits < best) {
                best = bits;
                groupings[std::size_t(cls)] = g;
            }
            if (int(g.edges.size()) + 1 < n)
                break;  // no more buckets to split
        }
        const Grouping& g = groupings[std::size_t(cls)];
        head.put(std::uint32_t(g.edges.size()), kGroupCountBits);
        for (const int e : g.edges)
            head.put(std::uint32_t(e), kBucketBits);
        for (std::size_t gi = 0; gi <= g.edges.size(); ++gi) {
            std::vector<std::uint32_t> c(kTokens, 0);
            for (int b = 0; b < kActivityBuckets; ++b)
                if (g.groupOf(b) == int(gi))
                    for (int t = 0; t < kTokens; ++t)
                        c[std::size_t(t)] += hist[std::size_t(cls)][std::size_t(b)][std::size_t(t)];
            AnsTable& t = tables[std::size_t(cls)][gi];
            t.freq = normalise(c);
            if (std::ranges::all_of(t.freq, [](auto f) { return f == 0; }))
                t.freq[0] = kAnsTotal;  // a class with no residuals: any table, never used
            finishTable(t, false);
            writeTable(t.freq, head);
        }
    }
    std::array<AnsTable, kCopyTables> copyTables;
    if (ps.copyModes)
        for (int k = 0; k < kCopyTables; ++k) {
            AnsTable& t = copyTables[std::size_t(k)];
            t.freq = normalise(copyCounts[std::size_t(k)]);
            if (std::ranges::all_of(t.freq, [](auto f) { return f == 0; }))
                t.freq[0] = kAnsTotal;
            finishTable(t, false);
            writeTable(t.freq, head);
        }
    head.flush();

    // The symbols, last first, as rANS writes them; symbol j goes through state j % 2.
    std::vector<std::uint16_t> rev;
    std::array<std::uint32_t, kAnsStates> x{kAnsLow, kAnsLow};
    for (std::size_t j = sink.events.size(); j-- > 0;) {
        const AnsEvent& e = sink.events[j];
        const AnsTable& t = e.cls == 0xFF ? copyTables[e.table] : tables[e.cls][std::size_t(groupings[e.cls].groupOf(e.bucket))];
        const std::uint32_t f = t.freq[e.symbol];
        std::uint32_t& s = x[j % kAnsStates];
        const std::uint64_t xMax = (std::uint64_t(kAnsLow >> kAnsScaleBits) << kAnsWordBits) * f;  // 2^32 for a certain symbol
        if (s >= xMax) {
            rev.push_back(std::uint16_t(s & 0xFFFF));
            s >>= kAnsWordBits;
        }
        s = ((s / f) << kAnsScaleBits) + (s % f) + t.start[e.symbol];
    }
    for (int k = kAnsStates - 1; k >= 0; --k) {
        rev.push_back(std::uint16_t(x[std::size_t(k)] & 0xFFFF));
        rev.push_back(std::uint16_t(x[std::size_t(k)] >> kAnsWordBits));
    }
    std::ranges::reverse(rev);
    w.u32(std::uint32_t(head.bytes.size()));
    w.append(head.bytes);
    w.u32(std::uint32_t(rev.size() * 2));
    for (const auto word : rev)
        w.u16(word);
    w.append(raw.bytes);
    return QByteArray(reinterpret_cast<const char*>(w.bytes.data()), qsizetype(w.bytes.size()));
}

QByteArray ansPack(const Pixels& px, PlanOptions opt) {
    Domain d{};
    const TilePlan plan = planTile(px, d, opt);
    if (plan.flat)
        return flatBlob(px);
    QByteArray a = ansPackWith(plan, d, false, opt.copies);
    if (opt.subtractGreen && plan.kind[kGreen] != ChannelKind::Palette && plan.kind[kGreen] != ChannelKind::Constant) {
        QByteArray b = ansPackWith(plan, d, true, opt.copies);
        if (b.size() < a.size())
            return b;
    }
    return a;
}

// ---- The fast decoder: the same pixels as codePixels<false> with AnsDecodeSink, without its general paths ----

constexpr int kStride = kSide + 2;                    // a row with a zero on each side
constexpr int kPadded = kStride * (kSide + 1);        // and a row of zeros above
constexpr int kSlotSymbolBits = 5;                    // a slot's entry: its symbol,
constexpr int kSlotFrequencyBits = kAnsScaleBits + 1;  // its symbol's frequency (up to the whole total),
constexpr int kSlotBiasShift = kSlotSymbolBits + kSlotFrequencyBits;  // and its place within that symbol's slots

using Slots = std::array<std::uint32_t, kAnsTotal>;

void buildSlots(const AnsTable& t, Slots& out) {
    for (std::size_t s = 0; s < t.freq.size(); ++s)
        for (std::uint32_t k = 0; k < t.freq[s]; ++k)
            out[t.start[s] + k] = std::uint32_t(s) | (t.freq[s] << kSlotSymbolBits) | (k << kSlotBiasShift);
}

// Raw bits read 8 bytes at a time from a stream with kStreamPadding zeros after it.
struct FastBits {
    const std::uint8_t* p = nullptr;
    std::uint64_t buf = 0;
    int count = 0;
    inline void refill() {
        std::uint64_t word;
        std::memcpy(&word, p, sizeof word);
        buf |= word << count;
        p += (63 - count) >> 3;
        count |= 56;
    }
    inline std::uint32_t get(int bits) {
        const auto v = std::uint32_t(buf & ((std::uint64_t(1) << bits) - 1));
        buf >>= bits;
        count -= bits;
        return v;
    }
};

struct FastDecoder {
    const std::uint8_t* p = nullptr;  // the rANS words, padded
    std::array<std::uint32_t, kAnsStates> x{};
    int turn = 0;
    FastBits br;
    std::vector<std::uint8_t> words, raw;  // the streams copied with their padding
    std::array<Slots, kCopyTables> copySlots;
    std::array<std::array<Slots, kMostGroups>, kClasses> tokenSlots;
    std::array<std::array<const Slots*, kActivityBuckets>, kChannels> tableOf{};  // per channel and bucket
    alignas(64) std::array<std::array<std::int32_t, kPadded>, kChannels> buf{};
    std::array<std::uint64_t, kPixels> keys{};

    inline int symbol(const Slots& t) {
        std::uint32_t& s = x[std::size_t(turn)];
        turn ^= 1;
        const std::uint32_t e = t[s & (kAnsTotal - 1)];
        s = ((e >> kSlotSymbolBits) & ((1u << kSlotFrequencyBits) - 1)) * (s >> kAnsScaleBits) + (e >> kSlotBiasShift);
        std::uint16_t word;
        std::memcpy(&word, p, sizeof word);
        const bool low = s < kAnsLow;
        s = low ? (s << kAnsWordBits) | word : s;
        p += low ? sizeof word : 0;
        return int(e & ((1u << kSlotSymbolBits) - 1));
    }

    void run(const TilePlan& plan, bool copyModes, bool subtractGreen) {
        // The coder's state in locals, so it stays in registers (as members of a thread_local it went through memory).
        std::uint32_t x0 = x[0], x1 = x[1];
        const std::uint8_t* wp = p;
        FastBits rawBits = br;
        bool second = false;
        const auto decode = [&](const Slots& t) {
            std::uint32_t& st = second ? x1 : x0;
            second = !second;
            const std::uint32_t e = t[st & (kAnsTotal - 1)];
            st = ((e >> kSlotSymbolBits) & ((1u << kSlotFrequencyBits) - 1)) * (st >> kAnsScaleBits) + (e >> kSlotBiasShift);
            std::uint16_t word;
            std::memcpy(&word, wp, sizeof word);
            const bool low = st < kAnsLow;
            st = low ? (st << kAnsWordBits) | word : st;
            wp += low ? sizeof word : 0;
            return int(e & ((1u << kSlotSymbolBits) - 1));
        };
        std::array<int, kChannels> order{};
        int coded = 0;
        for (const int c : kOrder)
            if (plan.kind[std::size_t(c)] != ChannelKind::Constant)
                order[std::size_t(coded++)] = c;
        for (int c = 0; c < kChannels; ++c)
            if (plan.kind[std::size_t(c)] == ChannelKind::Constant)
                for (int y = 0; y < kSide; ++y)
                    std::fill_n(buf[std::size_t(c)].begin() + (y + 1) * kStride + 1, kSide, plan.constant[std::size_t(c)]);
        const bool alphaCoded = plan.kind[kAlpha] != ChannelKind::Constant;
        const int clear = plan.kind[kAlpha] == ChannelKind::Palette ? (plan.palette[kAlpha].front() == 0 ? 0 : -1) : 0;
        const bool skipAll = plan.skipClearColour && !alphaCoded && plan.constant[kAlpha] == 0;
        const bool lean = subtractGreen;
        int lastCopied = 0;
        for (int y = 0; y < kSide; ++y) {
            for (int xx = 0; xx < kSide; ++xx) {
                const int i = y * kSide + xx;
                const int pi = (y + 1) * kStride + xx + 1;
                if (copyModes) {
                    const auto src = copySources(xx, y);
                    std::array<std::uint64_t, kCopySources> k{};
                    std::array<bool, kCopySources> allowed{};
                    for (int s = 0; s < kCopySources; ++s) {
                        const auto ss = std::size_t(s);
                        if (src[ss] < 0)
                            continue;
                        k[ss] = keys[std::size_t(src[ss])];
                        allowed[ss] = true;
                        for (int j = 0; j < s; ++j)
                            if (allowed[std::size_t(j)] && k[std::size_t(j)] == k[ss])
                                allowed[ss] = false;
                    }
                    const int ctx = int(allowed[0] && src[1] >= 0 && k[0] == k[1]) | (lastCopied << 3);
                    int sym = decode(copySlots[std::size_t(copyTableOf(ctx))]);
                    if (sym > 0 && !allowed[std::size_t(sym - 1)])
                        sym = 0;
                    lastCopied = sym != 0;
                    if (sym) {
                        const int from = src[std::size_t(sym - 1)];
                        const int fp = (from / kSide + 1) * kStride + from % kSide + 1;
                        for (int c = 0; c < kChannels; ++c)
                            buf[std::size_t(c)][std::size_t(pi)] = buf[std::size_t(c)][std::size_t(fp)];
                        keys[std::size_t(i)] = keys[std::size_t(from)];
                        continue;
                    }
                }
                int greenResidual = 0;
                for (int k = 0; k < coded; ++k) {
                    const int c = order[std::size_t(k)];
                    std::int32_t* b = buf[std::size_t(c)].data() + pi;
                    // Alpha comes first, so it is this pixel's by the time a colour asks.
                    if (c != kAlpha && (skipAll || (plan.skipClearColour && alphaCoded && buf[kAlpha][std::size_t(pi)] == clear))) {
                        *b = 0;
                        continue;
                    }
                    const int w = b[-1], n = b[-kStride], nw = b[-kStride - 1], ne = b[-kStride + 1];
                    const int mx = std::max(w, n), mn = std::min(w, n);
                    const int pred = nw >= mx ? mn : nw <= mn ? mx : w + n - nw;
                    const int g = std::abs(w - nw) + std::abs(n - nw) + std::abs(ne - n);
                    const int bucket = std::min(int(std::bit_width(std::uint32_t(g))), kActivityBuckets - 1);
                    const int bits = plan.bits[std::size_t(c)];
                    const int tok = std::min(decode(*tableOf[std::size_t(c)][std::size_t(bucket)]), plan.bits[std::size_t(c)]);
                    rawBits.refill();
                    const std::uint32_t u = tok <= 1 ? std::uint32_t(tok) : (1u << (tok - 1)) + rawBits.get(tok - 1);
                    int r = unzigzag(u);
                    if (lean && c != kGreen && c != kAlpha)
                        r += greenResidual;
                    const int mask = (1 << bits) - 1;
                    *b = (pred + r) & mask;
                    if (c == kGreen)
                        greenResidual = wrapResidual(*b - pred, bits);
                }
                if (copyModes) {
                    std::uint64_t key = 0;
                    for (int c = 0; c < kChannels; ++c)
                        key = (key << 16) | std::uint32_t(buf[std::size_t(c)][std::size_t(pi)]);
                    keys[std::size_t(i)] = key;
                }
            }
        }
    }
};

bool ansUnpack(const QByteArray& blob, Pixels& px) {
    const auto* begin = reinterpret_cast<const std::uint8_t*>(blob.constData());
    Reader r{begin, begin + blob.size()};
    if (r.u8() == 0) {
        fillFlat(r, px);
        return r.ok;
    }
    const TilePlan plan = readPlan(r);
    const int modes = r.u8();
    const std::uint32_t headBytes = r.u32();
    if (!r.ok || headBytes > std::uint32_t(r.end - r.p))
        return false;
    BitReader head{r.p, r.p + headBytes};
    r.p += headBytes;
    thread_local FastDecoder dec;
    std::array<Grouping, kClasses> groupings;
    AnsTable t;
    for (int cls = 0; cls < kClasses; ++cls) {
        Grouping& g = groupings[std::size_t(cls)];
        const int edges = int(head.get(kGroupCountBits));
        for (int e = 0; e < edges; ++e)
            g.edges.push_back(int(head.get(kBucketBits)));
        for (int gi = 0; gi <= edges; ++gi) {
            if (gi >= kMostGroups || !readTable(head, kTokens, t))
                return false;
            buildSlots(t, dec.tokenSlots[std::size_t(cls)][std::size_t(gi)]);
        }
    }
    for (int c = 0; c < kChannels; ++c)
        for (int b = 0; b < kActivityBuckets; ++b)
            dec.tableOf[std::size_t(c)][std::size_t(b)] =
                &dec.tokenSlots[std::size_t(classOf(c))][std::size_t(groupings[std::size_t(classOf(c))].groupOf(b))];
    if (modes & 1)
        for (auto& copyTable : dec.copySlots) {
            if (!readTable(head, kCopySymbols, t))
                return false;
            buildSlots(t, copyTable);
        }
    const std::uint32_t ansBytes = r.u32();
    if (!r.ok || ansBytes > std::uint32_t(r.end - r.p) || ansBytes < std::uint32_t(kAnsStates * kAnsStateWords * 2))
        return false;
    const auto padded = [](std::vector<std::uint8_t>& into, const std::uint8_t* from, std::size_t n) {
        into.assign(n + kStreamPadding, 0);
        std::memcpy(into.data(), from, n);
    };
    padded(dec.words, r.p, ansBytes);
    padded(dec.raw, r.p + ansBytes, std::size_t(r.end - r.p) - ansBytes);
    dec.p = dec.words.data();
    for (auto& state : dec.x) {
        std::uint16_t hi, lo;
        std::memcpy(&hi, dec.p, 2);
        std::memcpy(&lo, dec.p + 2, 2);
        dec.p += 4;
        state = (std::uint32_t(hi) << kAnsWordBits) | lo;
    }
    dec.turn = 0;
    dec.br = FastBits{dec.raw.data(), 0, 0};
    dec.run(plan, (modes & 1) != 0, (modes & 2) != 0);
    restoreWith(
        plan, [&](int c, int i) { return int(dec.buf[std::size_t(c)][std::size_t((i / kSide + 1) * kStride + i % kSide + 1)]); }, px);
    return true;
}

// ---- The bench ----

struct Variant {
    std::string name;
    std::function<QByteArray(const Pixels&)> pack;
    std::function<bool(const QByteArray&, Pixels&)> unpack;
};

struct BenchResult {
    std::size_t bytes = 0;
    double encodeSeconds = 0, decodeSeconds = 0;
    std::size_t failures = 0;
};

double now() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Tiles whose pixels are the same as an earlier tile's in the same file: what writing them once (SameAs) would save.
std::size_t repeatedTiles(const std::vector<TileRecord>& tiles, const std::vector<QByteArray>& blobs, std::size_t& savedBytes) {
    std::unordered_map<std::string, std::size_t> seen;
    std::size_t repeats = 0;
    savedBytes = 0;
    constexpr std::size_t kSameAsBytes = 1 + 8 + 4;  // DoodleFormat.cpp's SameAs blob
    for (std::size_t i = 0; i < tiles.size(); ++i) {
        const std::string key(reinterpret_cast<const char*>(tiles[i].px.data()), sizeof(Pixels));
        if (seen.contains(key)) {
            ++repeats;
            if (std::size_t(blobs[i].size()) > kSameAsBytes)
                savedBytes += std::size_t(blobs[i].size()) - kSameAsBytes;
        } else {
            seen.emplace(key, i);
        }
    }
    return repeats;
}

}  // namespace

int convert(const QString& pluginFolder, const QString& helper, const QString& in, const QString& out) {
    io::PluginHost::setHelperPath(helper);
    FormatRegistry registry;
    registerBuiltInFormats(registry);
    const io::PluginLoadReport report =
        io::loadFormatPlugins(registry, {pluginFolder}, [](const QString&) { return io::PluginChoice::Allowed; });
    for (const QString& note : report.notes)
        std::fprintf(stderr, "plugin: %s\n", qPrintable(note));
    const auto loaded = io::loadFile(in, registry);
    if (!loaded) {
        std::fprintf(stderr, "%s: can't be opened\n", qPrintable(in));
        return 1;
    }
    for (const QString& note : loaded.value().notes)
        std::fprintf(stderr, "note: %s\n", qPrintable(note));
    const DocumentFormat* doodle = registry.forPath(out, true);
    if (!doodle || !io::saveFile(loaded.value().content, out, *doodle)) {
        std::fprintf(stderr, "%s: can't be saved\n", qPrintable(out));
        return 1;
    }
    return 0;
}

// Every raster layer's tiles, the stack's and each animation frame's, by a name ("stack-l<id>", "t<track>-f<frame>-l<id>") and
// place; all-zero tiles left out, as files leave them out. The frames' layers are held while the tiles are looked at.
struct Snapshot {
    std::vector<FrameLease> held;
    std::map<std::string, std::map<std::pair<int, int>, const Tile*>> layers;
};

void addLayers(const std::vector<LayerNode>& nodes, const std::string& prefix, Snapshot& out) {
    for (const LayerNode& n : nodes) {
        if (!n.isFolder())
            for (const auto& [coord, tile] : n.pixels.tiles())
                if (tile && std::ranges::any_of(tile->px, [](Channel v) { return v != 0; }))
                    out.layers[prefix + "l" + std::to_string(n.props.id.value())][{coord.y, coord.x}] = tile.get();
        addLayers(n.children, prefix, out);
    }
}

Snapshot snapshotOf(const DocumentContent& c) {
    Snapshot out;
    addLayers(c.state.layers.root().children, "stack-", out);
    for (const AnimationTrack& track : c.state.animation.tracks)
        for (const AnimationFrame& frame : track.frames)
            if (frame.layers) {
                out.held.push_back(frame.layers->read());
                addLayers(*out.held.back(), "t" + std::to_string(track.id) + "-f" + std::to_string(frame.id) + "-", out);
            }
    return out;
}

bool sameTiles(const Snapshot& a, const Snapshot& b, std::size_t& compared) {
    if (a.layers.size() != b.layers.size())
        return false;
    for (const auto& [name, tiles] : a.layers) {
        const auto other = b.layers.find(name);
        if (other == b.layers.end() || other->second.size() != tiles.size())
            return false;
        for (const auto& [place, tile] : tiles) {
            const auto t = other->second.find(place);
            if (t == other->second.end() || t->second->px != tile->px)
                return false;
            ++compared;
        }
    }
    return true;
}

int timeFile(const QString& in, const QString& folder, int runs) {
    FormatRegistry registry;
    registerBuiltInFormats(registry);
    const DocumentFormat* doodle = registry.byId(QStringLiteral("doodle"));
    const auto best = [runs](const std::function<void()>& f) {
        double t = 1e30;
        for (int r = 0; r < runs; ++r) {
            const double a = now();
            f();
            t = std::min(t, now() - a);
        }
        return t;
    };
    std::optional<LoadedDocument> first;
    const double openOld = best([&] { first = io::loadFile(in, registry).value(); });
    const Snapshot original = snapshotOf(first->content);
    std::size_t tiles = 0;
    for (const auto& [name, t] : original.layers) {
        tiles += t.size();
        QFile f(folder + QLatin1Char('/') + QString::fromStdString(name) + QStringLiteral(".tiles"));
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
            for (const auto& [place, tile] : t) {
                const std::array<std::int32_t, 2> xy = {place.second, place.first};
                f.write(reinterpret_cast<const char*>(xy.data()), sizeof xy);
                f.write(reinterpret_cast<const char*>(tile->px.data()), sizeof tile->px);
            }
    }
    std::printf("%s: %zu tiles in %zu layers (frames' included), opened in %.3f s\n", qPrintable(in), tiles, original.layers.size(),
                openOld);
    for (const bool split : {false, true}) {
        DoodleFormat::setSplitTilesWritten(split);
        const QString out = folder + (split ? QStringLiteral("/split.doodle") : QStringLiteral("/earlier.doodle"));
        bool saved = true;
        const double saveAll = best([&] { saved = saved && io::saveFile(first->content, out, *doodle).ok(); });
        cpu_cores::setLimit(1);
        const double saveOne = best([&] { saved = saved && io::saveFile(first->content, out, *doodle).ok(); });
        cpu_cores::setLimit(0);
        std::optional<LoadedDocument> again;
        const double openAll = best([&] { again = io::loadFile(out, registry).value(); });
        cpu_cores::setLimit(1);
        const double openOne = best([&] { again = io::loadFile(out, registry).value(); });
        cpu_cores::setLimit(0);
        std::size_t compared = 0;
        const bool same = sameTiles(original, snapshotOf(again->content), compared);
        QFile f(out);
        std::printf("  %-8s %s, %lld bytes; save %.3f s (one core %.3f s), open %.3f s (one core %.3f s); %zu tiles compared: %s\n",
                    split ? "split" : "earlier", saved ? "saved" : "NOT SAVED", (long long)f.size(), saveAll, saveOne, openAll, openOne,
                    compared, same ? "identical" : "DIFFERENT");
    }
    DoodleFormat::setSplitTilesWritten(true);
    return 0;
}

int frames(const QString& folder, int step, const QString& out) {
    const QStringList names = QDir(folder).entryList({QStringLiteral("*.png"), QStringLiteral("*.jpg")}, QDir::Files, QDir::Name);
    QFile f(out);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return 1;
    for (int k = 0; k < names.size(); k += step) {
        const QImage picture(QDir(folder).filePath(names[k]));
        TiledImage layer(picture.size());
        layer.writeImage(picture, {0, 0});
        for (const auto& [coord, tile] : layer.tiles()) {
            if (!tile)
                continue;
            const std::array<std::int32_t, 2> place = {coord.x, coord.y};
            f.write(reinterpret_cast<const char*>(place.data()), sizeof place);
            f.write(reinterpret_cast<const char*>(tile->px.data()), sizeof tile->px);
        }
    }
    return 0;
}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    if (argc >= 4 && QString::fromLocal8Bit(argv[1]) == QLatin1String("--file"))
        return timeFile(QString::fromLocal8Bit(argv[2]), QString::fromLocal8Bit(argv[3]), argc > 4 ? std::atoi(argv[4]) : kDefaultRepeats);
    if (argc == 5 && QString::fromLocal8Bit(argv[1]) == QLatin1String("--frames"))
        return frames(QString::fromLocal8Bit(argv[2]), std::atoi(argv[3]), QString::fromLocal8Bit(argv[4]));
    if (argc == 6 && QString::fromLocal8Bit(argv[1]) == QLatin1String("--convert"))
        return convert(QString::fromLocal8Bit(argv[2]), QString::fromLocal8Bit(argv[3]), QString::fromLocal8Bit(argv[4]),
                       QString::fromLocal8Bit(argv[5]));
    int repeats = kDefaultRepeats;
    QStringList only;
    QStringList files;
    bool parallel = false;
    for (int i = 1; i < argc; ++i) {
        const QString a = QString::fromLocal8Bit(argv[i]);
        if (a == QLatin1String("--repeat") && i + 1 < argc)
            repeats = std::atoi(argv[++i]);
        else if (a == QLatin1String("--parallel"))
            parallel = true;
        else if (a == QLatin1String("--only") && i + 1 < argc)
            only = QString::fromLocal8Bit(argv[++i]).split(u',');
        else
            files << a;
    }
    if (files.isEmpty()) {
        std::fprintf(stderr, "usage: %s [--repeat n] [--only variant,variant] <file.tiles>...\n", argv[0]);
        return 2;
    }
    const PlanOptions noPalette{false}, withPalette{true};
    std::vector<Variant> variants = {
        {"today", todayEncode, todayDecode},
        {"today-anim", todayAnimEncode, todayAnimDecode},
        {"s2", [](const Pixels& p) { return splitWithFallback(p, false, false); }, splitOrTodayDecode},
        {"s2|raw", [](const Pixels& p) { return splitWithFallback(p, true, false); }, splitOrTodayDecode},
        {"s2|today", [](const Pixels& p) { return splitWithFallback(p, false, true); }, splitOrTodayDecode},
        {"s2|raw|8bp",
         [](const Pixels& p) {
             QByteArray best = splitWithFallback(p, true, false);
             QByteArray eightBit = todayAnimEncode(p);  // EightBitPlanes where it is an 8-bit tile and saves 1 KB
             return eightBit[0] == kEightBitCodec && eightBit.size() < best.size() ? eightBit : best;
         },
         splitOrTodayDecode},
        {"split", [noPalette](const Pixels& p) { return zlibPack(p, Filter::Left, noPalette); },
         [](const QByteArray& b, Pixels& p) { return zlibUnpack(b, Filter::Left, p); }},
        {"med-zlib", [noPalette](const Pixels& p) { return zlibPack(p, Filter::Med, noPalette); },
         [](const QByteArray& b, Pixels& p) { return zlibUnpack(b, Filter::Med, p); }},
        {"pal-zlib", [withPalette](const Pixels& p) { return zlibPack(p, Filter::Med, withPalette); },
         [](const QByteArray& b, Pixels& p) { return zlibUnpack(b, Filter::Med, p); }},
        {"rc-nopal", [noPalette](const Pixels& p) { return rcPack(p, noPalette); }, rcUnpack},
        {"rc", [withPalette](const Pixels& p) { return rcPack(p, withPalette); }, rcUnpack},
        {"ans", [withPalette](const Pixels& p) { return ansPack(p, withPalette); }, ansUnpack},
        {"ans-nosplit", [](const Pixels& p) { return ansPack(p, PlanOptions{true, false, true, true}); }, ansUnpack},
        {"ans-nopal", [](const Pixels& p) { return ansPack(p, PlanOptions{false, true, true, true}); }, ansUnpack},
        {"ans-nocopy", [](const Pixels& p) { return ansPack(p, PlanOptions{true, true, false, true}); }, ansUnpack},
        {"ans-nogreen", [](const Pixels& p) { return ansPack(p, PlanOptions{true, true, true, false}); }, ansUnpack},
    };
    std::printf("%-28s %6s %-9s %12s %8s %10s %10s %6s\n", "file", "tiles", "variant", "bytes", "of today", "enc us/t", "dec us/t", "fail");
    for (const QString& file : files) {
        const std::vector<TileRecord> tiles = readTiles(file);
        if (tiles.empty()) {
            std::fprintf(stderr, "%s: no tiles\n", qPrintable(file));
            continue;
        }
        std::map<std::string, BenchResult> results;
        std::map<std::string, std::vector<QByteArray>> blobsOf;
        for (const Variant& v : variants) {
            if (!only.isEmpty() && v.name != "today" && !only.contains(QString::fromStdString(v.name)))
                continue;
            BenchResult res;
            std::vector<QByteArray> blobs(tiles.size());
            double bestEnc = 1e30, bestDec = 1e30;
            Pixels back{};
            for (int rep = 0; rep < repeats; ++rep) {
                const double t0 = now();
                for (std::size_t i = 0; i < tiles.size(); ++i)
                    blobs[i] = v.pack(tiles[i].px);
                const double t1 = now();
                std::size_t failures = 0;
                double dec = 0;
                for (std::size_t i = 0; i < tiles.size(); ++i) {
                    const double a = now();
                    const bool ok = v.unpack(blobs[i], back);
                    dec += now() - a;
                    if (!ok || back != tiles[i].px) {
                        if (failures == 0 && rep == 0) {  // say how the first one failed
                            std::size_t at = 0;
                            while (at < back.size() && back[at] == tiles[i].px[at])
                                ++at;
                            std::fprintf(stderr, "%s: tile %zu %s, first difference at value %zu (%d, not %d)\n", v.name.c_str(), i,
                                         ok ? "unpacked" : "refused", at, at < back.size() ? back[at] : -1,
                                         at < back.size() ? tiles[i].px[at] : -1);
                        }
                        ++failures;
                    }
                }
                bestEnc = std::min(bestEnc, t1 - t0);
                bestDec = std::min(bestDec, dec);
                res.failures = failures;
            }
            if (parallel) {
                double bestWall = 1e30;
                for (int rep = 0; rep < repeats; ++rep) {
                    std::atomic<int> bad{0};
                    const double t0 = now();
                    parallelFor(int(tiles.size()), [&](int i) {
                        thread_local Pixels out{};
                        if (!v.unpack(blobs[std::size_t(i)], out))
                            ++bad;
                    });
                    bestWall = std::min(bestWall, now() - t0);
                }
                std::printf("%-28s %6zu %-9s decoded on every core in %.1f ms (wall clock, best of %d)\n",
                            qPrintable(file.section(QLatin1Char('/'), -2)), tiles.size(), v.name.c_str(), 1e3 * bestWall, repeats);
            }
            for (const auto& b : blobs)
                res.bytes += std::size_t(b.size());
            res.encodeSeconds = bestEnc;
            res.decodeSeconds = bestDec;
            results[v.name] = res;
            blobsOf[v.name] = std::move(blobs);
        }
        const double today = double(results["today"].bytes);
        const QString shortName = file.section(QLatin1Char('/'), -2);
        for (const Variant& v : variants) {
            if (!results.contains(v.name))
                continue;
            const BenchResult& r = results[v.name];
            std::printf("%-28s %6zu %-9s %12zu %7.1f%% %10.1f %10.1f %6zu\n", qPrintable(shortName), tiles.size(), v.name.c_str(), r.bytes,
                        100.0 * double(r.bytes) / today, 1e6 * r.encodeSeconds / double(tiles.size()),
                        1e6 * r.decodeSeconds / double(tiles.size()), r.failures);
        }
        for (const char* name : {"pal-zlib", "rc", "ans", "s2|raw"}) {
            if (!blobsOf.contains(name))
                continue;
            std::size_t best = 0, todayWins = 0;
            const auto& a = blobsOf[name];
            const auto& t = blobsOf["today"];
            for (std::size_t i = 0; i < tiles.size(); ++i) {
                best += std::size_t(std::min(a[i].size(), t[i].size()));
                todayWins += t[i].size() < a[i].size();
            }
            std::printf("%-28s %6zu %-9s %12zu %7.1f%%   (today smaller on %zu tiles)\n", qPrintable(shortName), tiles.size(),
                        (std::string(name) + "|today").c_str(), best, 100.0 * double(best) / today, todayWins);
        }
        std::size_t saved = 0;
        const std::size_t rep = repeatedTiles(tiles, blobsOf["today"], saved);
        std::size_t flat = 0;
        for (const auto& t : tiles)
            flat += isFlat(t.px);
        std::printf("%-28s %6zu repeated tiles %zu (SameAs would save %zu bytes of today's), flat tiles %zu\n", qPrintable(shortName),
                    tiles.size(), rep, saved, flat);
    }
    return 0;
}
