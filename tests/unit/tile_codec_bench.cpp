// Research for a smaller lossless packing of 8-bit tiles (animation storage, round 2): how small and how fast each way of packing
// a video tile's high bytes is, against today's (frame_codec::EightBitPacker: channel planes, Sub filter, deflate).
//
//   doodlebold_tile_codec_bench <folder of PNG or JPEG frames> [<every nth frame> [--dump <folder>] [--finalists]]
//
// Each picture is written into a 1920 × 1080 layer as Add Video writes its pictures (TiledImage::writeImage), and each 8-bit tile
// is packed every way: its bytes as channel planes or interleaved as pixels; PNG's filters (None, Sub, Up, Average, Paeth) or the
// best one for each row, chosen as PNG encoders do (the least sum of the residuals as signed bytes); with or without green taken
// from red and blue first; deflated (miniz) at levels 1, 6 and 9, with the default and the filtered strategies. Every packing is
// unpacked again and checked against the tile, and both ways are timed, on one thread. Today's packing is the planes, Sub, level 6
// row, and its size is checked against EightBitPacker's own.
// --dump: the filtered bytes of a few packings, one record per tile (u32 length, then the bytes), to try other compressors on them
// outside the program (animation-storage-2-raw/zstd_estimate.py).
// A picture smaller than the canvas is scaled up onto it as Add Video does (pictureOnCanvas): give the pictures Add Video's cache
// holds (FFmpeg's, at the size and as the JPEG it reads them at) to measure what its frames would take.
// --finalists: only today's packing and the few that lead on full-size pictures, so a run takes a minute. No file format is
// changed.

#include "core/animation/AnimationVideo.h"
#include "core/animation/FrameTileCodec.h"
#include "core/raster/TiledImage.h"

#include <miniz.h>

#include <QDir>
#include <QFile>
#include <QImage>
#include <QString>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

using namespace doodlebold;

namespace {

// The research's clips are 1080p, as the frames-off-memory and storage research measured.
constexpr int kCanvasWidth = 1920;
constexpr int kCanvasHeight = 1080;
constexpr int kChannels = 4;
constexpr int kGreen = 1;
constexpr int kBlue = 2;
constexpr int kSide = Tile::kSize;
constexpr std::size_t kTileBytes = std::size_t(Tile::kValues);  // one byte a value: the high bytes alone
constexpr int kByteBits = 8;
constexpr int kRawDeflateWindowBits = -MZ_DEFAULT_WINDOW_BITS;  // as FrameTileCodec.cpp packs
// Room for deflate's stored blocks and the per-row filter bytes, far under an eighth of a tile.
constexpr std::size_t kPackedRoom = kTileBytes + kTileBytes / 8;
// Every 4th picture by default: 12 of a 2 s clip's 48, so the 96 packings of every tile run in minutes, not an hour. Neighbouring
// pictures of these clips are alike, so the sizes per frame barely move with the step.
constexpr int kDefaultFrameStep = 4;
// The level today's packing is written at in a file (DoodleFormat.cpp's kFileEightBitLevel), so the baseline row is a file's.
constexpr int kTodaysFileLevel = 6;
// The frame store's level (FrameStore.cpp's kStoreLevel).
constexpr int kStoreLevel = 1;
// miniz's levels tried: its fastest (the store's), the file's today, and its last before the "uber" level 10.
constexpr std::array<int, 3> kLevels = {1, 6, 9};
constexpr double kMicrosecondsPerSecond = 1e6;
constexpr double kBytesPerMB = 1e6;
constexpr double kPercent = 100.0;

enum class Layout { Planes, Interleaved };
// BestPerPlane: one of PNG's filters for each channel's plane, chosen as for a row. UpOrPaethGreen: each tile packed both ways that
// lead (Up; Paeth with green subtracted, planes) and the smaller kept, a byte saying which.
enum class Filter { None, Sub, Up, Average, Paeth, BestPerRow, BestPerPlane, UpOrPaethGreen };
constexpr int kPngFilters = 5;  // None to Paeth, the filters a row can choose from

struct Packing {
    Layout layout;
    Filter filter;
    bool greenSubtracted;
    int level;
    int strategy;  // MZ_DEFAULT_STRATEGY or MZ_FILTERED
};

std::string nameOf(const Packing& p) {
    static const char* filters[] = {"none", "sub", "up", "average", "paeth", "best-row", "best-plane", "up-or-paeth-green"};
    std::string name = p.layout == Layout::Planes ? "planes" : "pixels";
    name += std::string(" ") + filters[int(p.filter)];
    name += p.greenSubtracted ? " -green" : "";
    name += " L" + std::to_string(p.level);
    name += p.strategy == MZ_FILTERED ? " filtered" : "";
    return name;
}

// A tile's high bytes, interleaved as its pixels: pixel (x, y) channel c at (y * kSide + x) * kChannels + c.
using Bytes = std::vector<std::uint8_t>;

Bytes highBytesOf(const Tile& tile) {
    Bytes out(kTileBytes);
    for (std::size_t i = 0; i < kTileBytes; ++i)
        out[i] = std::uint8_t(tile.px[i] >> kByteBits);
    return out;
}

std::size_t at(int x, int y, int c) {
    return (std::size_t(y) * kSide + std::size_t(x)) * kChannels + std::size_t(c);
}

// Green taken from red and blue: in a photo the three channels move together, so what is left is smaller (as lossless WebP does).
void subtractGreen(Bytes& b) {
    for (std::size_t i = 0; i < b.size(); i += kChannels) {
        b[i] = std::uint8_t(b[i] - b[i + kGreen]);
        b[i + kBlue] = std::uint8_t(b[i + kBlue] - b[i + kGreen]);
    }
}

void addGreen(Bytes& b) {
    for (std::size_t i = 0; i < b.size(); i += kChannels) {
        b[i] = std::uint8_t(b[i] + b[i + kGreen]);
        b[i + kBlue] = std::uint8_t(b[i + kBlue] + b[i + kGreen]);
    }
}

int paeth(int a, int b, int c) {
    const int p = a + b - c;
    const int pa = std::abs(p - a), pb = std::abs(p - b), pc = std::abs(p - c);
    if (pa <= pb && pa <= pc)
        return a;
    return pb <= pc ? b : c;
}

// What filter `f` predicts for the byte at (x, y, c) from its neighbours in the same channel (0 outside the tile).
std::uint8_t predict(const Bytes& b, Filter f, int x, int y, int c) {
    const int left = x > 0 ? b[at(x - 1, y, c)] : 0;
    const int up = y > 0 ? b[at(x, y - 1, c)] : 0;
    const int upLeft = x > 0 && y > 0 ? b[at(x - 1, y - 1, c)] : 0;
    switch (f) {
    case Filter::None:
        return 0;
    case Filter::Sub:
        return std::uint8_t(left);
    case Filter::Up:
        return std::uint8_t(up);
    case Filter::Average:
        return std::uint8_t((left + up) / 2);
    case Filter::Paeth:
        return std::uint8_t(paeth(left, up, upLeft));
    case Filter::BestPerRow:
    case Filter::BestPerPlane:
    case Filter::UpOrPaethGreen:
        break;
    }
    return 0;
}

// A row of a plane (one channel) or of pixels (every channel): the bytes one filter choice covers.
struct Row {
    int y;
    int firstChannel;
    int channels;
};

std::vector<Row> rowsOf(Layout layout) {
    std::vector<Row> rows;
    if (layout == Layout::Planes) {
        for (int c = 0; c < kChannels; ++c)
            for (int y = 0; y < kSide; ++y)
                rows.push_back({y, c, 1});
    } else {
        for (int y = 0; y < kSide; ++y)
            rows.push_back({y, 0, kChannels});
    }
    return rows;
}

void filterRow(const Bytes& b, Filter f, const Row& r, Bytes& out) {
    for (int x = 0; x < kSide; ++x)
        for (int c = r.firstChannel; c < r.firstChannel + r.channels; ++c)
            out.push_back(std::uint8_t(b[at(x, r.y, c)] - predict(b, f, x, r.y, c)));
}

// PNG's rule of thumb for choosing a row's filter: the one whose residuals, read as signed bytes, sum smallest. Over `rows`: one
// row, or a whole plane's.
Filter bestFilterFor(const Bytes& b, const std::vector<Row>& rows) {
    Filter best = Filter::None;
    long bestSum = -1;
    Bytes residuals;
    for (int f = 0; f < kPngFilters; ++f) {
        residuals.clear();
        for (const Row& r : rows)
            filterRow(b, Filter(f), r, residuals);
        long sum = 0;
        for (const std::uint8_t v : residuals)
            sum += std::abs(int(std::int8_t(v)));
        if (bestSum < 0 || sum < bestSum)
            best = Filter(f), bestSum = sum;
    }
    return best;
}

// The rows of channel `c`'s plane.
std::vector<Row> planeRows(int c) {
    std::vector<Row> rows;
    for (int y = 0; y < kSide; ++y)
        rows.push_back({y, c, 1});
    return rows;
}

// The filtered bytes in the packing's order; with BestPerRow, each row starts with its filter's number, as in PNG, and with
// BestPerPlane each plane does.
Bytes filtered(const Bytes& b, const Packing& p) {
    Bytes out;
    out.reserve(kPackedRoom);
    Filter planeFilter = Filter::None;
    for (const Row& r : rowsOf(p.layout)) {
        Filter f = p.filter;
        if (f == Filter::BestPerRow) {
            f = bestFilterFor(b, {r});
            out.push_back(std::uint8_t(f));
        } else if (f == Filter::BestPerPlane) {
            if (r.y == 0) {
                planeFilter = bestFilterFor(b, planeRows(r.firstChannel));
                out.push_back(std::uint8_t(planeFilter));
            }
            f = planeFilter;
        }
        filterRow(b, f, r, out);
    }
    return out;
}

bool unfiltered(const Bytes& in, const Packing& p, Bytes& b) {
    b.assign(kTileBytes, 0);
    std::size_t i = 0;
    Filter planeFilter = Filter::None;
    for (const Row& r : rowsOf(p.layout)) {
        Filter f = p.filter;
        const bool chosenHere = f == Filter::BestPerRow || (f == Filter::BestPerPlane && r.y == 0);
        if (chosenHere) {
            if (i >= in.size() || in[i] >= kPngFilters)
                return false;
            planeFilter = Filter(in[i++]);
        }
        if (f == Filter::BestPerRow || f == Filter::BestPerPlane)
            f = planeFilter;
        for (int x = 0; x < kSide; ++x)
            for (int c = r.firstChannel; c < r.firstChannel + r.channels; ++c) {
                if (i >= in.size())
                    return false;
                b[at(x, r.y, c)] = std::uint8_t(in[i++] + predict(b, f, x, r.y, c));
            }
    }
    return i == in.size();
}

class Deflater {
public:
    Deflater() : m_compressor(tdefl_compressor_alloc()) {}
    ~Deflater() { tdefl_compressor_free(m_compressor); }
    Deflater(const Deflater&) = delete;
    Deflater& operator=(const Deflater&) = delete;

    Bytes deflate(const Bytes& in, int level, int strategy) {
        Bytes out(kPackedRoom);
        std::size_t inSize = in.size(), outSize = out.size();
        const mz_uint flags = tdefl_create_comp_flags_from_zip_params(level, kRawDeflateWindowBits, strategy);
        if (tdefl_init(m_compressor, nullptr, nullptr, int(flags)) != TDEFL_STATUS_OKAY ||
            tdefl_compress(m_compressor, in.data(), &inSize, out.data(), &outSize, TDEFL_FINISH) != TDEFL_STATUS_DONE)
            outSize = 0;
        out.resize(outSize);
        return out;
    }

private:
    tdefl_compressor* m_compressor;
};

Bytes inflated(const Bytes& packed) {
    Bytes out(kPackedRoom);
    const std::size_t n = tinfl_decompress_mem_to_mem(out.data(), out.size(), packed.data(), packed.size(), 0);
    out.resize(n == TINFL_DECOMPRESS_MEM_TO_MEM_FAILED ? 0 : n);
    return out;
}

struct Tally {
    double bytes = 0;
    double encodeSeconds = 0;
    double decodeSeconds = 0;
    double tightDecodeSeconds = 0;  // with a decoder written as FrameTileCodec.cpp's is; 0 where there is none
    bool wrong = false;
};

// Decoders for the leading packings written as tightly as FrameTileCodec.cpp's unpackEightBit, for decode times that compare with
// today's: inflate into the planes, then each plane's rows undone in place, then the values written.
bool inflatePlanes(const Bytes& packed, Bytes& planes) {
    planes.resize(kTileBytes);
    return tinfl_decompress_mem_to_mem(planes.data(), planes.size(), packed.data(), packed.size(), 0) == kTileBytes;
}

void writeValues(const Bytes& planes, Channel* values) {
    for (int c = 0; c < kChannels; ++c)
        for (std::size_t px = 0; px < std::size_t(kSide) * kSide; ++px) {
            const std::uint8_t v = planes[std::size_t(c) * kSide * kSide + px];
            values[px * kChannels + std::size_t(c)] = Channel((unsigned(v) << kByteBits) | v);
        }
}

bool tightUnpackUp(const Bytes& packed, Channel* values) {
    Bytes planes;
    if (!inflatePlanes(packed, planes))
        return false;
    for (int c = 0; c < kChannels; ++c) {
        std::uint8_t* plane = planes.data() + std::size_t(c) * kSide * kSide;
        for (int i = kSide; i < kSide * kSide; ++i)  // the first row predicted from 0, so as it is
            plane[i] = std::uint8_t(plane[i] + plane[i - kSide]);
    }
    writeValues(planes, values);
    return true;
}

bool tightUnpackPaethGreen(const Bytes& packed, Channel* values) {
    Bytes planes;
    if (!inflatePlanes(packed, planes))
        return false;
    for (int c = 0; c < kChannels; ++c) {
        std::uint8_t* plane = planes.data() + std::size_t(c) * kSide * kSide;
        for (int y = 0; y < kSide; ++y)
            for (int x = 0; x < kSide; ++x) {
                const int i = y * kSide + x;
                const int left = x > 0 ? plane[i - 1] : 0;
                const int up = y > 0 ? plane[i - kSide] : 0;
                const int upLeft = x > 0 && y > 0 ? plane[i - kSide - 1] : 0;
                plane[i] = std::uint8_t(plane[i] + paeth(left, up, upLeft));
            }
    }
    const std::size_t plane = std::size_t(kSide) * kSide;
    for (std::size_t px = 0; px < plane; ++px) {
        const std::uint8_t green = planes[kGreen * plane + px];
        planes[px] = std::uint8_t(planes[px] + green);  // red, the first plane
        planes[kBlue * plane + px] = std::uint8_t(planes[kBlue * plane + px] + green);
    }
    writeValues(planes, values);
    return true;
}

using TightDecoder = bool (*)(const Bytes&, Channel*);

TightDecoder tightDecoderOf(const Packing& p) {
    if (p.layout != Layout::Planes)
        return nullptr;
    if (p.filter == Filter::Up && !p.greenSubtracted)
        return tightUnpackUp;
    if (p.filter == Filter::Paeth && p.greenSubtracted)
        return tightUnpackPaethGreen;
    return nullptr;
}

using Clock = std::chrono::steady_clock;

double secondsSince(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now() - start).count();
}

// UpOrPaethGreen's two ways, in the order of its byte.
std::array<Packing, 2> eitherWay(const Packing& p) {
    return {Packing{Layout::Planes, Filter::Up, false, p.level, p.strategy},
            Packing{Layout::Planes, Filter::Paeth, true, p.level, p.strategy}};
}

Bytes packTile(const Bytes& high, const Packing& p, Deflater& deflater);

Bytes packSmallerWay(const Bytes& high, const Packing& p, Deflater& deflater) {
    const std::array<Packing, 2> ways = eitherWay(p);
    Bytes best;
    for (std::size_t w = 0; w < ways.size(); ++w) {
        Bytes packed = packTile(high, ways[w], deflater);
        if (best.empty() || packed.size() + 1 < best.size()) {
            best = {std::uint8_t(w)};
            best.insert(best.end(), packed.begin(), packed.end());
        }
    }
    return best;
}

Bytes packTile(const Bytes& high, const Packing& p, Deflater& deflater) {
    if (p.filter == Filter::UpOrPaethGreen)
        return packSmallerWay(high, p, deflater);
    Bytes b = high;
    if (p.greenSubtracted)
        subtractGreen(b);
    return deflater.deflate(filtered(b, p), p.level, p.strategy);
}

// As a reader would: inflate, unfilter, give green back, and write the 16-bit values (v × 257) into the tile.
bool unpackTile(const Bytes& packed, const Packing& p, Tile& into) {
    if (p.filter == Filter::UpOrPaethGreen)
        return !packed.empty() && packed[0] < eitherWay(p).size() && unpackTile(Bytes(packed.begin() + 1, packed.end()), eitherWay(p)[packed[0]], into);
    Bytes b;
    if (!unfiltered(inflated(packed), p, b))
        return false;
    if (p.greenSubtracted)
        addGreen(b);
    for (std::size_t i = 0; i < kTileBytes; ++i)
        into.px[i] = Channel((unsigned(b[i]) << kByteBits) | b[i]);
    return true;
}

void measure(const Tile& tile, const Bytes& high, const Packing& p, Deflater& deflater, Tally& t) {
    const Clock::time_point encodeStart = Clock::now();
    const Bytes packed = packTile(high, p, deflater);
    t.encodeSeconds += secondsSince(encodeStart);
    t.bytes += double(packed.size());
    Tile back;
    const Clock::time_point decodeStart = Clock::now();
    const bool read = unpackTile(packed, p, back);
    t.decodeSeconds += secondsSince(decodeStart);
    if (packed.empty() || !read || back.px != tile.px)
        t.wrong = true;
    if (const TightDecoder tight = tightDecoderOf(p)) {
        Tile again;
        const Clock::time_point tightStart = Clock::now();
        const bool tightRead = tight(packed, again.px.data());
        t.tightDecodeSeconds += secondsSince(tightStart);
        if (!tightRead || again.px != tile.px)
            t.wrong = true;
    }
}

// A packer of the program's own, timed: this bench's own filters are written plainly, for any filter and order, so its times are
// for comparing packings with each other; these say what a packing as written in the program takes: a file's (EightBitPacker,
// from the left, level 6) and the store's (level 1), from the left as before and from above as now.
void measureBuilt(const Tile& tile, frame_codec::EightBitPacker& packer, frame_codec::Prediction prediction, Tally& t) {
    const Clock::time_point encodeStart = Clock::now();
    const Bytes packed = packer.pack(tile);
    t.encodeSeconds += secondsSince(encodeStart);
    t.bytes += double(packed.size());
    Tile back;
    const Clock::time_point decodeStart = Clock::now();
    const bool read = frame_codec::unpackEightBit(packed.data(), packed.size(), back, prediction);
    t.decodeSeconds += secondsSince(decodeStart);
    if (!read || back.px != tile.px)
        t.wrong = true;
}

std::vector<Packing> packings() {
    std::vector<Packing> out;
    for (const int level : kLevels)
        for (const int strategy : {int(MZ_DEFAULT_STRATEGY), int(MZ_FILTERED)}) {
            if (strategy == MZ_FILTERED && level != kTodaysFileLevel)
                continue;  // the filtered strategy only at the file's level: it moves sizes far less than the filter does
            for (const Layout layout : {Layout::Planes, Layout::Interleaved})
                for (int f = 0; f <= int(Filter::BestPerRow); ++f)
                    for (const bool green : {false, true})
                        out.push_back({layout, Filter(f), green, level, strategy});
        }
    // The choices among the leaders, at the file's level only: tried once the grid above had found them.
    for (const int strategy : {int(MZ_DEFAULT_STRATEGY), int(MZ_FILTERED)}) {
        for (const bool green : {false, true})
            out.push_back({Layout::Planes, Filter::BestPerPlane, green, kTodaysFileLevel, strategy});
        out.push_back({Layout::Planes, Filter::UpOrPaethGreen, false, kTodaysFileLevel, strategy});
    }
    return out;
}

// The packings that lead on the full-size clips (codecs-*.csv), with today's; and at the store's level 1, Sub (the store's today),
// Up and Paeth with green.
bool isFinalist(const Packing& p) {
    const bool storeLevel = p.level == kStoreLevel && p.layout == Layout::Planes && p.strategy == MZ_DEFAULT_STRATEGY;
    if (storeLevel)
        return (p.filter == Filter::Sub && !p.greenSubtracted) || (p.filter == Filter::Up && !p.greenSubtracted) ||
               (p.filter == Filter::Paeth && p.greenSubtracted);
    const bool fileLevel = p.level == kTodaysFileLevel;
    const bool planesPaethGreen = p.layout == Layout::Planes && p.filter == Filter::Paeth && p.greenSubtracted;
    const bool planesUp = p.layout == Layout::Planes && p.filter == Filter::Up && !p.greenSubtracted;
    const bool choosing = p.filter == Filter::BestPerPlane || p.filter == Filter::UpOrPaethGreen;
    return fileLevel && (planesPaethGreen || planesUp || choosing || (p.layout == Layout::Planes && p.filter == Filter::Sub &&
                                                          !p.greenSubtracted && p.strategy == MZ_DEFAULT_STRATEGY));
}

// A frame's picture as the layer holds it: on the canvas, scaled up if it is smaller.
QImage pictureOf(const QString& path) {
    const QImage read(path);
    const QSize canvas(kCanvasWidth, kCanvasHeight);
    return read.size() == canvas ? read.convertToFormat(QImage::Format_RGBA8888_Premultiplied) : pictureOnCanvas(read, canvas);
}

struct Options {
    int frameStep = kDefaultFrameStep;
    QString dumpFolder;
    bool finalists = false;
};

Options optionsFrom(int argc, char** argv) {
    Options o;
    if (argc > 2)
        o.frameStep = std::atoi(argv[2]);
    for (int i = 3; i < argc; ++i) {
        const QString a = QString::fromLocal8Bit(argv[i]);
        if (a == QStringLiteral("--dump") && i + 1 < argc)
            o.dumpFolder = QString::fromLocal8Bit(argv[++i]);
        else if (a == QStringLiteral("--finalists"))
            o.finalists = true;
    }
    return o;
}

bool isBaseline(const Packing& p) {
    return p.layout == Layout::Planes && p.filter == Filter::Sub && !p.greenSubtracted && p.level == kTodaysFileLevel &&
           p.strategy == MZ_DEFAULT_STRATEGY;
}

// The packings whose filtered bytes --dump writes, for other compressors: today's, and the likely best of each kind.
bool isDumped(const Packing& p) {
    if (p.level != kTodaysFileLevel || p.strategy != MZ_DEFAULT_STRATEGY)
        return false;
    return isBaseline(p) || (p.layout == Layout::Planes && p.filter == Filter::Paeth && p.greenSubtracted) ||
           (p.layout == Layout::Planes && p.filter == Filter::BestPerRow && p.greenSubtracted);
}

void dumpRecord(QFile& f, const Bytes& bytes) {
    const auto n = std::uint32_t(bytes.size());
    f.write(reinterpret_cast<const char*>(&n), sizeof n);
    f.write(reinterpret_cast<const char*>(bytes.data()), qint64(bytes.size()));
}

QStringList framesIn(const QString& folder, int step) {
    const QStringList all = QDir(folder).entryList({QStringLiteral("*.png"), QStringLiteral("*.jpg")}, QDir::Files, QDir::Name);
    QStringList out;
    for (int i = 0; i < all.size(); i += step)
        out << QDir(folder).filePath(all[i]);
    return out;
}

}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <folder of PNG frames> [<every nth frame> [--dump <folder>] [--scale <percent>] [--finalists]]\n",
                     argv[0]);
        return 2;
    }
    const Options o = optionsFrom(argc, argv);
    const QString dumpFolder = o.dumpFolder;
    const QStringList frames = framesIn(QString::fromLocal8Bit(argv[1]), o.frameStep);
    std::vector<Packing> all = packings();
    if (o.finalists)
        std::erase_if(all, [](const Packing& p) { return !isFinalist(p); });
    std::vector<Tally> tallies(all.size());
    std::vector<std::unique_ptr<QFile>> dumps(all.size());
    for (std::size_t i = 0; i < all.size(); ++i)
        if (!dumpFolder.isEmpty() && isDumped(all[i])) {
            QString name = QString::fromStdString(nameOf(all[i])).replace(QLatin1Char(' '), QLatin1Char('_'));
            dumps[i] = std::make_unique<QFile>(QDir(dumpFolder).filePath(name + QStringLiteral(".tiles")));
            dumps[i]->open(QIODevice::WriteOnly);
        }
    Deflater deflater;
    using frame_codec::Prediction;
    frame_codec::EightBitPacker today(kTodaysFileLevel);
    frame_codec::EightBitPacker storeBefore(kStoreLevel, Prediction::Left);
    frame_codec::EightBitPacker storeNow(kStoreLevel, Prediction::Above);
    Tally todays, before, now;
    long tiles = 0;
    for (const QString& path : frames) {
        TiledImage layer(QSize(kCanvasWidth, kCanvasHeight));
        layer.writeImage(pictureOf(path), QPoint(0, 0));
        for (const auto& [coord, tile] : layer.tiles()) {
            if (!tile || !frame_codec::isEightBit(*tile))
                continue;
            ++tiles;
            measureBuilt(*tile, today, Prediction::Left, todays);
            measureBuilt(*tile, storeBefore, Prediction::Left, before);
            measureBuilt(*tile, storeNow, Prediction::Above, now);
            const Bytes high = highBytesOf(*tile);
            for (std::size_t i = 0; i < all.size(); ++i) {
                measure(*tile, high, all[i], deflater, tallies[i]);
                if (dumps[i]) {
                    Bytes b = high;
                    if (all[i].greenSubtracted)
                        subtractGreen(b);
                    dumpRecord(*dumps[i], filtered(b, all[i]));
                }
            }
        }
    }
    double baseline = 0;
    for (std::size_t i = 0; i < all.size(); ++i)
        if (isBaseline(all[i]))
            baseline = tallies[i].bytes;
    const double frameCount = double(frames.size());
    const double tileCount = double(tiles);
    std::printf("%s: %lld frames, %ld 8-bit tiles; today's packer %.3f MB a frame (the baseline row %s it), encode %.1f us, "
                "decode %.1f us a tile\n",
                argv[1], static_cast<long long>(frames.size()), tiles, todays.bytes / frameCount / kBytesPerMB,
                todays.bytes == baseline ? "matches" : "DOES NOT match", todays.encodeSeconds / tileCount * kMicrosecondsPerSecond,
                todays.decodeSeconds / tileCount * kMicrosecondsPerSecond);
    for (const auto& [name, t] : {std::pair<const char*, const Tally&>{"the store from the left (level 1, before)", before},
                                  std::pair<const char*, const Tally&>{"the store from above (level 1, now)", now}})
        std::printf("%s: %.3f MB a frame (%+.1f %% against the store before), encode %.1f us, decode %.1f us a tile, %s\n", name,
                    t.bytes / frameCount / kBytesPerMB, (t.bytes / before.bytes - 1) * kPercent,
                    t.encodeSeconds / tileCount * kMicrosecondsPerSecond, t.decodeSeconds / tileCount * kMicrosecondsPerSecond,
                    t.wrong ? "WRONG" : "ok");
    std::printf("packing,MB a frame,vs today %%,encode us a tile,decode us a tile,tight decode us a tile,round trip\n");
    for (std::size_t i = 0; i < all.size(); ++i) {
        const Tally& t = tallies[i];
        std::printf("%s,%.3f,%+.1f,%.1f,%.1f,%.1f,%s\n", nameOf(all[i]).c_str(), t.bytes / frameCount / kBytesPerMB,
                    (t.bytes / baseline - 1) * kPercent, t.encodeSeconds / tileCount * kMicrosecondsPerSecond,
                    t.decodeSeconds / tileCount * kMicrosecondsPerSecond, t.tightDecodeSeconds / tileCount * kMicrosecondsPerSecond,
                    t.wrong ? "WRONG" : "ok");
    }
    return 0;
}
