#include "core/io/SplitTileCodec.h"

#include "core/raster/Channel.h"
#include "core/raster/TiledImage.h"

#include <miniz.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <vector>

// The packed form, after DoodleFormat's codec byte:
//   u8 form: Flat (then the pixel, 4 × u16) or Planned (then the rest);
//   u8 flags: kStraightFlag (colour and alpha coded as 8-bit straight colour and alpha), kClearFlag (no colour where alpha is 0);
//   4 × u8, one per channel (R, G, B, A): its Kind;
//   u16 for each Constant channel, in channel order: its value;
//   u8 for each Palette channel, in channel order: its number of entries less one;
//   qCompress of: each palette's entries (u16, rising), then each coded channel's residuals in kPlaneOrder, its low bytes and then,
//   for Words, its high bytes, one for each pixel it codes (all of them, or for colour with kClearFlag those whose alpha isn't 0).
// All numbers little-endian. A channel's coded values are its levels (Levels, or any channel with kStraightFlag), its words (Words)
// or its places in its palette (Palette). A residual is the coded value less the one to its left in the row (0 at the row's start,
// and at colour that isn't coded), wrapped to the channel's bits: 8, or 16 for Words. That is today's PlanesDelta filter.
//
// Measured on the lossless-codec research corpus (32,311 tiles: an artist's 74 MB file, three SAI paintings, brush strokes, a
// recorded painting, video), each tile Raw where Raw packs smaller (DoodleFormat.cpp): 95.7 % of today's bytes, 77.9 % for video,
// saving in 0.94 × today's time; the artist's file opens in 0.95 × today's time on 16 cores, 1.16 × on one (the bounded inflate
// below is slower than Qt's zlib). The median edge predictor (LOCO-I) in place of the left neighbour
// packed the corpus to 93 % but opened tiles 1.5 to 2 × slower, so it was left out (decided 2026-12-18: "Simple first", opening at
// about today's speed); the research's report keeps the numbers.

namespace doodlebold::split_codec {

namespace {

constexpr int kSide = Tile::kSize;
constexpr int kPixels = kSide * kSide;
constexpr int kChannels = 4;
constexpr int kAlpha = 3;
// The planes' order: alpha first, so a reader knows which pixels are clear before it reads their colour.
constexpr std::array<int, kChannels> kPlaneOrder = {kAlpha, 0, 1, 2};

constexpr int kLevelStep = 257;  // an 8-bit level as a word: level × 257 (fromUnorm8)
constexpr int kLevels = 256;     // 8-bit levels 0 … 255
constexpr int kWordValues = 65536;
constexpr int kByteBits = 8;     // the bits of a level's or a place's residual, and of each byte plane
constexpr int kWordBits = 16;    // the bits of a word's residual
constexpr int kBitmapWord = 64;  // the bits of each word of distinctValues's bitmap

enum class Form : std::uint8_t {
    Flat = 0,
    Planned = 1
};
enum class Kind : std::uint8_t {
    Constant = 0,
    Levels = 1,
    Words = 2,
    Palette = 3
};

constexpr std::uint8_t kStraightFlag = 1;
constexpr std::uint8_t kClearFlag = 2;
constexpr std::uint8_t kKnownFlags = kStraightFlag | kClearFlag;
constexpr std::uint8_t kKindBits = 3;  // a channel's byte: its Kind, nothing else

// A channel takes a palette when it has at most this many distinct coded values (its places then fit a byte; a drawn layer's tile
// has a few dozen) and at least two (one is a constant channel),
constexpr int kMostPaletteEntries = 256;
constexpr int kLeastPaletteEntries = 2;
// and when its places need at least this many bits fewer than the span of its values: places in a list of close values (a
// picture's levels) pack worse than the values themselves (phase 1 measured palettes on every channel of 256 values or fewer: they
// cost dense 8-bit pictures 4 points; with this rule they cost nothing there and keep the drawn layers' gain, 99.8 → 73.6 % on one).
constexpr int kPaletteLeastBitsSaved = 2;

constexpr std::size_t kFlatBytes = 1 + kChannels * sizeof(std::uint16_t);
constexpr std::size_t kQCompressPrefix = 4;  // qCompress's unpacked size, big-endian, before its zlib stream
// The most a body can hold: every palette full, every channel's planes words for every pixel.
constexpr std::size_t kMostBody = kChannels * kMostPaletteEntries * sizeof(std::uint16_t) + kChannels * kPixels * sizeof(std::uint16_t);

using Plane = std::array<std::uint16_t, kPixels>;
using Mask = std::array<bool, kPixels>;

struct Plan {
    bool straight = false;
    bool clear = false;
    std::array<Kind, kChannels> kind{};
    std::array<int, kChannels> constant{};
    std::array<std::vector<int>, kChannels> palette;
};

int bitsOf(Kind kind) {
    return kind == Kind::Words ? kWordBits : kByteBits;
}

int bytesOf(Kind kind) {
    return kind == Kind::Constant ? 0 : bitsOf(kind) / kByteBits;
}

// TiledImage::premultiplied's word for each 8-bit straight colour and alpha: [colour × 256 + alpha].
const std::vector<std::uint16_t>& premultipliedTable() {
    static const std::vector<std::uint16_t> table = [] {
        std::vector<std::uint16_t> t(std::size_t(kLevels) * kLevels);
        for (int c = 0; c < kLevels; ++c)
            for (int a = 0; a < kLevels; ++a)
                t[std::size_t(c * kLevels + a)] = static_cast<std::uint16_t>(mulChannel(c * kLevelStep, a * kLevelStep));
        return t;
    }();
    return table;
}

void appendU16(QByteArray& out, int v) {
    out.append(char(v & 0xFF));
    out.append(char((v >> kByteBits) & 0xFF));
}

// ---- Packing ----

bool isFlat(const std::uint16_t* v) {
    for (int i = 1; i < kPixels; ++i)
        if (std::memcmp(v + i * kChannels, v, kChannels * sizeof(std::uint16_t)) != 0)
            return false;
    return true;
}

QByteArray flatBlob(const std::uint16_t* v) {
    QByteArray out;
    out.append(char(Form::Flat));
    for (int c = 0; c < kChannels; ++c)
        appendU16(out, v[c]);
    return out;
}

// The 8-bit straight colour whose premultiplied word is v under the alpha level a; -1 if there is none.
int straightLevel(int v, int alphaLevel, const std::vector<std::uint16_t>& table) {
    if (alphaLevel == 0)
        return v == 0 ? 0 : -1;
    const int alpha = alphaLevel * kLevelStep;
    const int guess = int((std::int64_t(v) * (kLevels - 1) + alpha / 2) / alpha);
    for (int c = std::max(0, guess - 1); c <= std::min(kLevels - 1, guess + 1); ++c)
        if (table[std::size_t(c * kLevels + alphaLevel)] == v)
            return c;
    return -1;
}

using Values = std::array<std::array<int, kPixels>, kChannels>;

// Every pixel as an 8-bit straight colour and alpha, into `out` as levels; false if any pixel isn't one.
bool asStraight(const std::uint16_t* v, Values& out) {
    const std::vector<std::uint16_t>& table = premultipliedTable();
    for (int i = 0; i < kPixels; ++i) {
        const int a = v[i * kChannels + kAlpha];
        if (a % kLevelStep != 0)
            return false;
        out[kAlpha][std::size_t(i)] = a / kLevelStep;
        for (int c = 0; c < kAlpha; ++c) {
            const int level = straightLevel(v[i * kChannels + c], a / kLevelStep, table);
            if (level < 0)
                return false;
            out[std::size_t(c)][std::size_t(i)] = level;
        }
    }
    return true;
}

bool clearColourIsZero(const std::uint16_t* v) {
    for (int i = 0; i < kPixels; ++i)
        if (v[i * kChannels + kAlpha] == 0 && (v[i * kChannels] | v[i * kChannels + 1] | v[i * kChannels + 2]) != 0)
            return false;
    return true;
}

// The distinct values among the coded pixels, rising. It may stop early once there are more than kMostPaletteEntries.
std::vector<int> distinctValues(const std::array<int, kPixels>& values, const Mask& coded, int range) {
    std::vector<std::uint64_t> seen(std::size_t(range / kBitmapWord), 0);
    for (int i = 0; i < kPixels; ++i)
        if (coded[std::size_t(i)])
            seen[std::size_t(values[std::size_t(i)] / kBitmapWord)] |= std::uint64_t(1) << (values[std::size_t(i)] % kBitmapWord);
    std::vector<int> out;
    for (std::size_t w = 0; w < seen.size() && int(out.size()) <= kMostPaletteEntries; ++w)
        for (std::uint64_t bits = seen[w]; bits != 0; bits &= bits - 1)
            out.push_back(int(w) * kBitmapWord + std::countr_zero(bits));
    return out;
}

// Decides a channel's kind from its coded values, and turns them into what is coded: levels, words or places.
void planChannel(int c, Values& values, const Mask& coded, Plan& plan) {
    auto& ch = values[std::size_t(c)];
    const auto cs = std::size_t(c);
    const std::vector<int> distinct = distinctValues(ch, coded, plan.straight ? kLevels : kWordValues);
    if (distinct.size() <= 1) {
        plan.kind[cs] = Kind::Constant;
        plan.constant[cs] = distinct.empty() ? 0 : distinct.front();
        return;
    }
    bool levels = true;  // every coded value an 8-bit level (always so for straight colour, whose values are levels already)
    if (!plan.straight)
        for (int i = 0; i < kPixels && levels; ++i)
            levels = !coded[std::size_t(i)] || ch[std::size_t(i)] % kLevelStep == 0;
    const int unit = plan.straight || !levels ? 1 : kLevelStep;
    const int placeBits = int(std::bit_width(unsigned(distinct.size() - 1)));
    const int spanBits = int(std::bit_width(unsigned((distinct.back() - distinct.front()) / unit)));
    if (int(distinct.size()) >= kLeastPaletteEntries && int(distinct.size()) <= kMostPaletteEntries &&
        placeBits + kPaletteLeastBitsSaved <= spanBits) {
        plan.kind[cs] = Kind::Palette;
        plan.palette[cs] = distinct;
        for (int i = 0; i < kPixels; ++i)
            if (coded[std::size_t(i)])
                ch[std::size_t(i)] = int(std::ranges::lower_bound(distinct, ch[std::size_t(i)]) - distinct.begin());
        return;
    }
    plan.kind[cs] = levels ? Kind::Levels : Kind::Words;
    if (levels && !plan.straight)
        for (int& v : ch)
            v /= kLevelStep;
}

// A channel's residuals, as its planes: each coded value less the coded one to its left (0 at the row's start, and where a pixel
// isn't coded), low bytes and then, for Words, high bytes.
void appendPlanes(const std::array<int, kPixels>& ch, const Mask& coded, Kind kind, QByteArray& body) {
    const int mask = (1 << bitsOf(kind)) - 1;
    std::vector<int> residuals;
    residuals.reserve(kPixels);
    for (int y = 0; y < kSide; ++y) {
        int left = 0;
        for (int x = 0; x < kSide; ++x) {
            const auto i = std::size_t(y * kSide + x);
            const int value = coded[i] ? ch[i] : 0;
            if (coded[i])
                residuals.push_back((value - left) & mask);
            left = value;
        }
    }
    const qsizetype start = body.size();
    const auto n = qsizetype(residuals.size());
    body.resize(start + n * bytesOf(kind));
    char* out = body.data() + start;
    for (qsizetype k = 0; k < n; ++k)
        out[k] = char(residuals[std::size_t(k)] & 0xFF);
    if (kind == Kind::Words)
        for (qsizetype k = 0; k < n; ++k)
            out[n + k] = char(residuals[std::size_t(k)] >> kByteBits);
}

} // namespace

QByteArray pack(const std::uint16_t* v) {
    if (isFlat(v))
        return flatBlob(v);
    Plan plan;
    Values values;
    plan.straight = asStraight(v, values);
    if (!plan.straight)
        for (int i = 0; i < kPixels; ++i)
            for (int c = 0; c < kChannels; ++c)
                values[std::size_t(c)][std::size_t(i)] = v[i * kChannels + c];
    plan.clear = plan.straight || clearColourIsZero(v);
    Mask all{}, colourCoded{};
    all.fill(true);
    for (int i = 0; i < kPixels; ++i)
        colourCoded[std::size_t(i)] = !plan.clear || v[i * kChannels + kAlpha] != 0;
    for (int c = 0; c < kChannels; ++c)
        planChannel(c, values, c == kAlpha ? all : colourCoded, plan);

    QByteArray body;
    body.reserve(kChannels * kMostPaletteEntries * int(sizeof(std::uint16_t)) + kChannels * kPixels * kWordBits / kByteBits);
    for (int c = 0; c < kChannels; ++c)
        for (const int entry : plan.palette[std::size_t(c)])
            appendU16(body, entry);
    for (const int c : kPlaneOrder)
        if (plan.kind[std::size_t(c)] != Kind::Constant)
            appendPlanes(values[std::size_t(c)], c == kAlpha ? all : colourCoded, plan.kind[std::size_t(c)], body);

    QByteArray out;
    out.append(char(Form::Planned));
    out.append(char((plan.straight ? kStraightFlag : 0) | (plan.clear ? kClearFlag : 0)));
    for (int c = 0; c < kChannels; ++c)
        out.append(char(plan.kind[std::size_t(c)]));
    for (int c = 0; c < kChannels; ++c)
        if (plan.kind[std::size_t(c)] == Kind::Constant)
            appendU16(out, plan.constant[std::size_t(c)]);
    for (int c = 0; c < kChannels; ++c)
        if (plan.kind[std::size_t(c)] == Kind::Palette)
            out.append(char(plan.palette[std::size_t(c)].size() - 1));
    out += qCompress(body);
    return out;
}

// ---- Unpacking ----

namespace {

// Bytes read with every read checked against the end.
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
        const int low = u8();
        return low | (u8() << kByteBits);
    }
};

bool readPlan(Reader& r, Plan& plan) {
    const int flags = r.u8();
    if (flags & ~kKnownFlags)
        return false;
    plan.straight = (flags & kStraightFlag) != 0;
    plan.clear = (flags & kClearFlag) != 0;
    for (int c = 0; c < kChannels; ++c) {
        const int b = r.u8();
        if (b & ~kKindBits)
            return false;
        plan.kind[std::size_t(c)] = Kind(b);
        if (plan.straight && plan.kind[std::size_t(c)] == Kind::Words)  // straight colour and alpha are levels
            return false;
    }
    const int highest = plan.straight ? kLevels - 1 : kWordValues - 1;
    for (int c = 0; c < kChannels; ++c)
        if (plan.kind[std::size_t(c)] == Kind::Constant) {
            plan.constant[std::size_t(c)] = r.u16();
            if (plan.constant[std::size_t(c)] > highest)
                return false;
        }
    for (int c = 0; c < kChannels; ++c)
        if (plan.kind[std::size_t(c)] == Kind::Palette) {
            const int entries = r.u8() + 1;
            if (entries < kLeastPaletteEntries)
                return false;
            plan.palette[std::size_t(c)].resize(std::size_t(entries));
        }
    return r.ok;
}

// The palettes' entries from the start of the unpacked body: each rising, and levels where colour is straight.
bool readPalettes(const std::uint8_t*& at, Plan& plan) {
    const int highest = plan.straight ? kLevels - 1 : kWordValues - 1;
    for (auto& palette : plan.palette) {
        int last = -1;
        for (int& entry : palette) {
            entry = at[0] | (at[1] << kByteBits);
            at += sizeof(std::uint16_t);
            if (entry <= last || entry > highest)
                return false;
            last = entry;
        }
    }
    return true;
}

// A channel's coded values from its planes (`low`, then `high` for Words), 0 where `coded` says a pixel isn't coded. Made once for
// each kind of plane, so the loop tests nothing it needn't.
template <bool Wide, bool Sparse>
void decodePlane(const std::uint8_t* low, const std::uint8_t* high, const Mask& coded, int mask, Plane& out) {
    std::size_t k = 0;
    for (int y = 0; y < kSide; ++y) {
        int left = 0;
        for (int x = 0; x < kSide; ++x) {
            const auto i = std::size_t(y * kSide + x);
            if (Sparse && !coded[i]) {
                left = 0;
                out[i] = 0;
                continue;
            }
            int r = low[k];
            if (Wide)
                r |= high[k] << kByteBits;
            ++k;
            left = (left + r) & mask;
            out[i] = std::uint16_t(left);
        }
    }
}

// A channel's coded values, `count` of them, from its planes at `at`. False if a place falls outside its palette.
bool readChannel(const std::uint8_t* at, std::size_t count, const Plan& plan, int c, const Mask& coded, Plane& out) {
    const auto cs = std::size_t(c);
    const Kind kind = plan.kind[cs];
    const int mask = (1 << bitsOf(kind)) - 1;
    const bool sparse = count != std::size_t(kPixels);
    const std::uint8_t* high = at + count;
    if (kind == Kind::Words) {
        if (sparse)
            decodePlane<true, true>(at, high, coded, mask, out);
        else
            decodePlane<true, false>(at, high, coded, mask, out);
        return true;
    }
    if (sparse)
        decodePlane<false, true>(at, high, coded, mask, out);
    else
        decodePlane<false, false>(at, high, coded, mask, out);
    if (kind != Kind::Palette)
        return true;
    const auto places = std::uint16_t(plan.palette[cs].size());
    return std::ranges::all_of(out, [places](std::uint16_t place) { return place < places; });
}

// A channel's word (or, for straight colour, level) at a pixel, from its coded value.
int valueOf(const Plan& plan, int c, int coded) {
    const auto cs = std::size_t(c);
    switch (plan.kind[cs]) {
    case Kind::Constant: return plan.constant[cs];
    case Kind::Levels: return plan.straight ? coded : coded * kLevelStep;
    case Kind::Words: return coded;
    case Kind::Palette: return plan.palette[cs][std::size_t(coded)];
    }
    return 0;
}

// One channel's words (or straight levels), from its coded values in place, by its kind.
void channelValues(const Plan& plan, int c, Plane& plane) {
    const auto cs = std::size_t(c);
    switch (plan.kind[cs]) {
    case Kind::Constant: plane.fill(std::uint16_t(plan.constant[cs])); break;
    case Kind::Levels:
        if (!plan.straight)
            for (auto& v : plane)
                v = std::uint16_t(v * kLevelStep);
        break;
    case Kind::Words: break;
    case Kind::Palette:
        for (auto& v : plane)
            v = std::uint16_t(plan.palette[cs][v]);
        break;
    }
}

// The pixels from the channels' coded values: each channel's values, colour 0 where it isn't coded, straight colour premultiplied,
// then interleaved.
void restore(const Plan& plan, std::array<Plane, kChannels>& planes, const Mask& colourCoded, bool someClear, std::uint16_t* out) {
    for (int c = 0; c < kChannels; ++c)
        channelValues(plan, c, planes[std::size_t(c)]);
    if (someClear)  // whatever a channel's kind makes of a coded 0
        for (int c = 0; c < kAlpha; ++c)
            for (int i = 0; i < kPixels; ++i)
                if (!colourCoded[std::size_t(i)])
                    planes[std::size_t(c)][std::size_t(i)] = 0;
    if (plan.straight) {
        const std::uint16_t* table = premultipliedTable().data();
        Plane& alpha = planes[kAlpha];
        for (int c = 0; c < kAlpha; ++c)
            for (int i = 0; i < kPixels; ++i)
                planes[std::size_t(c)][std::size_t(i)] = table[planes[std::size_t(c)][std::size_t(i)] * kLevels + alpha[std::size_t(i)]];
        for (auto& a : alpha)
            a = std::uint16_t(a * kLevelStep);
    }
    for (int i = 0; i < kPixels; ++i)
        for (int c = 0; c < kChannels; ++c)
            out[i * kChannels + c] = planes[std::size_t(c)][std::size_t(i)];
}

bool unpackFlat(const std::uint8_t* packed, std::size_t size, std::uint16_t* values) {
    if (size != kFlatBytes)
        return false;
    std::array<std::uint16_t, kChannels> pixel{};
    for (int c = 0; c < kChannels; ++c)
        pixel[std::size_t(c)] = std::uint16_t(packed[1 + 2 * c] | (packed[2 + 2 * c] << kByteBits));
    for (int i = 0; i < kPixels; ++i)
        std::memcpy(values + i * kChannels, pixel.data(), sizeof pixel);
    return true;
}

} // namespace

bool unpack(const std::uint8_t* packed, std::size_t size, std::uint16_t* values) {
    if (size < 1)
        return false;
    if (packed[0] == std::uint8_t(Form::Flat))
        return unpackFlat(packed, size, values);
    if (packed[0] != std::uint8_t(Form::Planned))
        return false;
    Reader r{packed + 1, packed + size};
    Plan plan;
    if (!readPlan(r, plan))
        return false;

    // What the body must hold, from the plan: its palettes, alpha's planes, and each coded colour channel's planes for every pixel
    // whose colour is coded (known only once alpha is read: here, at most all of them).
    std::size_t paletteBytes = 0, colourBytesEach = 0;
    for (const auto& palette : plan.palette)
        paletteBytes += palette.size() * sizeof(std::uint16_t);
    for (int c = 0; c < kAlpha; ++c)
        colourBytesEach += std::size_t(bytesOf(plan.kind[std::size_t(c)]));
    const std::size_t alphaBytes = std::size_t(kPixels) * std::size_t(bytesOf(plan.kind[kAlpha]));
    const std::size_t most = paletteBytes + alphaBytes + std::size_t(kPixels) * colourBytesEach;
    const auto rest = std::size_t(r.end - r.p);
    if (rest < kQCompressPrefix)
        return false;
    const std::size_t claimed = (std::size_t(r.p[0]) << 24) | (std::size_t(r.p[1]) << 16) | (std::size_t(r.p[2]) << 8) | r.p[3];
    if (claimed < paletteBytes + alphaBytes || claimed > most)
        return false;  // checked before anything is inflated
    // Inflated (miniz) into a buffer of the most a body can hold, and refused if it doesn't end at exactly the size claimed:
    // qUncompress takes the claim as a hint, and inflates whatever the stream holds (a 100 KB stream to 100 MB, tried).
    thread_local std::array<std::uint8_t, kMostBody> body;
    auto inflated = mz_ulong(claimed);
    if (mz_uncompress(body.data(), &inflated, r.p + kQCompressPrefix, mz_ulong(rest - kQCompressPrefix)) != MZ_OK || inflated != claimed)
        return false;
    const std::uint8_t* at = body.data();
    if (!readPalettes(at, plan))
        return false;

    thread_local std::array<Plane, kChannels> planes;
    Mask all{}, colourCoded{};
    all.fill(true);
    if (plan.kind[kAlpha] != Kind::Constant) {
        if (!readChannel(at, kPixels, plan, kAlpha, all, planes[kAlpha]))
            return false;
        at += alphaBytes;
    }
    std::size_t colourPixels = 0;
    for (int i = 0; i < kPixels; ++i) {
        const int alpha = valueOf(plan, kAlpha, planes[kAlpha][std::size_t(i)]);
        colourCoded[std::size_t(i)] = !plan.clear || alpha != 0;
        colourPixels += colourCoded[std::size_t(i)];
    }
    if (claimed != paletteBytes + alphaBytes + colourPixels * colourBytesEach)
        return false;
    for (int c = 0; c < kAlpha; ++c) {
        if (plan.kind[std::size_t(c)] == Kind::Constant)
            continue;
        if (!readChannel(at, colourPixels, plan, c, colourCoded, planes[std::size_t(c)]))
            return false;
        at += colourPixels * std::size_t(bytesOf(plan.kind[std::size_t(c)]));
    }
    restore(plan, planes, colourCoded, colourPixels != std::size_t(kPixels), values);
    return true;
}

}
