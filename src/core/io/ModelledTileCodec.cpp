#include "core/io/ModelledTileCodec.h"

#include "core/raster/Channel.h"
#include "core/raster/TiledImage.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <memory>
#include <vector>

// The packed form, after DoodleFormat's codec byte:
//   u8 form: Flat (then the pixel, 4 × u16, and nothing more) or Planned (then the rest);
//   u8 flags: kStraightFlag (colour and alpha coded as 8-bit straight colour and alpha), kClearFlag (no colour where alpha is 0),
//             kGreenFlag (red's and blue's residuals less green's);
//   4 × u8, one per channel (R, G, B, A): its Kind;
//   u16 for each Constant channel, in channel order: its value;
//   for each Palette channel, in channel order: u8, its number of entries less one, then the entries, u16, rising;
//   u32: the range coder's bytes that follow;
//   the range coder's bytes;
//   the raw bits, least significant first, to the blob's end (the last byte's unused bits 0).
// All numbers little-endian. A channel's coded values are as in Split (SplitTileCodec.cpp): levels (Levels, or any channel with
// kStraightFlag), words (Words) or places in its palette (Palette). The plan is chosen by the same rules as Split's, so a tile
// says what it holds the same way in both; it is written here again, not shared, so that Split, which version 27 files hold,
// stays the code it was.
//
// Pixels are coded in rows, alpha, green, red and blue for each (alpha first: a pixel's colour isn't coded where alpha is 0;
// green before red and blue, which may lean on it). Each coded value:
//   - is predicted by the median edge predictor (LOCO-I) from the values left, above and above-left, a tile's border taken as 0;
//   - its residual (value less prediction, wrapped to the channel's bits) has green's residual at the pixel taken off, for red
//     and blue under kGreenFlag;
//   - the residual's zigzag code (0, -1, 1, -2, … as 0, 1, 2, 3, …) is coded as its bit length (a token, 0 … 16) through a
//     binary tree of adaptive probabilities, in a context of the channel and the bit length of its activity: |W − NW| +
//     |N − NW| + |NE − N| plus twice the size of the residual coded just left of it (CALIC's error energy);
//   - for a token of 2 or more, the bit under the leading one is coded with an adaptive probability of its own (per channel and
//     token), and the bits under that are written raw.
// Every probability starts at even for each tile, so a tile is read alone.
//
// Measured on the lossless-codec research corpus (30,263 tiles: an artist's file as saved, three SAI paintings, brush strokes, a
// recorded painting, video; phase 4): 86.2 % of Split's bytes alone, 85.5 % with Split kept where smaller (DoodleFormat.cpp's
// modelledBlob), packing in 1.61 × Split's time with both tried. Unpacking takes about 5 times Split's time (an adaptive coder
// decodes a bit at a time, where Split inflates bytes).

namespace doodlebold::modelled_codec {

namespace {

constexpr int kSide = Tile::kSize;
constexpr int kPixels = kSide * kSide;
constexpr int kChannels = 4;
constexpr int kRed = 0, kGreen = 1, kBlue = 2, kAlpha = 3;
constexpr std::array<int, kChannels> kCodingOrder = {kAlpha, kGreen, kRed, kBlue};

constexpr int kLevelStep = 257;  // an 8-bit level as a word: level × 257 (fromUnorm8)
constexpr int kLevels = 256;
constexpr int kWordValues = 65536;
constexpr int kByteBits = 8;
constexpr int kWordBits = 16;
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
constexpr std::uint8_t kGreenFlag = 4;
constexpr std::uint8_t kKnownFlags = kStraightFlag | kClearFlag | kGreenFlag;
constexpr std::uint8_t kKindBits = 3;  // a channel's byte: its Kind, nothing else

// Split's palette rule (SplitTileCodec.cpp), so the two plan a tile alike: at most 256 distinct values (places fit a byte), at
// least two (one is a constant channel), and places at least 2 bits narrower than the span of the values.
constexpr int kMostPaletteEntries = 256;
constexpr int kLeastPaletteEntries = 2;
constexpr int kPaletteLeastBitsSaved = 2;

constexpr std::size_t kFlatBytes = 1 + kChannels * sizeof(std::uint16_t);
constexpr std::size_t kStreamLengthBytes = 4;

// The range coder: Martin's (1979), binary, carries handled as the LZMA specification describes. Probabilities of a 0 are 12-bit;
// each bit moves its probability a sixteenth of the way to what it was, which learns quickly enough for a tile's 4,096 pixels
// (research: 1/32 learned too slowly there, 1/8 kept too little).
constexpr int kProbabilityBits = 12;
constexpr std::uint32_t kProbabilityOne = 1u << kProbabilityBits;
constexpr std::uint16_t kProbabilityEven = kProbabilityOne / 2;
constexpr int kAdaptShift = 4;
constexpr std::uint32_t kRangeTop = 1u << 24;  // the range is renormalised, a byte at a time, whenever it falls under this
constexpr int kFlushBytes = 5;                 // the low end's bytes written at the end, and read first
constexpr int kTopByteShift = 24;
constexpr std::uint32_t kLowWindow = 0x00FFFFFFu;  // the low end's bits kept as a byte is written
constexpr std::uint32_t kCarryLimit = 0xFF000000u;  // a low end at or past this may still carry into the bytes held back

// The model: a residual's bit length (0 … 16) through a binary tree of 5 levels (32 leaves; leaves past 16 are never coded and
// are refused when read), in a context of the channel and its activity's bit length (0 … 18: three differences of words and
// twice a residual add up to under 2^18).
constexpr int kTokenTreeLevels = 5;
constexpr int kTokenLeaves = 1 << kTokenTreeLevels;
constexpr int kTokens = kWordBits + 1;
constexpr int kActivityBuckets = kWordBits + 3;
constexpr int kLeftErrorWeight = 2;  // CALIC's error energy weighs the error to the left twice
constexpr int kLeastModelledToken = 2;  // a token from which a bit under the leading one exists to be modelled

constexpr int kStride = kSide + 2;            // a row of a padded plane: a border column on each side
constexpr int kPadded = kStride * (kSide + 1);  // and a border row above

using Values = std::array<std::array<int, kPixels>, kChannels>;
using Mask = std::array<bool, kPixels>;

struct Plan {
    bool straight = false;
    bool clear = false;
    bool green = false;
    std::array<Kind, kChannels> kind{};
    std::array<int, kChannels> constant{};
    std::array<std::vector<int>, kChannels> palette;

    // The bits of a channel's coded values.
    int bits(int c) const {
        switch (kind[std::size_t(c)]) {
        case Kind::Constant: return 0;
        case Kind::Levels: return kByteBits;
        case Kind::Words: return kWordBits;
        case Kind::Palette: return int(std::bit_width(unsigned(palette[std::size_t(c)].size() - 1)));
        }
        return 0;
    }
    // Whether a coded alpha value means alpha 0 (a clear pixel, whose colour kClearFlag leaves uncoded).
    bool alphaIsZero(int coded) const {
        return kind[kAlpha] == Kind::Palette ? palette[kAlpha][std::size_t(coded)] == 0 : coded == 0;
    }
};

// Red and blue lean on green only where all three are coded alike, as levels or as words.
bool greenCanLead(const Plan& plan) {
    const Kind k = plan.kind[kGreen];
    return (k == Kind::Levels || k == Kind::Words) && plan.kind[kRed] == k && plan.kind[kBlue] == k;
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

inline int wrapResidual(int r, int bits) {
    const int span = 1 << bits;
    r &= span - 1;
    return r >= span / 2 ? r - span : r;
}
inline std::uint32_t zigzag(int r) {
    return r >= 0 ? std::uint32_t(r) << 1 : (std::uint32_t(-r) << 1) - 1;
}
inline int unzigzag(std::uint32_t u) {
    return (u & 1) ? -int((u + 1) >> 1) : int(u >> 1);
}

inline int medianPredict(int w, int n, int nw) {
    const int high = std::max(w, n), low = std::min(w, n);
    if (nw >= high)
        return low;
    if (nw <= low)
        return high;
    return w + n - nw;
}

// ---- The range coder and raw bits ----

struct Encoder {
    std::vector<std::uint8_t> out;
    std::uint64_t low = 0;
    std::uint32_t range = 0xFFFFFFFFu;
    std::uint8_t cache = 0;
    std::uint64_t pending = 1;  // bytes held back: the cache, then 0xFF bytes a carry may still change

    void shiftLow() {
        if (std::uint32_t(low) < kCarryLimit || (low >> 32) != 0) {
            const auto carry = std::uint8_t(low >> 32);
            std::uint8_t held = cache;
            do {
                out.push_back(std::uint8_t(held + carry));
                held = 0xFF;
            } while (--pending != 0);
            cache = std::uint8_t(std::uint32_t(low) >> kTopByteShift);
        }
        ++pending;
        low = (low & kLowWindow) << kByteBits;
    }
    void bit(std::uint16_t& p, int b) {
        const std::uint32_t bound = (range >> kProbabilityBits) * p;
        if (b == 0) {
            range = bound;
            p = std::uint16_t(p + ((kProbabilityOne - p) >> kAdaptShift));
        } else {
            low += bound;
            range -= bound;
            p = std::uint16_t(p - (p >> kAdaptShift));
        }
        while (range < kRangeTop) {
            range <<= kByteBits;
            shiftLow();
        }
    }
    void finish() {
        for (int i = 0; i < kFlushBytes; ++i)
            shiftLow();
    }
};

// Reads exactly the bytes it is given: a read past them marks the stream damaged (a stream the encoder made is read to its last
// byte and no further: it writes a byte for each renormalisation and its five closing ones, and is read so).
struct Decoder {
    const std::uint8_t* p;
    const std::uint8_t* end;
    std::uint32_t range = 0xFFFFFFFFu;
    std::uint32_t code = 0;
    bool overran = false;

    int next() {
        if (p == end) {
            overran = true;
            return 0;
        }
        return *p++;
    }
    // False where the stream can't be one the encoder made: its first byte, the cache it starts with, is always 0.
    bool start() {
        if (p == end || *p != 0)
            return false;
        for (int i = 0; i < kFlushBytes; ++i)
            code = (code << kByteBits) | std::uint32_t(next());
        return !overran;
    }
    int bit(std::uint16_t& prob) {
        const std::uint32_t bound = (range >> kProbabilityBits) * prob;
        int b;
        if (code < bound) {
            range = bound;
            prob = std::uint16_t(prob + ((kProbabilityOne - prob) >> kAdaptShift));
            b = 0;
        } else {
            code -= bound;
            range -= bound;
            prob = std::uint16_t(prob - (prob >> kAdaptShift));
            b = 1;
        }
        while (range < kRangeTop) {
            range <<= kByteBits;
            code = (code << kByteBits) | std::uint32_t(next());
        }
        return b;
    }
    bool wholeAndExact() const { return !overran && p == end; }
};

struct BitWriter {
    std::vector<std::uint8_t> out;
    std::uint64_t held = 0;
    int count = 0;
    void put(std::uint32_t v, int bits) {
        held |= std::uint64_t(v) << count;
        count += bits;
        while (count >= kByteBits) {
            out.push_back(std::uint8_t(held & 0xFF));
            held >>= kByteBits;
            count -= kByteBits;
        }
    }
    void flush() {
        if (count > 0)
            out.push_back(std::uint8_t(held & 0xFF));
        held = 0;
        count = 0;
    }
};

struct BitReader {
    const std::uint8_t* p;
    const std::uint8_t* end;
    std::uint64_t held = 0;
    int count = 0;
    bool overran = false;
    std::uint32_t get(int bits) {
        while (count < bits) {
            if (p == end) {
                overran = true;
            } else {
                held |= std::uint64_t(*p++) << count;
            }
            count += kByteBits;
        }
        const auto v = std::uint32_t(held & ((std::uint64_t(1) << bits) - 1));
        held >>= bits;
        count -= bits;
        return v;
    }
    // Every byte read, and the last one's unused bits 0, as the writer leaves them.
    bool wholeAndExact() const { return !overran && p == end && held == 0; }
};

// ---- The model, and the pixels coded with it (one loop for both ways, so they can't differ) ----

struct Models {
    std::array<std::array<std::array<std::uint16_t, kTokenLeaves>, kActivityBuckets>, kChannels> token;
    std::array<std::array<std::uint16_t, kTokens>, kChannels> top;
    void reset() {
        for (auto& channel : token)
            for (auto& tree : channel)
                tree.fill(kProbabilityEven);
        for (auto& channel : top)
            channel.fill(kProbabilityEven);
    }
};

// The coded values, each channel with a border of zeros (row 0 above the tile, columns 0 and kSide + 1 beside it).
struct Planes {
    std::array<std::array<int, kPadded>, kChannels> v;
};
inline int at(int x, int y) {
    return (y + 1) * kStride + (x + 1);
}

// A thread's planes and models, made once: they are larger than a worker thread's stack should carry.
struct Work {
    Planes planes;
    Models models;
};
Work& work() {
    thread_local std::unique_ptr<Work> mine;
    if (!mine)
        mine = std::make_unique<Work>();
    return *mine;
}

template <bool Encode> struct Coder {
    Encoder* enc = nullptr;
    BitWriter* bitsOut = nullptr;
    Decoder* dec = nullptr;
    BitReader* bitsIn = nullptr;
    int bit(std::uint16_t& p, int b) {
        if constexpr (Encode) {
            enc->bit(p, b);
            return b;
        } else {
            (void)b;
            return dec->bit(p);
        }
    }
    std::uint32_t raw(std::uint32_t v, int bits) {
        if constexpr (Encode) {
            bitsOut->put(v, bits);
            return v;
        } else {
            (void)v;
            return bitsIn->get(bits);
        }
    }
};

// Codes the planned tile's values, encoding them from `planes` or decoding them into it. False (decoding only) where the bytes
// can't be the encoder's: a bit length past the channel's bits, or a palette place past its list.
template <bool Encode> bool codePixels(const Plan& plan, Planes& planes, Models& m, Coder<Encode>& coder) {
    std::array<bool, kChannels> coded{};
    std::array<int, kChannels> bits{};
    for (int c = 0; c < kChannels; ++c) {
        coded[std::size_t(c)] = plan.kind[std::size_t(c)] != Kind::Constant;
        bits[std::size_t(c)] = plan.bits(c);
    }
    const bool alwaysClear = !coded[kAlpha] && plan.clear && plan.alphaIsZero(plan.constant[kAlpha]);
    for (int y = 0; y < kSide; ++y) {
        std::array<int, kChannels> leftError{};  // the size of the residual coded just left, 0 at the row's start
        for (int x = 0; x < kSide; ++x) {
            const int i = at(x, y);
            int greenResidual = 0;
            for (const int c : kCodingOrder) {
                const auto cs = std::size_t(c);
                if (!coded[cs])
                    continue;
                auto& p = planes.v[cs];
                const bool clear = c != kAlpha && plan.clear &&
                                   (coded[kAlpha] ? plan.alphaIsZero(planes.v[kAlpha][std::size_t(i)]) : alwaysClear);
                if (clear) {
                    p[std::size_t(i)] = 0;
                    leftError[cs] = 0;
                    continue;
                }
                const int w = p[std::size_t(i - 1)], n = p[std::size_t(i - kStride)];
                const int nw = p[std::size_t(i - kStride - 1)], ne = p[std::size_t(i - kStride + 1)];
                const int predicted = medianPredict(w, n, nw);
                const int activity =
                    std::abs(w - nw) + std::abs(n - nw) + std::abs(ne - n) + kLeftErrorWeight * leftError[cs];
                const int bucket = std::min(int(std::bit_width(std::uint32_t(activity))), kActivityBuckets - 1);
                const bool lean = plan.green && (c == kRed || c == kBlue);
                const int width = bits[cs];
                int r = 0;
                std::uint32_t u = 0;
                int token = 0;
                if constexpr (Encode) {
                    r = wrapResidual(p[std::size_t(i)] - predicted, width);
                    if (lean)
                        r = wrapResidual(r - greenResidual, width);
                    u = zigzag(r);
                    token = int(std::bit_width(u));
                }
                auto& tree = m.token[cs][std::size_t(bucket)];
                int node = 1;
                for (int k = kTokenTreeLevels - 1; k >= 0; --k)
                    node = (node << 1) | coder.bit(tree[std::size_t(node)], (token >> k) & 1);
                token = node - kTokenLeaves;
                if (token > width)
                    return false;  // a bit length the channel can't have
                if (token >= kLeastModelledToken) {
                    const int under = token - 1;  // the bits under the leading one
                    const int topBit = coder.bit(m.top[cs][std::size_t(token)], int((u >> (under - 1)) & 1));
                    const std::uint32_t rest = coder.raw(u & ((1u << (under - 1)) - 1), under - 1);
                    if constexpr (!Encode)
                        u = (1u << under) | (std::uint32_t(topBit) << (under - 1)) | rest;
                } else if constexpr (!Encode) {
                    u = std::uint32_t(token);
                }
                if constexpr (!Encode) {
                    r = unzigzag(u);
                    const int residual = lean ? wrapResidual(r + greenResidual, width) : r;
                    const int value = (predicted + residual) & ((1 << width) - 1);
                    if (plan.kind[cs] == Kind::Palette && value >= int(plan.palette[cs].size()))
                        return false;
                    p[std::size_t(i)] = value;
                }
                leftError[cs] = std::abs(r);
                if (c == kGreen)
                    greenResidual = wrapResidual(p[std::size_t(i)] - predicted, width);
            }
        }
    }
    return true;
}

// ---- Packing ----

void appendU16(QByteArray& out, int v) {
    out.append(char(v & 0xFF));
    out.append(char((v >> kByteBits) & 0xFF));
}

bool isFlat(const std::uint16_t* v) {
    for (int i = 1; i < kPixels; ++i)
        if (std::memcmp(v + i * kChannels, v, kChannels * sizeof(std::uint16_t)) != 0)
            return false;
    return true;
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
        if (v[i * kChannels + kAlpha] == 0 && (v[i * kChannels + kRed] | v[i * kChannels + kGreen] | v[i * kChannels + kBlue]) != 0)
            return false;
    return true;
}

// The distinct values among the coded pixels, rising; it stops early once there are more than a palette may hold.
std::vector<int> distinctValues(const std::array<int, kPixels>& values, const Mask& coded, int range) {
    std::vector<std::uint64_t> seen(std::size_t(range / kBitmapWord), 0);
    for (int i = 0; i < kPixels; ++i)
        if (coded[std::size_t(i)])
            seen[std::size_t(values[std::size_t(i)] / kBitmapWord)] |= std::uint64_t(1) << (values[std::size_t(i)] % kBitmapWord);
    std::vector<int> out;
    for (std::size_t w = 0; w < seen.size() && int(out.size()) <= kMostPaletteEntries; ++w)
        for (std::uint64_t b = seen[w]; b != 0; b &= b - 1)
            out.push_back(int(w) * kBitmapWord + std::countr_zero(b));
    return out;
}

// Decides a channel's kind from its coded values (Split's rules) and turns them into what is coded: levels, words or places.
void planChannel(int c, Values& values, const Mask& coded, Plan& plan) {
    auto& ch = values[std::size_t(c)];
    const auto cs = std::size_t(c);
    const std::vector<int> distinct = distinctValues(ch, coded, plan.straight ? kLevels : kWordValues);
    if (distinct.size() <= 1) {
        plan.kind[cs] = Kind::Constant;
        plan.constant[cs] = distinct.empty() ? 0 : distinct.front();
        return;
    }
    bool levels = true;  // every coded value an 8-bit level (straight colour's values are levels already)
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

// The tile packed with this plan and these coded values, red and blue leaning on green or not (plan.green).
QByteArray packPlanned(const Plan& plan, const Values& values) {
    Work& w = work();
    for (int c = 0; c < kChannels; ++c) {
        auto& p = w.planes.v[std::size_t(c)];
        p.fill(0);
        for (int y = 0; y < kSide; ++y)
            for (int x = 0; x < kSide; ++x)
                p[std::size_t(at(x, y))] = values[std::size_t(c)][std::size_t(y * kSide + x)];
    }
    w.models.reset();
    Encoder enc;
    BitWriter bitsOut;
    Coder<true> coder{&enc, &bitsOut, nullptr, nullptr};
    (void)codePixels<true>(plan, w.planes, w.models, coder);
    enc.finish();
    bitsOut.flush();

    QByteArray out;
    out.append(char(Form::Planned));
    out.append(char((plan.straight ? kStraightFlag : 0) | (plan.clear ? kClearFlag : 0) | (plan.green ? kGreenFlag : 0)));
    for (int c = 0; c < kChannels; ++c)
        out.append(char(plan.kind[std::size_t(c)]));
    for (int c = 0; c < kChannels; ++c)
        if (plan.kind[std::size_t(c)] == Kind::Constant)
            appendU16(out, plan.constant[std::size_t(c)]);
    for (int c = 0; c < kChannels; ++c)
        if (plan.kind[std::size_t(c)] == Kind::Palette) {
            out.append(char(plan.palette[std::size_t(c)].size() - 1));
            for (const int entry : plan.palette[std::size_t(c)])
                appendU16(out, entry);
        }
    const auto length = std::uint32_t(enc.out.size());
    for (std::size_t k = 0; k < kStreamLengthBytes; ++k)
        out.append(char((length >> (kByteBits * k)) & 0xFF));
    out.append(reinterpret_cast<const char*>(enc.out.data()), qsizetype(enc.out.size()));
    out.append(reinterpret_cast<const char*>(bitsOut.out.data()), qsizetype(bitsOut.out.size()));
    return out;
}

// ---- Unpacking ----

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
    plan.green = (flags & kGreenFlag) != 0;
    for (int c = 0; c < kChannels; ++c) {
        const int b = r.u8();
        if (b & ~kKindBits)
            return false;
        plan.kind[std::size_t(c)] = Kind(b);
        if (plan.straight && plan.kind[std::size_t(c)] == Kind::Words)  // straight colour and alpha are levels
            return false;
    }
    if (plan.green && !greenCanLead(plan))
        return false;
    const int highest = plan.straight ? kLevels - 1 : kWordValues - 1;
    for (int c = 0; c < kChannels; ++c)
        if (plan.kind[std::size_t(c)] == Kind::Constant) {
            plan.constant[std::size_t(c)] = r.u16();
            if (plan.constant[std::size_t(c)] > highest)
                return false;
        }
    for (int c = 0; c < kChannels; ++c) {
        if (plan.kind[std::size_t(c)] != Kind::Palette)
            continue;
        const int entries = r.u8() + 1;
        if (entries < kLeastPaletteEntries)
            return false;
        auto& list = plan.palette[std::size_t(c)];
        list.resize(std::size_t(entries));
        for (int k = 0; k < entries; ++k) {
            list[std::size_t(k)] = r.u16();
            if (list[std::size_t(k)] > highest || (k > 0 && list[std::size_t(k)] <= list[std::size_t(k - 1)]))
                return false;
        }
    }
    return r.ok;
}

// The words of a channel's coded value: its level as a word, its word, or its palette entry (Constant: its value).
int wordOf(const Plan& plan, int c, int coded) {
    switch (plan.kind[std::size_t(c)]) {
    case Kind::Constant: return plan.constant[std::size_t(c)];
    case Kind::Levels: return plan.straight ? coded : coded * kLevelStep;
    case Kind::Words: return coded;
    case Kind::Palette: return plan.palette[std::size_t(c)][std::size_t(coded)];
    }
    return 0;
}

// The pixels from the coded values: straight colour premultiplied again, colour 0 where kClearFlag left it uncoded.
void restore(const Plan& plan, const Planes& planes, std::uint16_t* out) {
    const std::uint16_t* table = premultipliedTable().data();
    for (int y = 0; y < kSide; ++y)
        for (int x = 0; x < kSide; ++x) {
            const int i = at(x, y);
            std::uint16_t* px = out + (y * kSide + x) * kChannels;
            std::array<int, kChannels> v{};
            for (int c = 0; c < kChannels; ++c)
                v[std::size_t(c)] = wordOf(plan, c, planes.v[std::size_t(c)][std::size_t(i)]);
            const bool clear = plan.clear && (plan.kind[kAlpha] == Kind::Constant ? plan.alphaIsZero(plan.constant[kAlpha])
                                                                                    : plan.alphaIsZero(planes.v[kAlpha][std::size_t(i)]));
            if (plan.straight) {  // v holds levels
                const int a = v[kAlpha];
                for (int c = 0; c < kAlpha; ++c)
                    px[c] = clear ? 0 : table[std::size_t(v[std::size_t(c)] * kLevels + a)];
                px[kAlpha] = std::uint16_t(a * kLevelStep);
            } else {
                for (int c = 0; c < kAlpha; ++c)
                    px[c] = clear ? 0 : std::uint16_t(v[std::size_t(c)]);
                px[kAlpha] = std::uint16_t(v[kAlpha]);
            }
        }
}

} // namespace

QByteArray pack(const std::uint16_t* v) {
    if (isFlat(v)) {
        QByteArray out;
        out.append(char(Form::Flat));
        for (int c = 0; c < kChannels; ++c)
            appendU16(out, v[c]);
        return out;
    }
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
    for (int c = 0; c < kAlpha; ++c)  // colour that isn't coded is 0 in the planes, as the reader keeps it
        for (int i = 0; i < kPixels; ++i)
            if (!colourCoded[std::size_t(i)])
                values[std::size_t(c)][std::size_t(i)] = 0;
    QByteArray best = packPlanned(plan, values);
    if (greenCanLead(plan)) {  // red and blue leaning on green, kept where smaller
        plan.green = true;
        QByteArray leaning = packPlanned(plan, values);
        if (leaning.size() < best.size())
            best = std::move(leaning);
    }
    return best;
}

bool unpack(const std::uint8_t* packed, std::size_t size, std::uint16_t* values) {
    Reader r{packed, packed + size};
    const int form = r.u8();
    if (form == int(Form::Flat)) {
        if (size != kFlatBytes)
            return false;
        std::array<std::uint16_t, kChannels> pixel{};
        for (auto& c : pixel)
            c = std::uint16_t(r.u16());
        for (int i = 0; i < kPixels; ++i)
            std::memcpy(values + i * kChannels, pixel.data(), sizeof pixel);
        return true;
    }
    if (form != int(Form::Planned))
        return false;
    Plan plan;
    if (!readPlan(r, plan))
        return false;
    std::uint32_t length = 0;
    for (std::size_t k = 0; k < kStreamLengthBytes; ++k)
        length |= std::uint32_t(r.u8()) << (kByteBits * k);
    if (!r.ok || length > std::size_t(r.end - r.p))
        return false;
    Work& w = work();
    for (auto& p : w.planes.v)
        p.fill(0);
    w.models.reset();
    Decoder dec{r.p, r.p + length};
    BitReader bitsIn{r.p + length, r.end};
    if (!dec.start())
        return false;
    Coder<false> coder{nullptr, nullptr, &dec, &bitsIn};
    if (!codePixels<false>(plan, w.planes, w.models, coder) || !dec.wholeAndExact() || !bitsIn.wholeAndExact())
        return false;
    restore(plan, w.planes, values);
    return true;
}

}
