#include "core/io/DoodleFormat.h"

#include "core/animation/AnimationOps.h"
#include "core/animation/Composites.h"
#include "core/animation/FrameStore.h"
#include "core/animation/FrameTileCodec.h"
#include "core/io/ModelledTileCodec.h"
#include "core/io/SplitTileCodec.h"
#include "core/io/ByteIO.h"
#include "core/io/Inflate.h"
#include "core/io/FilePath.h"
#include "core/io/FileSwap.h"
#include "core/io/ReplacingFile.h"
#include "core/raster/TileSum.h"
#include "core/timelapse/TimelapseFile.h"
#include "core/util/BuildInfo.h"
#include "core/util/ParallelFor.h"

#include <QBuffer>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>

#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES  // its zlib names are macros (crc32, …), which would rename io::crc32
#include <miniz.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace doodlebold {

namespace {

using io::ByteOrder;
using io::ByteReader;
using io::ByteWriter;

constexpr std::array<std::uint8_t, 8> kMagic = {0x89, 'D', 'O', 'O', 'D', 'L', 'E', 0x1A};

bool isOurMagic(const char* p) {
    return std::memcmp(p, kMagic.data(), kMagic.size()) == 0;
}
constexpr std::size_t kHeaderSize = 12;  // magic + version
constexpr std::size_t kMaxManifest = 64u << 20;
constexpr std::uint64_t kMaxChunk = 3u << 30;  // a layer of the largest canvas, uncompressed, is 2 GiB
constexpr int kMaxDepth = LayerStack::kMaxFolderLevels;
constexpr int kMaxLayers = file_limits::kMaxLayers;
constexpr int kMaxFrames = file_limits::kMaxFrames;
constexpr int kLargestEverCanvasSide = 20000;

constexpr char kManifestChunk[] = "MNFT";
constexpr char kLayerChunk[] = "LAYR";
constexpr char kSelectionChunk[] = "SELM";
constexpr char kMaskChunk[] = "LMSK";  // a layer mask, right after its layer's LAYR chunk; folders' masks follow all LAYR
                                       // chunks, in list order
constexpr char kSoundChunk[] = "SOND";  // a sound clip's file: its id, then the bytes
constexpr char kPatternChunk[] = "PTRN";  // a Pattern Overlay's picture (PackedPattern), after the manifest
constexpr char kEndChunk[] = "END ";
// Only in recovery copies (DoodleFormat::writeRecoveryCopy): in place of a frame's pixel chunks, where they are in a saved file the
// manifest lists ("referencedFiles"): its index there, the range, whether the frame has a drawing, and the chunks' CRCs.
constexpr char kFrameRefChunk[] = "FREF";

// A tile blob is one codec byte and a qCompress stream of the values; or, for EightBitPlanes, the codec byte and a raw deflate
// stream; or, for Split and Modelled, the codec byte and what split_codec::pack or modelled_codec::pack makes.
enum class Codec : std::uint8_t {
    Raw = 0,             // the values as little-endian 16-bit words
    PlanesDelta = 1,     // per channel: horizontal difference within the row, then low bytes, then high bytes
    EightBitPlanes = 2,  // a tile of 8-bit values (v × 257), as frame_codec packs it: its high bytes per channel, as differences
                         // from the left; written only in animations (kEightBitVersion)
    SameAs = 3,          // the same pixels as a tile written earlier in the file: that blob's place (u64, from the file's start)
                         // and length (u32), never itself a SameAs; written only in animations (kSharedTilesVersion)
    Split = 4,  // a layer tile packed after saying what it holds (SplitTileCodec.h); in files of kSplitTilesVersion
    Modelled = 5,  // a layer tile packed with a model of its pixels (ModelledTileCodec.h); in files of kModelledTilesVersion
};
constexpr qsizetype kSameAsBytes = 1 + 8 + 4;  // a SameAs blob: its codec byte, the place and the length

// Where a reading's SameAs tiles come from (Codec::SameAs): the tiles it has decoded, by where their blobs are in the file, and
// how to read a blob it hasn't (a frame read on demand points into other frames' chunks). Every SameAs is untrusted: its target
// must lie inside the file and end before it, be a blob of the tile's own pixels, and decode in exactly the length given.
struct TileSource {
    bool allowed = false;  // the file's version has SameAs (kSharedTilesVersion)
    bool offCanvasMasks = false;  // its layer masks may hold tiles past the canvas (kOffCanvasMaskVersion)
    bool splitTiles = false;  // its layer tiles may be Codec::Split (kSplitTilesVersion)
    bool modelledTiles = false;  // and Codec::Modelled (kModelledTilesVersion)
    qint64 base = 0;       // where in the file the device being read starts (a frame read on demand reads only its own range)
    qint64 fileSize = 0;
    std::map<qint64, std::pair<std::uint32_t, TilePtr>> decoded;  // a blob's place → its length and tile (null: transparent)
    std::function<std::optional<QByteArray>(qint64 at, qint64 length)> fetch;  // none: only blobs decoded here can be pointed at
};

// The versions this build reads: every one a release or a dev build has written, and no other. A new version is added here, and to
// tilesOf if its tiles or masks may be something new.
struct KnownVersion {
    std::uint32_t number;
    bool framesCopied;  // its frames' chunks are the ones this build writes, so a save may copy them (FrameCopier)
};
constexpr auto kKnownVersions = std::to_array<KnownVersion>({
    {DoodleFormat::kVersion, false},  // a still picture: no frames
    {DoodleFormat::kOneTrackVersion, false},
    {DoodleFormat::kFramesTracksVersion, false},
    {DoodleFormat::kAnimationVersion, true},
    {DoodleFormat::kTrackSharedVersion, false},
    {DoodleFormat::kEightBitVersion, true},
    {DoodleFormat::kSharedTilesVersion, true},
    {DoodleFormat::kOffCanvasMaskVersion, true},
    {DoodleFormat::kSplitTilesVersion, true},
    {DoodleFormat::kModelledTilesVersion, true},
    {DoodleFormat::kCompositesVersion, true},
    {DoodleFormat::kStylesVersion, true},
});

// Null: no build has written it.
const KnownVersion* knownVersion(std::uint32_t version) {
    for (const KnownVersion& known : kKnownVersions)
        if (known.number == version)
            return &known;
    return nullptr;
}

// What the tiles and masks of a file of `version` may be: each kind from the version that brought it on.
TileSource tilesOf(std::uint32_t version) {
    TileSource tiles;
    tiles.allowed = version >= DoodleFormat::kSharedTilesVersion;
    tiles.offCanvasMasks = version >= DoodleFormat::kOffCanvasMaskVersion;
    tiles.splitTiles = version >= DoodleFormat::kSplitTilesVersion;
    tiles.modelledTiles = version >= DoodleFormat::kModelledTilesVersion;
    return tiles;
}

// miniz's level for EightBitPlanes in a file: written once and kept, so the level that packs smallest for its time. On 1080p video
// frames level 6 packs 1 to 11 % smaller than level 1 at several times the time (frames-off-memory research); the store packs at 1.
constexpr int kFileEightBitLevel = 6;
// Bytes a tile's blob must be the smaller in EightBitPlanes than in today's codecs for that one to be taken: so a picture's tiles
// (a 1080p video's save some 1.3 to 5 KB each) take it and the file is kEightBitVersion, while an animation whose only 8-bit
// tiles are flat fills (a background, a bucket's colour), which today's codecs pack to a few hundred bytes, stays version 22,
// which 0.1.4 opens.
constexpr qsizetype kLeastEightBitSaving = 1024;
// Where the header's version is: after the magic.
constexpr qint64 kVersionOffset = 8;
// A chunk's type and length (4 + 8 bytes) before its payload, and its CRC-32 (4 bytes) after (writeChunk).
constexpr qint64 kChunkHeadBytes = 12;
constexpr qint64 kChunkCrcBytes = 4;
// Bytes a repeated tile's blob must be longer than a SameAs for the SameAs to be written: the 8-bit codec's floor, for its reason.
// A flat fill's tiles (a background, a bucket's colour) pack to a few hundred bytes and are written whole, so an animation whose
// only repeats are fills keeps the version it had; repeated drawing and pictures, a few KB a tile, are shared.
constexpr qsizetype kLeastSharedSaving = kLeastEightBitSaving;
// The longest a tile's blob can be: its values raw (Codec::Raw, sizeof(Tile)), or zlib's stream of them, which grows by under
// 0.1 % and a few bytes on what it can't shrink. A SameAs pointing at a longer target is refused without reading it.
constexpr qint64 kLongestBlob = 2 * qint64(sizeof(Tile));

FileError corrupt(const QString& detail) {
    return {FileError::Kind::Corrupt, detail};
}
FileError truncated(const QString& detail = {}) {
    return {FileError::Kind::Truncated, detail};
}

// A writing whose blob didn't unpack to the tile it was made from: nothing is written in its place, so a save keeps the file it
// would have replaced (saveSafely) and the painter is told.
FileError notReadBack() {
    return {FileError::Kind::CannotWrite, QStringLiteral("(a tile didn't read back as it was packed; the file was not written)")};
}

// The codecs writings may pack layer tiles with (DoodleFormat::setTileCodecsWritten).
std::atomic<DoodleFormat::TileCodecs>& tileCodecsWritten() {
    static std::atomic<DoodleFormat::TileCodecs> written{DoodleFormat::TileCodecs::Modelled};
    return written;
}

std::uint32_t chunkCrc(const char type[4], const QByteArray& payload) {
    const std::uint32_t c = io::crc32(0, reinterpret_cast<const std::uint8_t*>(type), 4);
    return io::crc32(c, reinterpret_cast<const std::uint8_t*>(payload.constData()), static_cast<std::size_t>(payload.size()));
}

constexpr int kTileValues = Tile::kSize * Tile::kSize;

QByteArray encodeRaw(const std::uint16_t* v, int channels) {
    QByteArray out(kTileValues * channels * 2, Qt::Uninitialized);
    for (int i = 0; i < kTileValues * channels; ++i) {
        out[2 * i] = static_cast<char>(v[i] & 0xFF);
        out[2 * i + 1] = static_cast<char>(v[i] >> 8);
    }
    return out;
}

QByteArray encodePlanesDelta(const std::uint16_t* v, int channels) {
    QByteArray out(kTileValues * channels * 2, Qt::Uninitialized);
    char* lo = out.data();
    for (int c = 0; c < channels; ++c) {
        char* hi = lo + kTileValues;
        for (int i = 0; i < kTileValues; ++i) {
            const std::uint16_t left = (i % Tile::kSize) ? v[(i - 1) * channels + c] : 0;
            const std::uint16_t d = static_cast<std::uint16_t>(v[i * channels + c] - left);
            lo[i] = static_cast<char>(d & 0xFF);
            hi[i] = static_cast<char>(d >> 8);
        }
        lo += 2 * kTileValues;
    }
    return out;
}

QByteArray encodeValues(const std::uint16_t* v, int channels) {
    // Pictures drawn with the brushes have noisy low bits and favour the planes; pictures imported from 8-bit files have
    // regular words that zlib finds as they are. Both are tried, the smaller one is kept.
    QByteArray best;
    char codec = static_cast<char>(Codec::Raw);
    best = qCompress(encodeRaw(v, channels));
    const QByteArray planes = qCompress(encodePlanesDelta(v, channels));
    if (planes.size() < best.size()) {
        best = planes;
        codec = static_cast<char>(Codec::PlanesDelta);
    }
    best.prepend(codec);
    return best;
}

// `splitAllowed`: the file is of kSplitTilesVersion or later, so a layer tile may be Codec::Split; `modelledAllowed`: of
// kModelledTilesVersion, so it may be Codec::Modelled. In any other file either is damage.
bool decodeValues(const std::uint8_t* blob, std::size_t size, int channels, std::uint16_t* v, bool splitAllowed = false,
                  bool modelledAllowed = false) {
    const std::size_t bytes = static_cast<std::size_t>(kTileValues) * static_cast<std::size_t>(channels) * 2;
    if (size >= 1 && static_cast<Codec>(blob[0]) == Codec::EightBitPlanes)
        return channels == 4 && frame_codec::unpackEightBit(blob + 1, size - 1, v);
    if (size >= 1 && static_cast<Codec>(blob[0]) == Codec::Split)
        return channels == 4 && splitAllowed && split_codec::unpack(blob + 1, size - 1, v);
    if (size >= 1 && static_cast<Codec>(blob[0]) == Codec::Modelled)
        return channels == 4 && modelledAllowed && modelled_codec::unpack(blob + 1, size - 1, v);
    constexpr std::size_t kPrefix = 4;  // qCompress's unpacked size, big-endian, before its zlib stream
    if (size < 1 + kPrefix)
        return false;
    const std::uint8_t* z = blob + 1;
    const std::uint32_t claimed = (std::uint32_t(z[0]) << 24) | (std::uint32_t(z[1]) << 16) | (std::uint32_t(z[2]) << 8) | z[3];
    if (claimed != bytes)
        return false;
    // Inflated (miniz) into a buffer of exactly what the blob must unpack to, and refused unless the stream ends there: qUncompress
    // takes the size claimed as a hint and inflates whatever the stream holds (a 100 KB stream to 100 MB, tried), so a damaged file
    // could take the memory. As Split's blobs are read (SplitTileCodec.cpp). Sized once per thread that decodes, kept for its tiles.
    thread_local std::vector<std::uint8_t> inflated;
    inflated.resize(bytes);
    auto got = mz_ulong(bytes);
    if (mz_uncompress(inflated.data(), &got, z + kPrefix, mz_ulong(size - 1 - kPrefix)) != MZ_OK || got != bytes)
        return false;
    const std::uint8_t* d = inflated.data();
    switch (static_cast<Codec>(blob[0])) {
    case Codec::Raw:
        for (int i = 0; i < kTileValues * channels; ++i)
            v[i] = static_cast<std::uint16_t>(d[2 * i] | (d[2 * i + 1] << 8));
        return true;
    case Codec::PlanesDelta:
        for (int c = 0; c < channels; ++c) {
            const std::uint8_t* lo = d + static_cast<std::size_t>(c) * 2 * kTileValues;
            const std::uint8_t* hi = lo + kTileValues;
            std::uint16_t left = 0;
            for (int i = 0; i < kTileValues; ++i) {
                if (i % Tile::kSize == 0)
                    left = 0;
                left = static_cast<std::uint16_t>(left + (lo[i] | (hi[i] << 8)));
                v[i * channels + c] = left;
            }
        }
        return true;
    case Codec::EightBitPlanes:  // read above, without qUncompress
    case Codec::Split:
    case Codec::Modelled:
    case Codec::SameAs:  // resolved by the reader, never decoded as values
        break;
    }
    return false;
}

bool isAllZero(const Tile& t) {
    return std::ranges::all_of(t.px, [](Channel c) { return c == 0; });
}

bool writeAll(QIODevice& device, const char* data, qint64 size) {
    return device.write(data, size) == size;
}

bool writeChunk(QIODevice& device, const char type[4], const QByteArray& payload) {
    ByteWriter head(ByteOrder::Little);
    head.bytes(type, 4);
    head.u64(static_cast<std::uint64_t>(payload.size()));
    ByteWriter tail(ByteOrder::Little);
    tail.u32(chunkCrc(type, payload));
    return writeAll(device, head.data().constData(), head.data().size()) && writeAll(device, payload.constData(), payload.size()) &&
           writeAll(device, tail.data().constData(), tail.data().size());
}

struct TileEntry {
    int tx, ty;
    const Tile* tile;
};

QJsonObject styleToJson(const TextStyle& s) {
    return {{"font", s.font}, {"size", s.sizePx}, {"bold", s.bold}, {"italic", s.italic}, {"colour", s.colour.name()}};
}

QJsonObject textToJson(const TextContent& t) {
    QJsonArray runs;
    for (const TextRun& r : t.runs) {
        QJsonObject o = styleToJson(r.style);
        o[QLatin1String("text")] = r.text;
        runs.append(o);
    }
    return {{"x", t.origin.x()},
            {"y", t.origin.y()},
            {"vertical", t.vertical},
            {"fitToPixelGrid", t.fitToPixelGrid},
            {"empty", styleToJson(t.emptyStyle)},
            {"runs", runs}};
}

std::optional<TextStyle> styleFromJson(const QJsonObject& o) {
    TextStyle s;
    const QColor colour(o.value(QLatin1String("colour")).toString());
    if (!o.value(QLatin1String("font")).isString() || !o.value(QLatin1String("size")).isDouble() || !colour.isValid())
        return std::nullopt;
    s.font = o.value(QLatin1String("font")).toString();
    s.sizePx = o.value(QLatin1String("size")).toDouble();
    s.bold = o.value(QLatin1String("bold")).toBool();
    s.italic = o.value(QLatin1String("italic")).toBool();
    s.colour = colour;
    if (!(s.sizePx > 0.0 && s.sizePx <= kMostTextSizePx))
        return std::nullopt;
    return s;
}

std::optional<TextContent> textFromJson(const QJsonValue& v) {
    if (!v.isObject())
        return std::nullopt;
    const QJsonObject o = v.toObject();
    TextContent t;
    if (!o.value(QLatin1String("x")).isDouble() || !o.value(QLatin1String("y")).isDouble() || !o.value(QLatin1String("runs")).isArray())
        return std::nullopt;
    t.origin = QPointF(o.value(QLatin1String("x")).toDouble(), o.value(QLatin1String("y")).toDouble());
    t.vertical = o.value(QLatin1String("vertical")).toBool();
    t.fitToPixelGrid = o.value(QLatin1String("fitToPixelGrid")).toBool();
    const auto empty = styleFromJson(o.value(QLatin1String("empty")).toObject());
    if (!empty)
        return std::nullopt;
    t.emptyStyle = *empty;
    int at = 0;
    for (const auto& rv : o.value(QLatin1String("runs")).toArray()) {
        const auto style = styleFromJson(rv.toObject());
        if (!style || !rv.toObject().value(QLatin1String("text")).isString())
            return std::nullopt;
        const QString text = rv.toObject().value(QLatin1String("text")).toString();
        t.insert(at, text, *style);
        at += int(text.size());
    }
    t.emptyStyle = *empty;
    return t;
}

// Every setting of the styles, under its name. The reader and the writer both go through here, so neither can miss one: `s` is what
// is written, or what is read into. `visit.style(name, title, on, fields)` for each style, `fields` then naming its settings.
template <typename Styles, typename Visit> void visitStyles(Styles& s, const Visit& visit) {
    using L = LayerStyles;
    const auto paint = [](auto& f, auto& p) {
        f.mode("mode", p.mode);
        f.colour("color", p.colour);
        f.integer("opacity", p.opacity, 0, L::kMostPercent);
    };
    const auto light = [](auto& f, auto& l) {
        f.boolean("globalLight", l.global);
        f.integer("angle", l.angle, -L::kMostAngle, L::kMostAngle);
    };
    const auto shadow = [&](auto& f, auto& style) {
        paint(f, style.paint);
        light(f, style.light);
        f.integer("distance", style.distance, 0, L::kMostDistance);
        f.integer("spread", style.spread, 0, L::kMostPercent);
        f.integer("size", style.size, 0, L::kMostSize);
    };
    const auto glow = [&](auto& f, auto& style) {
        paint(f, style.paint);
        f.integer("spread", style.spread, 0, L::kMostPercent);
        f.integer("size", style.size, 0, L::kMostSize);
    };
    visit("dropShadow", QT_TRANSLATE_NOOP("DoodleFormat", "Drop Shadow"), s.dropShadow, shadow);
    visit("outerGlow", QT_TRANSLATE_NOOP("DoodleFormat", "Outer Glow"), s.outerGlow, glow);
    visit("innerGlow", QT_TRANSLATE_NOOP("DoodleFormat", "Inner Glow"), s.innerGlow, [&](auto& f, auto& style) {
        glow(f, style);
        f.choice("source", style.source, {"edge", "center"});
    });
    visit("innerShadow", QT_TRANSLATE_NOOP("DoodleFormat", "Inner Shadow"), s.innerShadow, shadow);
    visit("stroke", QT_TRANSLATE_NOOP("DoodleFormat", "Stroke"), s.stroke, [&](auto& f, auto& style) {
        paint(f, style.paint);
        f.integer("size", style.size, L::kLeastStroke, L::kMostStroke);
        f.choice("position", style.position, {"outside", "inside", "center"});
    });
    visit("pattern", QT_TRANSLATE_NOOP("DoodleFormat", "Pattern Overlay"), s.pattern, [&](auto& f, auto& style) {
        f.mode("mode", style.mode);
        f.integer("opacity", style.opacity, 0, L::kMostPercent);
        f.integer("scale", style.scale, L::kLeastPatternScale, L::kMostPatternScale);
        f.offset(style.offset);
        f.picture(style.picture);
    });
    visit("bevel", QT_TRANSLATE_NOOP("DoodleFormat", "Bevel & Emboss"), s.bevel, [&](auto& f, auto& style) {
        f.choice("style", style.style, {"outer", "inner", "emboss", "pillowEmboss", "strokeEmboss"});
        f.choice("technique", style.technique, {"smooth", "chiselHard", "chiselSoft"});
        f.integer("depth", style.depth, L::kLeastDepth, L::kMostDepth);
        f.boolean("down", style.down);
        f.integer("size", style.size, 0, L::kMostSize);
        f.integer("soften", style.soften, 0, L::kMostSoften);
        light(f, style.light);
        f.integer("altitude", style.altitude, 0, L::kMostAltitude);
        f.inside("highlight", style.highlight, paint);
        f.inside("shade", style.shade, paint);
    });
}

// visitStyles' fields written into a style's object.
struct StyleFieldWriter {
    QJsonObject o;

    void integer(const char* key, int v, int, int) { o[QLatin1String(key)] = v; }
    void boolean(const char* key, bool v) { o[QLatin1String(key)] = v; }
    void mode(const char* key, BlendMode v) { o[QLatin1String(key)] = QLatin1String(blendModeInfo(v).key); }
    void colour(const char* key, QRgb v) { o[QLatin1String(key)] = QColor(v).name(QColor::HexRgb); }
    template <typename E> void choice(const char* key, E v, std::initializer_list<const char*> names) {
        o[QLatin1String(key)] = QLatin1String(*(names.begin() + static_cast<std::ptrdiff_t>(v)));
    }
    void offset(const QPoint& v) {
        o[QLatin1String("offsetX")] = v.x();
        o[QLatin1String("offsetY")] = v.y();
    }
    void picture(const std::shared_ptr<const PatternPicture>& v) {
        if (!v)
            return;
        o[QLatin1String("pattern")] = QString::fromLatin1(v->id);
        o[QLatin1String("name")] = v->name;
    }
    template <typename Paint, typename Fields> void inside(const char* key, const Paint& v, const Fields& fields) {
        StyleFieldWriter own;
        fields(own, v);
        o[QLatin1String(key)] = own.o;
    }
};

QJsonObject stylesToJson(const LayerStyles& s) {
    QJsonObject out;
    visitStyles(s, [&](const char* key, const char*, const auto& style, const auto& fields) {
        StyleFieldWriter w;
        w.boolean("on", style.on);
        fields(w, style);
        out[QLatin1String(key)] = w.o;
    });
    return out;
}

QJsonObject nodeToJson(const LayerNode& n) {
    const LayerProps& p = n.props;
    QJsonObject o;
    o[QLatin1String("id")] = static_cast<qint64>(p.id.value());
    o[QLatin1String("kind")] = p.kind == LayerKind::Folder ? QLatin1String("folder")
                               : p.kind == LayerKind::Text ? QLatin1String("text")
                                                           : QLatin1String("raster");
    if (n.text)
        o[QLatin1String("text")] = textToJson(*n.text);
    o[QLatin1String("name")] = p.name;
    o[QLatin1String("mode")] = QLatin1String(blendModeInfo(p.mode).key);
    o[QLatin1String("opacity")] = p.opacity;
    o[QLatin1String("visible")] = p.visible;
    o[QLatin1String("clipping")] = p.clipping;
    o[QLatin1String("preserveOpacity")] = p.preserveOpacity;
    o[QLatin1String("locked")] = p.locked;
    o[QLatin1String("expanded")] = p.expanded;
    if (n.mask) {
        QJsonObject mask;
        mask[QLatin1String("enabled")] = p.maskEnabled;
        mask[QLatin1String("linked")] = p.maskLinked;
        o[QLatin1String("mask")] = mask;
    }
    if (p.paper != LayerPaper{}) {  // the numbers stay with the layer even with no texture chosen
        QJsonObject paper;
        paper[QLatin1String("texture")] = p.paper.texture;
        paper[QLatin1String("intensity")] = p.paper.intensity;
        paper[QLatin1String("scale")] = p.paper.scale;
        o[QLatin1String("paper")] = paper;
    }
    if (p.styles)
        o[QLatin1String("styles")] = stylesToJson(*p.styles);
    if (n.isFolder()) {
        QJsonArray kids;
        for (const LayerNode& c : n.children)
            kids.append(nodeToJson(c));
        o[QLatin1String("children")] = kids;
    }
    return o;
}

void collectRastersPreorder(const LayerNode& n, std::vector<const LayerNode*>& out) {
    for (const LayerNode& c : n.children) {
        if (c.isFolder())
            collectRastersPreorder(c, out);
        else
            out.push_back(&c);
    }
}

int nodesIn(const std::vector<LayerNode>& nodes) {
    int count = 0;
    for (const LayerNode& n : nodes)
        count += 1 + nodesIn(n.children);
    return count;
}

// The layers and folders the reader counts against kMaxLayers (TreeBuilder): the canvas's and every frame's.
int layersIn(const DocumentContent& content) {
    int count = nodesIn(content.state.layers.root().children);
    for (const animation_ops::FramePlace& place : animation_ops::everyFrame(content.state.animation))
        count += place.frame().layers ? place.frame().layers->nodeCount() : 0;
    return count;
}

std::vector<const LayerNode*> maskedFolders(const LayerNode& n) {
    std::vector<const LayerNode*> out;
    const auto walk = [&](auto&& self, const LayerNode& folder) -> void {
        for (const LayerNode& c : folder.children)
            if (c.isFolder()) {
                if (c.mask)
                    out.push_back(&c);
                self(self, c);
            }
    };
    walk(walk, n);
    return out;
}

// How a writing packs its tiles, and what it has used: the codecs its version must allow, and whether a blob failed to read back.
struct TilePacking {
    bool eightBitAllowed = false;  // EightBitPlanes (an animation's, kEightBitVersion)
    bool splitAllowed = false;  // Split (kSplitTilesVersion), where the header can be written over at the end
    bool modelledAllowed = false;  // Modelled (kModelledTilesVersion), likewise; with Split and Raw where they pack smaller
    // Each blob unpacked and compared with its tile as it is made (readsBackAs): for writings nothing reads back after (exports,
    // pipes). A save reads its whole file back and compares it (saveSafely), with the same decoder, so it skips this: on the
    // artist's 74 MB file this check was 8 % of a save's time on one core, and caught nothing the read-back doesn't.
    bool checkTiles = true;
    std::atomic<bool> usedEightBit{false};
    std::atomic<bool> usedSplit{false};
    std::atomic<bool> usedModelled{false};
    std::atomic<bool> mismatch{false};  // a blob that didn't unpack to the values it was made from: the writing fails
};

// Whether `blob` unpacks to exactly the `channels` × 64 × 64 values `v`: every blob is checked so as it is made, so a file is never
// written (and never replaces the one it saves over) with a tile that would read back otherwise. On one core this costs a tile's
// unpacking, a fraction of its packing (lossless-codec research, phase 2).
bool readsBackAs(const QByteArray& blob, int channels, const std::uint16_t* v) {
    thread_local std::array<std::uint16_t, Tile::kValues> back;
    const std::size_t values = static_cast<std::size_t>(kTileValues) * static_cast<std::size_t>(channels);
    return decodeValues(reinterpret_cast<const std::uint8_t*>(blob.constData()), std::size_t(blob.size()), channels, back.data(), true,
                        true) &&
           std::memcmp(back.data(), v, values * sizeof(std::uint16_t)) == 0;
}

QByteArray rawBlob(const std::uint16_t* v) {
    QByteArray blob = qCompress(encodeRaw(v, 4));
    blob.prepend(static_cast<char>(Codec::Raw));
    return blob;
}

// A tile's blob where Split is allowed: Split, or Raw where Raw packs smaller (a noisy tile Split's plan can say nothing of).
// PlanesDelta isn't tried: where Split's plan finds nothing to say its planes are PlanesDelta's but for their order and the clear
// pixels left out, and on the research corpus PlanesDelta was smaller on 12 % of tiles by 0.1 % of all bytes; trying it would be a
// third deflate, 1.42 × today's saving time against the 1.25 × allowed (lossless-codec research, phase 2).
QByteArray splitOrRawBlob(const Tile& tile) {
    QByteArray split = split_codec::pack(tile.px.data());
    split.prepend(static_cast<char>(Codec::Split));
    QByteArray raw = rawBlob(tile.px.data());
    return raw.size() < split.size() ? raw : split;
}

// A tile's blob where Modelled is allowed: Modelled or Split, whichever packs smaller; Raw where neither beats the tile's words
// (noise neither can predict), so no blob is ever longer than kLongestBlob. Split wins on smooth paint and fills, whose long
// repeats deflate finds (soft strokes over transparency, flat-filled layers). Measured on the research corpus (phase 4, 30,263
// tiles): Modelled alone 86.2 % of Split's bytes at 1.14 × its packing time; with Split tried where a pixel is clear, 86.0 %;
// with Split tried always (this), 85.5 % at 1.61 ×; with Split and Raw both tried always, 85.1 % at 2.15 ×, past the 2 × allowed.
QByteArray modelledBlob(const Tile& tile) {
    QByteArray modelled = modelled_codec::pack(tile.px.data());
    modelled.prepend(static_cast<char>(Codec::Modelled));
    QByteArray split = split_codec::pack(tile.px.data());
    split.prepend(static_cast<char>(Codec::Split));
    QByteArray& smaller = split.size() < modelled.size() ? split : modelled;
    return smaller.size() > qsizetype(sizeof(Tile::px)) ? rawBlob(tile.px.data()) : std::move(smaller);
}

// A tile's blob: Modelled, Split or Raw where Modelled is allowed; Split or Raw where Split is; otherwise the smaller of the two codecs every version has, or EightBitPlanes
// for an 8-bit tile where that codec is allowed (an animation) and saves kLeastEightBitSaving. What it used and whether it read
// back are noted in `packing`.
QByteArray tileBlob(const Tile& tile, TilePacking& packing) {
    QByteArray blob;
    if (packing.modelledAllowed) {
        blob = modelledBlob(tile);
    } else if (packing.splitAllowed) {
        blob = splitOrRawBlob(tile);
    } else {
        blob = encodeValues(tile.px.data(), 4);
        if (packing.eightBitAllowed && frame_codec::isEightBit(tile)) {
            thread_local frame_codec::EightBitPacker packer(kFileEightBitLevel);  // miniz's compressor, made once a thread
            const std::vector<std::uint8_t>& packed = packer.pack(tile);
            const qsizetype eightBitSize = 1 + qsizetype(packed.size());  // with its codec byte
            if (!packed.empty() && blob.size() - eightBitSize >= kLeastEightBitSaving) {
                blob = QByteArray(1, static_cast<char>(Codec::EightBitPlanes));
                blob.append(reinterpret_cast<const char*>(packed.data()), qsizetype(packed.size()));
            }
        }
    }
    if (static_cast<Codec>(blob[0]) == Codec::EightBitPlanes)
        packing.usedEightBit = true;
    if (static_cast<Codec>(blob[0]) == Codec::Split)
        packing.usedSplit = true;
    if (static_cast<Codec>(blob[0]) == Codec::Modelled)
        packing.usedModelled = true;
    if (packing.checkTiles && !readsBackAs(blob, 4, tile.px.data()))
        packing.mismatch = true;
    return blob;
}

// The tiles a file has written so far, by their pixels' sum: where each blob is (from the file's start) and how long it is, for a
// tile with the same pixels to point at (Codec::SameAs). Only blobs of the tiles' own pixels are listed, never a SameAs.
struct WrittenTiles {
    struct Blob {
        qint64 at = 0;
        std::uint32_t length = 0;
    };
    std::unordered_map<TileSum, Blob, TileSumHash> bySum;
    bool used = false;  // a SameAs was written
};

QByteArray sameAsBlob(const WrittenTiles::Blob& target) {
    ByteWriter w(ByteOrder::Little);
    w.u8(static_cast<std::uint32_t>(Codec::SameAs));
    w.u64(static_cast<std::uint64_t>(target.at));
    w.u32(target.length);
    return w.take();
}

// Whether a repeat of the tile written as `first` points there (Codec::SameAs) rather than being written whole again.
bool sharesWell(const WrittenTiles::Blob& first) {
    return qsizetype(first.length) - kSameAsBytes >= kLeastSharedSaving;
}

// A layer's LAYR payload. With `shared` (an animation's, kSharedTilesVersion), a tile whose pixels the file has written before
// points there instead; `payloadAt` is where the payload goes in the file.
QByteArray layerPayload(const LayerNode& layer, TilePacking& packing, WrittenTiles* shared = nullptr, qint64 payloadAt = 0) {
    std::vector<TileEntry> tiles;
    for (const auto& [coord, ptr] : layer.pixels.tiles())
        if (ptr && !isAllZero(*ptr))
            tiles.push_back({coord.x, coord.y, ptr.get()});
    std::ranges::sort(tiles, [](const TileEntry& a, const TileEntry& b) { return a.ty != b.ty ? a.ty < b.ty : a.tx < b.tx; });
    std::vector<TileSum> sums(shared ? tiles.size() : 0);
    parallelForGivingWay(static_cast<int>(sums.size()), [&](int i) { sums[std::size_t(i)] = sumOf(*tiles[std::size_t(i)].tile); });
    // Which tiles are written whole: those whose pixels the file hasn't had yet, the first of each in this layer.
    std::vector<char> whole(tiles.size(), 1);
    if (shared) {
        std::unordered_set<TileSum, TileSumHash> here;
        for (std::size_t i = 0; i < tiles.size(); ++i)
            whole[i] = !shared->bySum.contains(sums[i]) && here.insert(sums[i]).second;
    }
    // Which are packed: those written whole, and the repeats that may be written whole again (a short first blob, below), packed
    // here with the rest rather than one by one as they are written. A repeat of a tile earlier in this layer is packed too, its
    // first's length unknown yet.
    std::vector<char> packed(whole);
    for (std::size_t i = 0; i < tiles.size(); ++i)
        if (!whole[i]) {
            const auto first = shared->bySum.find(sums[i]);
            packed[i] = first == shared->bySum.end() || !sharesWell(first->second);
        }
    std::vector<QByteArray> blobs(tiles.size());
    // A recovery copy is written while the painter goes on painting: it leaves a stroke the cores.
    parallelForGivingWay(static_cast<int>(tiles.size()), [&](int i) {
        if (packed[std::size_t(i)])
            blobs[static_cast<std::size_t>(i)] = tileBlob(*tiles[static_cast<std::size_t>(i)].tile, packing);
    });
    ByteWriter w(ByteOrder::Little);
    w.u32(layer.props.id.value());
    w.u32(static_cast<std::uint32_t>(tiles.size()));
    for (std::size_t i = 0; i < tiles.size(); ++i) {
        w.i32(tiles[i].tx);
        w.i32(tiles[i].ty);
        if (!whole[i]) {
            const WrittenTiles::Blob& first = shared->bySum.at(sums[i]);
            if (sharesWell(first)) {
                blobs[i] = sameAsBlob(first);
                shared->used = true;
            }  // else small (a fill): written whole again, packed above
        }
        w.u32(static_cast<std::uint32_t>(blobs[i].size()));
        if (shared && whole[i])
            shared->bySum.emplace(sums[i], WrittenTiles::Blob{payloadAt + qint64(w.size()), std::uint32_t(blobs[i].size())});
        w.bytes(blobs[i]);
    }
    return w.take();
}

// A selection's or a mask's tiles. With `mismatch`, each blob is checked to read back, and it is set where one doesn't.
QByteArray coveragePayload(const SelectionMask& mask, std::atomic<bool>* mismatch, std::optional<LayerId> layer = std::nullopt) {
    std::vector<std::pair<TileCoord, const SelectionTile*>> tiles;
    for (const auto& [coord, ptr] : mask.tiles())
        tiles.emplace_back(coord, ptr.get());
    std::ranges::sort(tiles,
                      [](const auto& a, const auto& b) { return a.first.y != b.first.y ? a.first.y < b.first.y : a.first.x < b.first.x; });
    std::vector<QByteArray> blobs(tiles.size());
    parallelForGivingWay(static_cast<int>(tiles.size()), [&](int i) {
        const SelectionTile* t = tiles[static_cast<std::size_t>(i)].second;
        if (!SelectionMask::isFull(t)) {
            blobs[static_cast<std::size_t>(i)] = encodeValues(t->v.data(), 1);
            if (mismatch && !readsBackAs(blobs[static_cast<std::size_t>(i)], 1, t->v.data()))
                *mismatch = true;
        }
    });
    ByteWriter w(ByteOrder::Little);
    if (layer)
        w.u32(layer->value());
    w.u32(static_cast<std::uint32_t>(tiles.size()));
    for (std::size_t i = 0; i < tiles.size(); ++i) {
        w.i32(tiles[i].first.x);
        w.i32(tiles[i].first.y);
        if (blobs[i].isEmpty()) {
            w.u8(1);
        } else {
            w.u8(0);
            w.u32(static_cast<std::uint32_t>(blobs[i].size()));
            w.bytes(blobs[i]);
        }
    }
    return w.take();
}

bool hasAnimation(const Animation& a) {
    return !a.tracks.empty() || !a.sounds.empty();
}

bool hasComposites(const Animation& a) {
    return !a.composites.empty();
}

// A plain hold longer than one set by hand (AnimationFrame::maxHold), left by a frame that was on Hold Always: its beats, whole, beside
// the "hold" or "beats" cut to what every reader takes. Builds from before it leave it out and show the frame for the cut hold, as the
// builds that wrote no such key cut it for good.
constexpr char kFullHold[] = "fullHold";

// A frame's hold under `key`. Hold Always works its own out again as the file opens, so only its cut one is written.
void writeHold(QJsonObject& fo, const char* key, const AnimationFrame& f) {
    fo[QLatin1String(key)] = std::min(f.hold, f.maxHold());
    if (f.hold > f.maxHold() && !f.holdAlways)
        fo[QLatin1String(kFullHold)] = f.hold;
}

// A block (kCompositesVersion). Its beats have a key of their own, not cut to a frame's hold: they go past it.
QJsonObject blockToJson(const AnimationFrame& f) {
    QJsonObject fo;
    fo[QLatin1String("id")] = f.id;
    fo[QLatin1String("composite")] = f.composite;
    writeHold(fo, "beats", f);
    if (f.holdAlways)
        fo[QLatin1String("holdAlways")] = true;
    return fo;
}

QJsonObject frameToJson(const AnimationFrame& f) {
    if (f.isBlock())
        return blockToJson(f);
    QJsonObject fo;
    fo[QLatin1String("id")] = f.id;
    writeHold(fo, "hold", f);
    if (f.holdAlways)
        fo[QLatin1String("holdAlways")] = true;  // older readers, 0.1.4's among them, leave it out: a plain hold
    fo[QLatin1String("currentLayer")] = static_cast<qint64>(f.current.value());
    QJsonArray own;
    if (f.layers)
        // No pixels needed: never read back from the store or file for this.
        for (const FrameLease held = f.layers->outline(); const LayerNode& n : *held)
            own.append(nodeToJson(n));
    fo[QLatin1String("layers")] = own;
    return fo;
}

QString trackKindKey(TrackKind kind) {
    switch (kind) {
    case TrackKind::Sound: return QStringLiteral("sound");
    case TrackKind::Frames: break;
    }
    return QStringLiteral("frames");
}

// A track's or a composite's own colour, "#rrggbb", only where it has one. A build from before there were any reads past it, showing
// the label's colour, and saves the canvas again without it.
constexpr QLatin1String kOwnColour("colour");

QJsonObject trackToJson(const AnimationTrack& t) {
    QJsonObject to;
    to[QLatin1String("id")] = t.id;
    to[QLatin1String("name")] = t.name;
    to[QLatin1String("kind")] = trackKindKey(t.kind);
    to[QLatin1String("hidden")] = t.hidden;
    to[QLatin1String("locked")] = t.locked;
    if (t.kind == TrackKind::Sound)
        to[QLatin1String("volume")] = t.volume;
    // Only below full: a file without it opens in 0.1.4 as it always did, and 0.1.4 reads past it in a file that has it (it
    // reads the track keys it knows), showing the track at full opacity and saving the file again without it.
    if (t.faded())
        to[QLatin1String("opacity")] = t.opacity;
    if (t.label != 0)
        to[QLatin1String("label")] = t.label;
    if (t.colour)
        to[kOwnColour] = QColor::fromRgb(*t.colour).name();
    to[QLatin1String("current")] = t.current;
    QJsonArray layers;
    for (LayerId id : t.layers)
        layers.append(static_cast<qint64>(id.value()));
    to[QLatin1String("layers")] = layers;
    QJsonArray frames;
    for (const AnimationFrame& f : t.frames)
        frames.append(frameToJson(f));
    to[QLatin1String("frames")] = frames;
    return to;
}

QJsonObject compositeToJson(const Composite& c) {
    QJsonObject co;
    co[QLatin1String("id")] = c.id;
    co[QLatin1String("name")] = c.name;
    co[QLatin1String("label")] = c.label;
    if (c.colour)
        co[kOwnColour] = QColor::fromRgb(*c.colour).name();
    QJsonArray tracks;
    for (const AnimationTrack& t : c.tracks)
        tracks.append(trackToJson(t));
    co[QLatin1String("tracks")] = tracks;
    return co;
}

QJsonObject animationToJson(const Animation& a) {
    QJsonObject o;
    QJsonArray tracks;
    for (const AnimationTrack& t : a.tracks)
        tracks.append(trackToJson(t));
    o[QLatin1String("tracks")] = tracks;
    o[QLatin1String("currentTrack")] = a.currentTrack;
    o[QLatin1String("beat")] = a.beat;
    o[QLatin1String("nextTrackId")] = a.nextTrackId;
    o[QLatin1String("shared")] = QJsonArray();  // no layer is shared; 0.1.4 requires the list
    o[QLatin1String("fps")] = a.fps;
    o[QLatin1String("loop")] = a.loop;
    o[QLatin1String("playStart")] = a.playStart;
    o[QLatin1String("playEnd")] = a.playEnd;
    o[QLatin1String("playbackSpeed")] = a.view.speed;
    o[QLatin1String("nextFrameId")] = a.nextFrameId;
    o[QLatin1String("nextSoundId")] = a.nextSoundId;
    QJsonObject onion;
    onion[QLatin1String("on")] = a.view.onionSkin;
    onion[QLatin1String("before")] = a.view.onionBefore;
    onion[QLatin1String("after")] = a.view.onionAfter;
    onion[QLatin1String("opacity")] = a.view.onionOpacity;
    o[QLatin1String("onionSkin")] = onion;
    o[QLatin1String("timelineShown")] = a.view.timelineShown;
    QJsonArray collapsed;
    for (int id : a.view.collapsed)
        collapsed.append(id);
    o[QLatin1String("collapsedTracks")] = collapsed;
    QJsonArray sounds;
    for (const SoundClip& c : a.sounds) {
        QJsonObject so;
        so[QLatin1String("id")] = c.id;
        so[QLatin1String("name")] = c.name;
        so[QLatin1String("startBeat")] = c.startBeat;
        so[QLatin1String("seconds")] = c.seconds;
        so[QLatin1String("trimStart")] = c.trimStart;
        so[QLatin1String("trimEnd")] = c.trimEnd;
        so[QLatin1String("track")] = c.track;
        so[QLatin1String("muted")] = c.muted;
        sounds.append(so);
    }
    o[QLatin1String("sounds")] = sounds;
    if (hasComposites(a)) {
        QJsonArray composites;
        for (const CompositeHandle& c : a.composites)
            composites.append(compositeToJson(*c));
        o[QLatin1String("composites")] = composites;
        o[QLatin1String("nextCompositeId")] = a.nextCompositeId;
    }
    return o;
}

// `visit` with each layer and folder of the canvas, of every frame and of every composite; a frame's without its pixels.
template <typename Visit> void forEveryNode(const DocumentContent& c, const Visit& visit) {
    const auto walk = [&](const auto& self, const std::vector<LayerNode>& nodes) -> void {
        for (const LayerNode& n : nodes) {
            visit(n);
            self(self, n.children);
        }
    };
    walk(walk, c.state.layers.root().children);
    for (const animation_ops::FramePlace& place : animation_ops::everyFrame(c.state.animation))
        if (const FrameHandle& layers = place.frame().layers)
            if (const FrameLease held = layers->outline())
                walk(walk, *held);
}

bool hasStyles(const DocumentContent& c) {
    bool found = false;
    forEveryNode(c, [&](const LayerNode& n) { found = found || n.props.styles; });
    return found;
}

// A pattern's pixels, straight RGBA, 8 bits a channel, row after row, deflated: its chunk's payload.
struct PackedPattern {
    std::shared_ptr<const PatternPicture> picture;
    QByteArray payload;
};

constexpr qsizetype kPatternPixelBytes = 4;

// Every pattern the canvas's styles use, switched off or not, each once however many layers have it.
std::vector<PackedPattern> packedPatterns(const DocumentContent& c) {
    std::vector<PackedPattern> out;
    QSet<QByteArray> had;
    forEveryNode(c, [&](const LayerNode& n) {
        const auto picture = n.props.styles ? n.props.styles->pattern.picture : nullptr;
        if (!picture || had.contains(picture->id))
            return;
        had.insert(picture->id);
        const QImage& image = picture->image;
        const qsizetype row = image.width() * kPatternPixelBytes;
        QByteArray pixels;
        pixels.reserve(row * image.height());
        for (int y = 0; y < image.height(); ++y)
            pixels.append(reinterpret_cast<const char*>(image.constScanLine(y)), row);
        out.push_back({picture, qCompress(pixels)});
    });
    return out;
}

// `referencedFiles`: a recovery copy's saved files its frame references point into (kFrameRefChunk); none in a saved file.
// `patterns`: those whose chunks follow. Null for a manifest only compared with another: the pictures are compared by their ids.
QByteArray manifest(const DocumentContent& c, const QJsonArray& referencedFiles = {},
                    const std::vector<PackedPattern>* patterns = nullptr) {
    const DocumentState& s = c.state;
    QJsonObject root;
    if (!referencedFiles.isEmpty())
        root[QLatin1String("referencedFiles")] = referencedFiles;
    root[QLatin1String("application")] = QStringLiteral("Doodlebold %1").arg(build_info::version());
    root[QLatin1String("width")] = s.layers.size().width();
    root[QLatin1String("height")] = s.layers.size().height();
    const CanvasBackground& bg = s.background;
    QJsonObject background;
    background[QLatin1String("mode")] = backgroundModeKey(bg.mode);
    background[QLatin1String("color")] = bg.color.name(QColor::HexRgb);
    root[QLatin1String("background")] = background;
    root[QLatin1String("resolution")] = c.resolution;
    root[QLatin1String("nextLayerId")] = static_cast<qint64>(s.layers.nextIdValue());
    root[QLatin1String("currentLayer")] = static_cast<qint64>(s.current.value());
    root[QLatin1String("hasSelection")] = s.selection.has_value();
    if (c.view) {
        QJsonObject v;
        v[QLatin1String("zoom")] = c.view->zoom;
        v[QLatin1String("rotation")] = c.view->rotationDeg;
        v[QLatin1String("flipH")] = c.view->flipH;
        v[QLatin1String("panX")] = c.view->pan.x();
        v[QLatin1String("panY")] = c.view->pan.y();
        root[QLatin1String("view")] = v;
    }
    if (hasStyles(c))
        root[QLatin1String("globalLight")] = s.globalLight;
    if (patterns && !patterns->empty()) {
        QJsonArray listed;
        for (const PackedPattern& p : *patterns) {
            QJsonObject o;
            o[QLatin1String("id")] = QString::fromLatin1(p.picture->id);
            o[QLatin1String("width")] = p.picture->image.width();
            o[QLatin1String("height")] = p.picture->image.height();
            o[QLatin1String("bytes")] = p.payload.size();
            listed.append(o);
        }
        root[QLatin1String("patterns")] = listed;
    }
    QJsonArray layers;
    for (const LayerNode& n : s.layers.root().children)
        layers.append(nodeToJson(n));
    root[QLatin1String("layers")] = layers;
    if (hasAnimation(s.animation))
        root[QLatin1String("animation")] = animationToJson(s.animation);
    return qCompress(QJsonDocument(root).toJson(QJsonDocument::Compact));
}

// `n` bytes from the device. The buffer grows as data arrives, so a damaged length field cannot make us allocate more than the
// file really holds.
FileResult<QByteArray> readExact(QIODevice& device, std::uint64_t n) {
    QByteArray out;
    constexpr qint64 kStep = 8 << 20;
    while (static_cast<std::uint64_t>(out.size()) < n) {
        const qint64 want = static_cast<qint64>(std::min<std::uint64_t>(kStep, n - static_cast<std::uint64_t>(out.size())));
        const qint64 old = out.size();
        out.resize(old + want);
        const qint64 got = device.read(out.data() + old, want);
        if (got <= 0) {
            out.resize(old);
            return FileResult<QByteArray>::failure(truncated());
        }
        out.resize(old + got);
    }
    return out;
}

using Chunk = doodle_file::Chunk;

FileResult<Chunk> readChunk(QIODevice& device) {
    auto head = readExact(device, std::uint64_t(kChunkHeadBytes));
    if (!head)
        return FileResult<Chunk>::failure(head.error());
    ByteReader h(head.value(), ByteOrder::Little);
    Chunk chunk;
    std::memcpy(chunk.type.data(), h.span(4), 4);
    const std::uint64_t length = h.u64();
    if (length > kMaxChunk)
        return FileResult<Chunk>::failure(corrupt(QStringLiteral("(chunk length)")));
    auto payload = readExact(device, length);
    if (!payload)
        return FileResult<Chunk>::failure(payload.error());
    auto crc = readExact(device, 4);
    if (!crc)
        return FileResult<Chunk>::failure(crc.error());
    ByteReader c(crc.value(), ByteOrder::Little);
    if (c.u32() != chunkCrc(chunk.type.data(), payload.value()))
        return FileResult<Chunk>::failure(corrupt(QStringLiteral("(checksum of chunk %1)").arg(QString::fromLatin1(chunk.type.data(), 4))));
    chunk.payload = payload.value();
    return chunk;
}

// Manifest values with their checks. A bad value makes `ok` false and the first complaint is kept.
struct ManifestReader {
    bool ok = true;
    QString problem;
    bool repairs = false;  // whether the two states of repairedVersion's files are let through
    QSet<int> strayTracks;  // the ids of the hidden tracks let through with stray layers (hasStrayLayers)

    void fail(const QString& what) {
        if (ok)
            problem = what;
        ok = false;
    }
    std::int64_t integer(const QJsonObject& o, const char* key, std::int64_t lo, std::int64_t hi) {
        const QJsonValue v = o.value(QLatin1String(key));
        if (!v.isDouble() || v.toDouble() != std::floor(v.toDouble()) || v.toDouble() < double(lo) || v.toDouble() > double(hi)) {
            fail(QStringLiteral("(manifest: %1)").arg(QLatin1String(key)));
            return lo;
        }
        return static_cast<std::int64_t>(v.toDouble());
    }
    bool boolean(const QJsonObject& o, const char* key) {
        const QJsonValue v = o.value(QLatin1String(key));
        if (!v.isBool())
            fail(QStringLiteral("(manifest: %1)").arg(QLatin1String(key)));
        return v.toBool();
    }
    double real(const QJsonObject& o, const char* key) {
        const QJsonValue v = o.value(QLatin1String(key));
        if (!v.isDouble() || !std::isfinite(v.toDouble()))
            fail(QStringLiteral("(manifest: %1)").arg(QLatin1String(key)));
        return v.toDouble();
    }
};

// The pictures of a file's Pattern Overlays, by id; null for one that is damaged.
using Patterns = std::map<QByteArray, std::shared_ptr<const PatternPicture>>;

// visitStyles' fields read from a style's object. A value missing, of another type or out of its range makes `ok` false.
struct StyleFieldReader {
    const QJsonObject& o;
    const Patterns& patterns;
    bool ok = true;
    bool pictureLost = false;

    QJsonValue at(const char* key) const { return o.value(QLatin1String(key)); }
    void integer(const char* key, int& v, int least, int most) {
        ManifestReader m;
        v = static_cast<int>(m.integer(o, key, least, most));
        ok = ok && m.ok;
    }
    void boolean(const char* key, bool& v) {
        ok = ok && at(key).isBool();
        v = at(key).toBool();
    }
    void mode(const char* key, BlendMode& v) {
        const std::optional<BlendMode> mode = blendModeFromKey(at(key).toString());
        ok = ok && mode && *mode != BlendMode::PassThrough;
        v = mode.value_or(BlendMode::Normal);
    }
    void colour(const char* key, QRgb& v) {
        constexpr int kWritten = 7;  // "#rrggbb"
        const QString name = at(key).toString();
        const QColor colour(name);
        ok = ok && name.size() == kWritten && colour.isValid();
        v = colour.rgb();
    }
    template <typename E> void choice(const char* key, E& v, std::initializer_list<const char*> names) {
        const QString name = at(key).toString();
        const auto found = std::ranges::find_if(names, [&](const char* n) { return name == QLatin1String(n); });
        ok = ok && found != names.end();
        v = found == names.end() ? E{} : static_cast<E>(found - names.begin());
    }
    void offset(QPoint& v) {
        integer("offsetX", v.rx(), -LayerStyles::kMostPatternOffset, LayerStyles::kMostPatternOffset);
        integer("offsetY", v.ry(), -LayerStyles::kMostPatternOffset, LayerStyles::kMostPatternOffset);
    }
    void picture(std::shared_ptr<const PatternPicture>& v) {
        if (!o.contains(QLatin1String("pattern")))
            return;
        const auto found = patterns.find(at("pattern").toString().toLatin1());
        ok = ok && at("name").isString();
        pictureLost = found == patterns.end() || !found->second;
        if (pictureLost)
            return;
        // Its pixels and id are the chunk's, shared: an animation may have it on a layer of every frame.
        auto named = std::make_shared<PatternPicture>(*found->second);
        named->name = at("name").toString();
        v = std::move(named);
    }
    template <typename Paint, typename Fields> void inside(const char* key, Paint& v, const Fields& fields) {
        const QJsonObject own = at(key).toObject();
        StyleFieldReader r{own, patterns};
        fields(r, v);
        ok = ok && r.ok;
    }
};

// A layer's styles. One that is damaged is left as the dialog starts it, off, and one whose picture is lost is switched off; `lost`
// then has their names. The paint is what matters: a file is never refused for its styles.
LayerStyles stylesFromJson(const QJsonValue& value, const Patterns& patterns, QStringList& lost) {
    LayerStyles out;
    const QJsonObject given = value.toObject();
    visitStyles(out, [&](const char* key, const char* title, auto& style, const auto& fields) {
        const QJsonObject o = given.value(QLatin1String(key)).toObject();
        auto read = style;
        StyleFieldReader r{o, patterns};
        r.boolean("on", read.on);
        fields(r, read);
        if (r.ok && !r.pictureLost) {
            style = std::move(read);
            return;
        }
        lost << QCoreApplication::translate("DoodleFormat", title);
        if (r.ok) {
            read.on = false;
            style = std::move(read);
        }
    });
    return out;
}

struct TreeBuilder {
    ManifestReader& m;
    QSet<std::uint32_t> ids;
    std::uint32_t maxId = 0;
    int count = 0;
    const Patterns* patterns = nullptr;  // in a file that may have styles (kStylesVersion)
    QStringList notes;  // the styles left out

    void readStyles(const QJsonObject& o, LayerProps& p) {
        if (!patterns || !o.contains(QLatin1String("styles")))
            return;
        QStringList lost;
        p.styles = stylesFromJson(o.value(QLatin1String("styles")), *patterns, lost);
        if (!lost.isEmpty())
            notes << QCoreApplication::translate("DoodleFormat", "On the layer “%1”, these styles were damaged and are off: %2.")
                         .arg(p.name, lost.join(QStringLiteral(", ")));
    }

    bool buildNodes(const QJsonArray& in, int depth, std::vector<LayerNode>& out) {
        if (depth > kMaxDepth) {
            m.fail(QStringLiteral("(folders nested deeper than %1 levels)").arg(kMaxDepth));
            return false;
        }
        for (const auto& value : in) {
            if (!value.isObject() || ++count > kMaxLayers) {
                m.fail(QStringLiteral("(layer list)"));
                return false;
            }
            const QJsonObject o = value.toObject();
            LayerNode n;
            LayerProps& p = n.props;
            const auto id = static_cast<std::uint32_t>(m.integer(o, "id", 1, 0xFFFFFFFFLL));
            if (ids.contains(id))
                m.fail(QStringLiteral("(duplicate layer id)"));
            ids.insert(id);
            maxId = std::max(maxId, id);
            p.id = LayerId(id);
            const QString kind = o.value(QLatin1String("kind")).toString();
            if (kind == QLatin1String("folder")) {
                p.kind = LayerKind::Folder;
            } else if (kind == QLatin1String("raster")) {
                p.kind = LayerKind::Raster;
            } else if (kind == QLatin1String("text")) {
                p.kind = LayerKind::Text;
                n.text = textFromJson(o.value(QLatin1String("text")));
                if (!n.text)
                    m.fail(QStringLiteral("(text layer)"));
            } else {
                m.fail(QStringLiteral("(layer kind)"));
            }
            if (!o.value(QLatin1String("name")).isString())
                m.fail(QStringLiteral("(layer name)"));
            p.name = o.value(QLatin1String("name")).toString();
            const std::optional<BlendMode> mode = blendModeFromKey(o.value(QLatin1String("mode")).toString());
            if (!mode)
                m.fail(QStringLiteral("(blend mode)"));
            p.mode = mode.value_or(BlendMode::Normal);
            if (p.kind != LayerKind::Folder && p.mode == BlendMode::PassThrough)
                m.fail(QStringLiteral("(Pass Through on a raster layer)"));
            p.opacity = static_cast<int>(m.integer(o, "opacity", 0, 100));
            p.visible = m.boolean(o, "visible");
            p.clipping = m.boolean(o, "clipping");
            p.preserveOpacity = m.boolean(o, "preserveOpacity");
            p.locked = m.boolean(o, "locked");
            p.expanded = m.boolean(o, "expanded");
            if (o.contains(QLatin1String("mask"))) {
                const QJsonValue mask = o.value(QLatin1String("mask"));
                if (!mask.isObject()) {
                    m.fail(QStringLiteral("(layer mask)"));
                } else {
                    p.maskEnabled = m.boolean(mask.toObject(), "enabled");
                    p.maskLinked = m.boolean(mask.toObject(), "linked");
                }
                n.mask = SelectionMask();  // its pixels follow the layer's (LMSK chunk)
            }
            if (o.contains(QLatin1String("paper"))) {
                const QJsonValue paper = o.value(QLatin1String("paper"));
                if (!paper.isObject() || p.kind == LayerKind::Folder || !paper.toObject().value(QLatin1String("texture")).isString()) {
                    m.fail(QStringLiteral("(layer paper)"));
                } else {
                    const QJsonObject po = paper.toObject();
                    p.paper.texture = po.value(QLatin1String("texture")).toString();
                    p.paper.intensity = static_cast<int>(m.integer(po, "intensity", LayerPaper::kMinIntensity, LayerPaper::kMaxIntensity));
                    p.paper.scale = static_cast<int>(m.integer(po, "scale", LayerPaper::kMinScale, LayerPaper::kMaxScale));
                }
            }
            readStyles(o, p);
            if (p.kind == LayerKind::Folder) {
                if (!o.value(QLatin1String("children")).isArray())
                    m.fail(QStringLiteral("(folder children)"));
                else
                    buildNodes(o.value(QLatin1String("children")).toArray(), depth + 1, n.children);
            } else if (o.contains(QLatin1String("children"))) {
                m.fail(QStringLiteral("(children of a raster layer)"));
            }
            if (!m.ok)
                return false;
            out.push_back(std::move(n));
        }
        return true;
    }
};

// What a file from before a video's pictures were frames of their own (0.1.4 and earlier) says of its video track, gathered as
// the manifest is read into the note the program puts the pictures in from (OlderVideo).
struct OlderParts {
    int track = 0;                       // the id of the track that showed the video; 0: none
    bool framed = false;                 // whether that track listed frames of its own (else they are made for its pictures)
    std::vector<std::pair<int, int>> pictures;  // frame id, the video's picture it showed
};

// What writeHold wrote for `f`, whose `composite` is read.
int parseHold(const QJsonObject& fo, ManifestReader& m, const char* key, const AnimationFrame& f) {
    const auto cut = static_cast<int>(m.integer(fo, key, 1, f.maxHold()));
    if (!fo.contains(QLatin1String(kFullHold)))
        return cut;
    return static_cast<int>(m.integer(fo, kFullHold, f.maxHold() + 1, file_limits::kMaxTrackBeats));
}

// A block, which plays one of `composites` (their ids). Null where no block may be: in a file from before composites, and
// Nested composites: inside one, so no composite can come to play itself. A version that allows it must look for such loops here.
void parseBlock(const QJsonObject& fo, ManifestReader& m, const QSet<int>* composites, AnimationFrame& f) {
    f.composite = static_cast<int>(m.integer(fo, "composite", 1, 0x7FFFFFFF));
    f.hold = parseHold(fo, m, "beats", f);
    if (!composites || !composites->contains(f.composite) || fo.contains(QLatin1String("layers")))
        m.fail(QStringLiteral("(composite block)"));
}

bool parseFrame(const QJsonObject& fo, TreeBuilder& builder, ManifestReader& m, QSet<int>& frameIds, AnimationFrame& f, OlderParts* older,
                const QSet<int>* composites) {
    if (fo.contains(QLatin1String("composite"))) {
        f.id = static_cast<int>(m.integer(fo, "id", 1, kMaxFrames * 100));
        parseBlock(fo, m, composites, f);
        if (fo.contains(QLatin1String("holdAlways")))
            f.holdAlways = m.boolean(fo, "holdAlways");
        if (frameIds.contains(f.id) || frameIds.size() >= kMaxFrames)
            m.fail(QStringLiteral("(animation frames)"));
        frameIds.insert(f.id);
        return m.ok;
    }
    f.id = static_cast<int>(m.integer(fo, "id", 1, kMaxFrames * 100));
    f.hold = parseHold(fo, m, "hold", f);
    f.current = LayerId(static_cast<std::uint32_t>(m.integer(fo, "currentLayer", 0, 0xFFFFFFFFLL)));
    if (older && fo.contains(QLatin1String("picture")))  // a frame of an older file's video track
        older->pictures.emplace_back(f.id, static_cast<int>(m.integer(fo, "picture", -1, 0x7FFFFFFF)));
    if (fo.contains(QLatin1String("holdAlways")))  // none in files from before Hold Always
        f.holdAlways = m.boolean(fo, "holdAlways");
    if (frameIds.contains(f.id) || !fo.value(QLatin1String("layers")).isArray() || frameIds.size() >= kMaxFrames)
        m.fail(QStringLiteral("(animation frames)"));
    frameIds.insert(f.id);
    FrameNodes nodes;  // without pixels yet: DoodleFormat::read gives the frame a handle with them once they are read
    if (!m.ok || !builder.buildNodes(fo.value(QLatin1String("layers")).toArray(), 0, nodes))
        return false;
    f.layers = FrameLayers::make(std::move(nodes));
    return true;
}

bool parseFrames(const QJsonValue& value, TreeBuilder& builder, ManifestReader& m, QSet<int>& frameIds, AnimationTrack& t,
                 OlderParts* older = nullptr, const QSet<int>* composites = nullptr) {
    if (!value.isArray() || value.toArray().isEmpty()) {
        m.fail(QStringLiteral("(animation frames)"));
        return false;
    }
    std::int64_t beats = 0;
    for (const auto& fv : value.toArray()) {
        AnimationFrame f;
        if (!parseFrame(fv.toObject(), builder, m, frameIds, f, older, composites))
            return false;
        beats += f.hold;
        if (beats > file_limits::kMaxTrackBeats) {  // before anything counts them in an int
            m.fail(QStringLiteral("(animation frames)"));
            return false;
        }
        t.frames.push_back(std::move(f));
    }
    return true;
}

// A track's frame whose layers are in the stack holds none of its own; a hidden track's are all held.
bool trackIsWhole(const AnimationTrack& t) {
    if (!t.hasFrames())
        return t.layers.empty() && t.frames.empty();
    if (t.hidden)
        return t.current == -1 && t.layers.empty();
    if (t.onBlock())
        return t.layers.empty();  // the copies it shows aren't in files
    return t.current >= 0 && t.current < t.frameCount() && !t.frames[static_cast<std::size_t>(t.current)].layers;
}

// The versions 0.1.5 to 0.1.52 wrote animations as (0.1.53 and later check a save by reading it back). A New Layer on a hidden track
// left the layer in the stack as that track's, in none of its frames, and with the playhead past every track's end no layer was
// current: every reader refused those two canvases. They are repaired as they are read, and nothing else is.
bool repairedVersion(std::uint32_t version) {
    return version == DoodleFormat::kAnimationVersion || version == DoodleFormat::kEightBitVersion ||
           version == DoodleFormat::kSharedTilesVersion || version == DoodleFormat::kOffCanvasMaskVersion;
}

// The first of those states: a hidden track, whole but for layers in the stack (strayLayersWhole checks which).
bool hasStrayLayers(const AnimationTrack& t) {
    return t.hasFrames() && t.hidden && t.current == -1 && !t.layers.empty();
}

// Said of a hidden track's stray layers once they are in it: they showed on the canvas until now, so they would seem to have gone.
// One has words of its own: no translation is loaded to make %n singular.
QString putAwayNote(const QString& track, int layers) {
    const QString note =
        layers == 1 ? QCoreApplication::translate("DoodleFormat", "A layer made while the track “%1” was hidden is now in that track. "
                                                                  "Show the track to see it.")
                    : QCoreApplication::translate("DoodleFormat",
                                                  "%n layers made while the track “%1” was hidden are now in that track. "
                                                  "Show the track to see them.",
                                                  nullptr, layers);
    return note.arg(track);
}

// The stray layers are each at the stack's top and named once, by their track alone, and another layer is there too.
bool strayLayersWhole(const std::vector<LayerNode>& stack, const std::vector<AnimationTrack>& tracks, const AnimationTrack& t) {
    const auto named = [&](LayerId id) {
        std::ptrdiff_t times = 0;
        for (const AnimationTrack& other : tracks)
            times += std::ranges::count(other.layers, id);
        return times;
    };
    const auto placed = [&](LayerId id) {
        return named(id) == 1 && std::ranges::any_of(stack, [id](const LayerNode& n) { return n.props.id == id; });
    };
    const auto stray = [&](const LayerNode& n) {
        return std::ranges::any_of(tracks, [&](const AnimationTrack& other) { return hasStrayLayers(other) && other.owns(n.props.id); });
    };
    return std::ranges::all_of(t.layers, placed) && !std::ranges::all_of(stack, stray);
}

// The second: every shown track has ended at the playhead, its last frame in the stack.
bool allTracksEnded(std::vector<AnimationTrack> tracks, int beat) {
    animation_ops::resolveHoldAlways(tracks);  // written cut to a plain hold's (frameToJson)
    const auto shown = [](const AnimationTrack& t) { return t.hasFrames() && !t.hidden; };
    const auto ended = [&](const AnimationTrack& t) { return !shown(t) || (!t.showsAt(beat) && t.current == t.frameCount() - 1); };
    return std::ranges::any_of(tracks, shown) && std::ranges::all_of(tracks, ended);
}

// The id `v` holds in a list of layers, or 0, which no layer has, where it is no whole number in an id's range: such a number has no
// conversion to an id, and one past the range came round to another layer's.
std::uint32_t listedLayerId(const QJsonValue& v) {
    const double id = v.toDouble();
    const bool isId = id >= 1 && id <= double(std::numeric_limits<std::uint32_t>::max()) && id == std::floor(id);
    return isId ? static_cast<std::uint32_t>(id) : 0;
}

// A version 23 track's shared layers (none in other versions). A shown track's are in the stack: they join the layers of its
// frame there. A hidden track's held ones go into `held`, read after its frames' pixels (DoodleFormat::read keepHeldShared).
void parseShared(const QJsonObject& to, const Animation& a, TreeBuilder& builder, ManifestReader& m, AnimationTrack& t,
                 std::vector<LayerNode>& held) {
    if (to.contains(QLatin1String("sharedLayers")) && !builder.buildNodes(to.value(QLatin1String("sharedLayers")).toArray(), 0, held))
        return;
    std::vector<LayerId> ids;
    for (const auto& v : to.value(QLatin1String("shared")).toArray()) {
        const std::uint32_t id = listedLayerId(v);
        if (!builder.ids.contains(id))
            m.fail(QStringLiteral("(shared layers)"));
        const LayerId shared(id);
        const auto taken = [&](const AnimationTrack& other) { return other.owns(shared); };
        if (t.owns(shared) || std::ranges::find(ids, shared) != ids.end() || std::ranges::any_of(a.tracks, taken))
            m.fail(QStringLiteral("(shared layers)"));
        ids.push_back(shared);
    }
    // A hidden track held its shared layers, every one listed; a shown one held none.
    const auto listed = [&](const LayerNode& n) { return std::ranges::find(ids, n.props.id) != ids.end(); };
    if (t.hidden ? held.size() != ids.size() || !std::ranges::all_of(held, listed) : !held.empty())
        m.fail(QStringLiteral("(shared layers)"));
    if (!t.hidden)
        t.layers.insert(t.layers.begin(), ids.begin(), ids.end());
}

// A track's or a composite's own colour (kOwnColour). Anything else there is none, not a damaged file: its label's colour shows.
std::optional<QRgb> parseOwnColour(const QJsonValue& value) {
    const QString name = value.toString();
    static const QRegularExpression hex(QStringLiteral("\\A#[0-9a-fA-F]{6}\\z"));
    return hex.match(name).hasMatch() ? std::optional(QColor::fromString(name).rgb()) : std::nullopt;
}

// What a track is, but for its kind, frames and what it has in the stack.
void parseTrackSettings(const QJsonObject& to, ManifestReader& m, AnimationTrack& t) {
    t.id = static_cast<int>(m.integer(to, "id", 1, 0x7FFFFFFF));
    t.name = to.value(QLatin1String("name")).toString();
    t.hidden = m.boolean(to, "hidden");
    if (to.contains(QLatin1String("locked")))
        t.locked = m.boolean(to, "locked");
    if (to.contains(QLatin1String("volume")))  // files from before the tracks' volume: as loud as their files
        t.volume = static_cast<int>(m.integer(to, "volume", 0, AnimationTrack::kFullVolume));
    if (to.contains(QLatin1String("opacity")))  // written only below full opacity
        t.opacity = static_cast<int>(m.integer(to, "opacity", 0, AnimationTrack::kFullOpacity));
    if (to.contains(QLatin1String("label")))  // files from before label colours: none
        t.label = static_cast<int>(m.integer(to, "label", 0, AnimationTrack::kLabels));
    t.colour = parseOwnColour(to.value(kOwnColour));
}

// The composites' ids, before the tracks whose blocks name them are read.
QSet<int> compositeIds(const QJsonArray& composites, ManifestReader& m) {
    QSet<int> ids;
    if (composites.isEmpty() || composites.size() > file_limits::kMaxComposites) {
        m.fail(QStringLiteral("(composites)"));
        return ids;
    }
    for (const auto& value : composites) {
        const int id = static_cast<int>(m.integer(value.toObject(), "id", 1, 0x7FFFFFFF));
        if (ids.contains(id))
            m.fail(QStringLiteral("(composite ids)"));
        ids.insert(id);
    }
    return ids;
}

// A composite's track: a drawn one, all its frames its own and none of them in the stack.
void parseInnerTrack(const QJsonObject& to, TreeBuilder& builder, ManifestReader& m, QSet<int>& frameIds, AnimationTrack& t) {
    parseTrackSettings(to, m, t);
    t.current = static_cast<int>(m.integer(to, "current", -1, -1));
    const bool drawn = to.value(QLatin1String("kind")).toString() == trackKindKey(TrackKind::Frames);
    if (!drawn || !to.value(QLatin1String("layers")).isArray() || !to.value(QLatin1String("layers")).toArray().isEmpty())
        m.fail(QStringLiteral("(composite track)"));
    if (m.ok)
        parseFrames(to.value(QLatin1String("frames")), builder, m, frameIds, t);
}

// The composites (kCompositesVersion), after the tracks: ids of tracks, frames and layers are the canvas's, each used once.
void parseComposites(const QJsonArray& composites, Animation& a, TreeBuilder& builder, ManifestReader& m, QSet<int>& frameIds,
                     QSet<int>& trackIds) {
    for (const auto& value : composites) {
        const QJsonObject co = value.toObject();
        Composite c;
        c.id = static_cast<int>(m.integer(co, "id", 1, std::int64_t{a.nextCompositeId} - 1));
        c.label = static_cast<int>(m.integer(co, "label", 1, AnimationTrack::kLabels));
        c.colour = parseOwnColour(co.value(kOwnColour));
        c.name = co.value(QLatin1String("name")).toString();
        if (!co.value(QLatin1String("name")).isString() || !co.value(QLatin1String("tracks")).isArray())
            m.fail(QStringLiteral("(composite)"));
        for (const auto& tv : co.value(QLatin1String("tracks")).toArray()) {
            AnimationTrack t;
            parseInnerTrack(tv.toObject(), builder, m, frameIds, t);
            if (trackIds.contains(t.id) || t.id >= a.nextTrackId)
                m.fail(QStringLiteral("(animation tracks)"));
            if (!m.ok)
                return;
            trackIds.insert(t.id);
            c.tracks.push_back(std::move(t));
        }
        if (std::ranges::all_of(c.tracks, &AnimationTrack::hidden))  // also with no track
            m.fail(QStringLiteral("(composite)"));
        if (!m.ok)
            return;
        animation_ops::resolveHoldAlways(c.tracks);  // their holds are written cut to a plain hold's (frameToJson)
        a.composites.push_back(std::make_shared<const Composite>(std::move(c)));
    }
}

void parseTracks(const QJsonObject& o, Animation& a, TreeBuilder& builder, ManifestReader& m, QSet<int>& frameIds, QSet<int>& trackIds,
                 std::vector<std::vector<LayerNode>>& held, OlderParts& older, const QSet<int>* composites) {
    a.nextTrackId = static_cast<int>(m.integer(o, "nextTrackId", 1, file_limits::kMaxNextId));
    for (const auto& tv : o.value(QLatin1String("tracks")).toArray()) {
        const QJsonObject to = tv.toObject();
        AnimationTrack t;
        parseTrackSettings(to, m, t);
        const QString kind = to.value(QLatin1String("kind")).toString(QStringLiteral("frames"));  // version 21: frames only
        // A video track (0.1.4 and earlier) is read as a drawn track; its pictures go into the note (OlderParts).
        const bool video = kind == QLatin1String("video");
        if (kind == trackKindKey(TrackKind::Sound))
            t.kind = TrackKind::Sound;
        else if (kind != trackKindKey(TrackKind::Frames) && !video)
            m.fail(QStringLiteral("(track kind)"));
        // "keys" and "pivot", from the timeline build that had tweens, aren't read: those files open as still tracks.
        t.current = static_cast<int>(m.integer(to, "current", -1, kMaxFrames));
        for (const auto& v : to.value(QLatin1String("layers")).toArray()) {
            const std::uint32_t id = listedLayerId(v);
            if (!builder.ids.contains(id))
                m.fail(QStringLiteral("(track layers)"));
            t.layers.emplace_back(id);
        }
        held.emplace_back();
        parseShared(to, a, builder, m, t, held.back());
        if (!m.ok)
            return;
        if (trackIds.contains(t.id) || t.id >= a.nextTrackId || !to.value(QLatin1String("layers")).isArray())
            m.fail(QStringLiteral("(animation tracks)"));
        trackIds.insert(t.id);
        const bool frameless = video && to.value(QLatin1String("frames")).toArray().isEmpty();  // its frames made later
        if (video) {
            older.track = t.id;
            older.framed = !frameless;
        }
        if (t.hasFrames() && !frameless &&
            !parseFrames(to.value(QLatin1String("frames")), builder, m, frameIds, t, video ? &older : nullptr, composites))
            return;
        if (!t.hasFrames() || frameless)
            t.current = -1;
        if (composites && (to.contains(QLatin1String("shared")) || to.contains(QLatin1String("sharedLayers"))))
            m.fail(QStringLiteral("(shared layers)"));  // version 23's alone
        if (m.repairs && !video && hasStrayLayers(t))
            m.strayTracks.insert(t.id);
        else if (!frameless && !trackIsWhole(t))
            m.fail(QStringLiteral("(animation track %1)").arg(t.name));
        a.tracks.push_back(std::move(t));
    }
    if (a.tracks.empty())
        m.fail(QStringLiteral("(animation tracks)"));
    a.currentTrack = static_cast<int>(m.integer(o, "currentTrack", 0, std::max<std::int64_t>(0, std::int64_t(a.tracks.size()) - 1)));
    a.beat = static_cast<int>(m.integer(o, "beat", 0, 0x7FFFFFFF));
}

// Version 20: one row of frames, which becomes the only track; its layers are found when the file is read (normalize).
void parseOneTrack(const QJsonObject& o, Animation& a, TreeBuilder& builder, ManifestReader& m, QSet<int>& frameIds) {
    AnimationTrack t;
    t.id = 1;
    t.name = QStringLiteral("Track 1");
    if (!parseFrames(o.value(QLatin1String("frames")), builder, m, frameIds, t))
        return;
    t.current = static_cast<int>(m.integer(o, "current", 0, std::max<std::int64_t>(0, std::int64_t(t.frames.size()) - 1)));
    if (!trackIsWhole(t))
        m.fail(QStringLiteral("(animation current frame)"));
    a.beat = t.startBeat(t.current);
    a.tracks.push_back(std::move(t));
    a.nextTrackId = 2;
}

// Version 21's sound lane and video row become tracks: one sound track per row of clips, over the frames tracks, and the
// video's track at the bottom, hidden as the lane and row were.
void moveToSoundTracks(Animation& a, bool soundsHidden, bool videoHidden, bool hasVideo, OlderParts& older) {
    std::map<int, int> trackOfRow;
    for (SoundClip& c : a.sounds) {
        if (c.track > 0)
            continue;
        auto [it, added] = trackOfRow.emplace(c.track, 0);
        if (added) {
            AnimationTrack t;
            t.id = a.nextTrackId++;
            t.kind = TrackKind::Sound;
            t.name = c.name;
            t.hidden = soundsHidden;
            t.current = -1;
            it->second = t.id;
            a.tracks.push_back(std::move(t));
        }
        c.track = it->second;
    }
    if (hasVideo && older.track == 0 && !a.tracks.empty()) {
        AnimationTrack t;
        t.id = a.nextTrackId++;
        t.name = QStringLiteral("Video");
        t.hidden = videoHidden;
        t.current = -1;
        older.track = t.id;
        a.tracks.insert(a.tracks.begin(), std::move(t));
        ++a.currentTrack;
    }
}

// The track that showed an older file's video, a drawn track now: given a frame for each picture from the start beat where it
// had none (a version 20 or 21 file, or a track from before its frames were listed), and the note of which frame shows which
// picture, at the video's opacity.
std::optional<OlderVideo> olderVideoOf(Animation& a, OlderParts& older, const VideoReference& v) {
    const int at = a.indexOfTrack(older.track);
    if (at < 0)
        return std::nullopt;
    AnimationTrack& t = a.tracks[static_cast<std::size_t>(at)];
    if (!older.framed) {
        for (int lead = v.startBeat; lead > 0; lead -= AnimationFrame::kMaxHold) {
            AnimationFrame f;
            f.id = a.nextFrameId++;
            f.hold = std::min(lead, AnimationFrame::kMaxHold);
            t.frames.push_back(std::move(f));
        }
        for (int i = 0; i < v.pictureCount(); ++i) {
            AnimationFrame f;
            f.id = a.nextFrameId++;
            older.pictures.emplace_back(f.id, i);
            t.frames.push_back(std::move(f));
        }
        if (t.frames.empty()) {
            AnimationFrame f;
            f.id = a.nextFrameId++;
            t.frames.push_back(std::move(f));
        }
    }
    std::erase_if(older.pictures, [](const auto& p) { return p.second < 0; });
    return OlderVideo{v, t.id, older.pictures};
}

// Whether the file is a canvas with composites: always in kCompositesVersion, by its list in kStylesVersion, and never in an earlier
// one, which no build wrote them in.
bool holdsComposites(const QJsonObject& animation, std::uint32_t version) {
    return version == DoodleFormat::kStylesVersion ? animation.contains(QLatin1String("composites"))
                                                   : version == DoodleFormat::kCompositesVersion;
}

Animation parseAnimation(const QJsonValue& value, TreeBuilder& builder, ManifestReader& m, std::vector<std::vector<LayerNode>>& held,
                         std::optional<OlderVideo>& olderVideo, std::uint32_t version) {
    OlderParts older;
    Animation a;
    if (!value.isObject()) {
        m.fail(QStringLiteral("(animation)"));
        return a;
    }
    const QJsonObject o = value.toObject();
    const bool tracks = o.value(QLatin1String("tracks")).isArray();
    if ((!tracks && !o.value(QLatin1String("frames")).isArray()) || !o.value(QLatin1String("sounds")).isArray()) {
        m.fail(QStringLiteral("(animation)"));
        return a;
    }
    QSet<int> frameIds, trackIds;
    const bool composites = holdsComposites(o, version);
    const QJsonArray listed = o.value(QLatin1String("composites")).toArray();
    if (composites ? !tracks : o.contains(QLatin1String("composites")) || o.contains(QLatin1String("nextCompositeId")))
        m.fail(QStringLiteral("(composites)"));
    const QSet<int> playable = composites ? compositeIds(listed, m) : QSet<int>();
    if (!m.ok)
        return a;
    if (tracks)
        parseTracks(o, a, builder, m, frameIds, trackIds, held, older, composites ? &playable : nullptr);
    else
        parseOneTrack(o, a, builder, m, frameIds);
    if (composites && m.ok) {
        a.nextCompositeId = static_cast<int>(m.integer(o, "nextCompositeId", 1, file_limits::kMaxNextId));
        parseComposites(listed, a, builder, m, frameIds, trackIds);
        if (older.track != 0 || o.contains(QLatin1String("video")))
            m.fail(QStringLiteral("(track kind)"));  // a video track, gone long before composites
        if (m.ok && animation_ops::pastFileLimits(a))
            m.fail(QStringLiteral("(composites)"));
    }
    if (!m.ok)
        return a;
    // Version 22's canvas-wide "shared" list: not read, so those layers join their tracks as their own (normalize).
    a.fps = m.real(o, "fps");
    if (!(a.fps >= Animation::kMinFps && a.fps <= Animation::kMaxFps))
        m.fail(QStringLiteral("(animation fps)"));
    a.loop = m.boolean(o, "loop");
    // Files from before the play range and speed: all of the animation, at its rate.
    if (o.contains(QLatin1String("playStart")))
        a.playStart = static_cast<int>(m.integer(o, "playStart", 0, 0x7FFFFFFF));
    if (o.contains(QLatin1String("playEnd")))
        a.playEnd = static_cast<int>(m.integer(o, "playEnd", -1, 0x7FFFFFFF));
    if (o.contains(QLatin1String("playbackSpeed"))) {
        const double speed = m.real(o, "playbackSpeed");
        a.view.speed = std::clamp(speed, TimelineView::kMinSpeed, TimelineView::kMaxSpeed);
    }
    a.nextFrameId = static_cast<int>(m.integer(o, "nextFrameId", 1, kMaxFrames * 100 + 1));
    a.nextSoundId = static_cast<int>(m.integer(o, "nextSoundId", 1, 0x7FFFFFFF));
    for (int id : frameIds)
        if (id >= a.nextFrameId)
            m.fail(QStringLiteral("(animation frame ids)"));
    if (o.contains(QLatin1String("onionSkin"))) {
        const QJsonObject onion = o.value(QLatin1String("onionSkin")).toObject();
        a.view.onionSkin = m.boolean(onion, "on");
        a.view.onionBefore = static_cast<int>(m.integer(onion, "before", 0, 10));
        a.view.onionAfter = static_cast<int>(m.integer(onion, "after", 0, 10));
        a.view.onionOpacity = static_cast<int>(m.integer(onion, "opacity", 0, 100));
    }
    // Files from before each canvas had its own timeline open it for an animation.
    a.view.timelineShown = o.contains(QLatin1String("timelineShown")) ? m.boolean(o, "timelineShown") : a.isAnimation();
    for (const auto& id : o.value(QLatin1String("collapsedTracks")).toArray())  // none in files from before folding
        if (id.isDouble())
            a.view.collapsed.insert(id.toInt());
    QSet<int> soundIds;
    for (const auto& sv : o.value(QLatin1String("sounds")).toArray()) {
        const QJsonObject so = sv.toObject();
        SoundClip c;
        c.id = static_cast<int>(m.integer(so, "id", 1, 0x7FFFFFFF));
        c.name = so.value(QLatin1String("name")).toString();
        c.startBeat = static_cast<int>(m.integer(so, "startBeat", 0, 0x7FFFFFFF));
        c.seconds = m.real(so, "seconds");
        if (so.contains(QLatin1String("trimStart")))  // files from before clips could be trimmed have none
            c.trimStart = m.real(so, "trimStart");
        if (so.contains(QLatin1String("trimEnd")))
            c.trimEnd = m.real(so, "trimEnd");
        // Version 21 kept clips in rows of one sound lane: each row becomes a sound track (moveToSoundTracks).
        c.track = so.contains(QLatin1String("track")) ? static_cast<int>(m.integer(so, "track", 1, 0x7FFFFFFF))
                                                      : -1 - static_cast<int>(m.integer(so, "row", 0, 1000));
        if (so.contains(QLatin1String("muted")))
            c.muted = m.boolean(so, "muted");
        if (soundIds.contains(c.id) || c.id >= a.nextSoundId || c.seconds < 0.0 || !(c.trimStart >= 0.0) || !(c.trimEnd >= 0.0))
            m.fail(QStringLiteral("(sound clips)"));
        soundIds.insert(c.id);
        a.sounds.push_back(std::move(c));
    }
    const bool soundsHidden = o.contains(QLatin1String("soundsHidden")) && m.boolean(o, "soundsHidden");
    const bool videoHidden = o.contains(QLatin1String("videoHidden")) && m.boolean(o, "videoHidden");
    if (o.contains(QLatin1String("video"))) {
        const QJsonObject vo = o.value(QLatin1String("video")).toObject();
        VideoReference v;
        v.path = vo.value(QLatin1String("path")).toString();
        v.sourceSize = QSize(static_cast<int>(m.integer(vo, "width", 1, 100000)), static_cast<int>(m.integer(vo, "height", 1, 100000)));
        v.sourceFps = m.real(vo, "sourceFps");
        v.seconds = m.real(vo, "seconds");
        v.hasSound = m.boolean(vo, "hasSound");
        v.fps = m.real(vo, "fps");
        v.startBeat = static_cast<int>(m.integer(vo, "startBeat", 0, 0x7FFFFFFF));
        v.opacity = static_cast<int>(m.integer(vo, "opacity", 0, 100));
        v.lossless = m.boolean(vo, "lossless");
        if (v.path.isEmpty() || !(v.fps > 0.0) || v.seconds < 0.0)
            m.fail(QStringLiteral("(video)"));
        moveToSoundTracks(a, soundsHidden, videoHidden, true, older);
        olderVideo = olderVideoOf(a, older, v);
        return a;
    }
    moveToSoundTracks(a, soundsHidden, videoHidden, false, older);
    return a;
}

struct Manifest {
    DocumentContent content;
    bool hasSelection = false;
    // A recovery copy's saved files its frame references point into (kFrameRefChunk), as they were when it was written.
    struct ReferencedFile {
        QString path;
        qint64 size = 0;
        qint64 modified = 0;  // ms since the epoch
    };
    std::vector<ReferencedFile> referencedFiles;
    std::vector<std::vector<LayerNode>> heldShared;  // by track: a version 23 hidden track's shared layers (parseShared)
    QSet<int> strayTracks;  // the tracks whose stray layers are to be put away (ManifestReader)
    QStringList notes;  // what of the layers' styles was left out
};

// A file's patterns as its manifest lists them.
struct ListedPattern {
    QByteArray id;
    QSize size;
    qint64 bytes = 0;  // its chunk's payload
};

// Reads the pictures' chunks, which follow the manifest, for the manifest's layers to take.
using ReadPatterns = std::function<FileResult<Patterns>(const std::vector<ListedPattern>&)>;

std::vector<ListedPattern> listedPatterns(const QJsonObject& root, ManifestReader& m) {
    std::vector<ListedPattern> out;
    QSet<QByteArray> ids;
    for (const QJsonValue& v : root.value(QLatin1String("patterns")).toArray()) {
        const QJsonObject o = v.toObject();
        ListedPattern p;
        p.id = o.value(QLatin1String("id")).toString().toLatin1();
        p.size.setWidth(static_cast<int>(m.integer(o, "width", 1, PatternPicture::kMaxSide)));
        p.size.setHeight(static_cast<int>(m.integer(o, "height", 1, PatternPicture::kMaxSide)));
        p.bytes = m.integer(o, "bytes", 1, static_cast<qint64>(kMaxChunk));
        if (p.id.isEmpty() || ids.contains(p.id) || out.size() >= std::size_t(kMaxLayers))
            m.fail(QStringLiteral("(patterns)"));
        if (!m.ok)
            return {};
        ids.insert(p.id);
        out.push_back(std::move(p));
    }
    return out;
}

// A version 23 hidden track's shared layers, their pixels read, become the own layers of its frame at the playhead, at the
// bottom: showing the track again shows the same picture there.
void keepHeldShared(AnimationTrack& t, int beat, std::vector<LayerNode>& held) {
    if (held.empty() || t.frames.empty())
        return;
    FrameHandle& frame = t.frames[static_cast<std::size_t>(t.frameAtBeat(beat))].layers;
    FrameNodes own = frame ? *frame->read() : FrameNodes{};
    own.insert(own.begin(), std::make_move_iterator(held.begin()), std::make_move_iterator(held.end()));
    held.clear();
    frame = FrameLayers::make(std::move(own));
}

FileResult<Manifest> parseManifest(const QByteArray& compressed, std::uint32_t version, bool repairs, const ReadPatterns& readPatterns) {
    using R = FileResult<Manifest>;
    if (compressed.size() < 4)
        return R::failure(corrupt(QStringLiteral("(manifest)")));
    const auto* z = reinterpret_cast<const std::uint8_t*>(compressed.constData());
    const std::uint32_t claimed = (std::uint32_t(z[0]) << 24) | (std::uint32_t(z[1]) << 16) | (std::uint32_t(z[2]) << 8) | z[3];
    if (claimed > kMaxManifest)
        return R::failure(corrupt(QStringLiteral("(manifest size)")));
    const std::optional<QByteArray> json = io::unpackQCompressed(z, std::size_t(compressed.size()), kMaxManifest);
    if (!json)
        return R::failure(corrupt(QStringLiteral("(manifest)")));
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(*json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return R::failure(corrupt(QStringLiteral("(manifest)")));
    const QJsonObject root = doc.object();

    ManifestReader m;
    m.repairs = repairs;
    // Up to the largest side a canvas ever had (20000, in early versions), so that a canvas beyond today's limit says so.
    const int width = static_cast<int>(m.integer(root, "width", 1, kLargestEverCanvasSide));
    const int height = static_cast<int>(m.integer(root, "height", 1, kLargestEverCanvasSide));
    if (!m.ok)
        return R::failure(m.problem.isEmpty() ? corrupt({}) : FileError{FileError::Kind::Corrupt, m.problem});
    if (beyondCanvasLimit(QSize(width, height)))
        return R::failure(FileError::canvasTooLarge(QSize(width, height), false));

    Manifest out;
    out.content.state.layers = LayerStack(QSize(width, height));
    for (const QJsonValue& f : root.value(QLatin1String("referencedFiles")).toArray()) {
        const QJsonObject o = f.toObject();
        out.referencedFiles.push_back({o.value(QLatin1String("path")).toString(), static_cast<qint64>(o.value(QLatin1String("size")).toDouble()),
                                       static_cast<qint64>(o.value(QLatin1String("modified")).toDouble())});
    }
    const QJsonObject b = root.value(QLatin1String("background")).toObject();
    const auto mode = backgroundModeFromKey(b.value(QLatin1String("mode")).toString());
    const QColor color(b.value(QLatin1String("color")).toString());
    if (!mode || !color.isValid())
        m.fail(QStringLiteral("(canvas background)"));
    else
        out.content.state.background = {*mode, QColor(color.red(), color.green(), color.blue())};
    const QJsonValue r = root.value(QLatin1String("resolution"));
    if (!r.isDouble() || !(r.toDouble() >= file_limits::kLeastResolution && r.toDouble() <= file_limits::kMostResolution))
        m.fail(QStringLiteral("(resolution)"));
    else
        out.content.resolution = r.toDouble();
    const auto nextId = static_cast<std::uint32_t>(m.integer(root, "nextLayerId", 1, 0xFFFFFFFFLL));
    const auto current = static_cast<std::uint32_t>(m.integer(root, "currentLayer", 0, 0xFFFFFFFFLL));
    out.hasSelection = m.boolean(root, "hasSelection");
    if (root.contains(QLatin1String("view"))) {
        const QJsonObject v = root.value(QLatin1String("view")).toObject();
        ViewState view;
        view.zoom = m.real(v, "zoom");
        view.rotationDeg = m.real(v, "rotation");
        view.flipH = m.boolean(v, "flipH");
        view.pan = QPointF(m.real(v, "panX"), m.real(v, "panY"));
        if (view.zoom <= 0.0)
            m.fail(QStringLiteral("(view zoom)"));
        out.content.view = view;
    }
    if (!root.value(QLatin1String("layers")).isArray())
        m.fail(QStringLiteral("(layers)"));
    Patterns patterns;
    TreeBuilder builder{m, {}, 0, 0, nullptr, {}};
    if (version >= DoodleFormat::kStylesVersion) {
        out.content.state.globalLight = static_cast<int>(m.integer(root, "globalLight", -LayerStyles::kMostAngle, LayerStyles::kMostAngle));
        const std::vector<ListedPattern> listed = listedPatterns(root, m);
        if (m.ok) {
            FileResult<Patterns> read = readPatterns(listed);
            if (!read)
                return R::failure(read.error());
            patterns = std::move(read.value());
        }
        builder.patterns = &patterns;
    } else if (root.contains(QLatin1String("globalLight"))) {
        m.fail(QStringLiteral("(styles)"));  // no build wrote them there: the version itself is damaged
    }
    if (m.ok)
        builder.buildNodes(root.value(QLatin1String("layers")).toArray(), 0, out.content.state.layers.root().children);
    // With composites the stack may hold nothing of the canvas's own, every track being on a block; then no layer is current.
    const bool composites = holdsComposites(root.value(QLatin1String("animation")).toObject(), version);
    const bool nothingInStack = out.content.state.layers.root().children.empty();
    if (m.ok && nothingInStack && !composites)
        m.fail(QStringLiteral("(no layers)"));
    if (m.ok && composites && !root.contains(QLatin1String("animation")))
        m.fail(QStringLiteral("(composites)"));
    if (m.ok && root.contains(QLatin1String("animation")))
        out.content.state.animation =
            parseAnimation(root.value(QLatin1String("animation")), builder, m, out.heldShared, out.content.olderVideo, version);
    const std::vector<LayerNode>& stack = out.content.state.layers.root().children;
    const Animation& animation = out.content.state.animation;
    for (const AnimationTrack& t : animation.tracks)
        if (m.strayTracks.contains(t.id) && !strayLayersWhole(stack, animation.tracks, t))
            m.fail(QStringLiteral("(animation track %1)").arg(t.name));
    const bool noneCurrent = nothingInStack || (repairs && current == 0 && allTracksEnded(animation.tracks, animation.beat));
    if (m.ok && (nextId <= builder.maxId || !(noneCurrent ? current == 0 : builder.ids.contains(current))))
        m.fail(QStringLiteral("(layer ids)"));
    // Every layer of the stack is some track's: one of none would be taken for a block's.
    const auto unowned = [&](const LayerNode& n) { return out.content.state.animation.trackOfLayer(n.props.id) < 0; };
    if (m.ok && composites && std::ranges::any_of(out.content.state.layers.root().children, unowned))
        m.fail(QStringLiteral("(track layers)"));
    if (m.ok && composites && nextId > animation_ops::kFirstCopyId)  // the ids past it are the block copies' in the stack
        m.fail(QStringLiteral("(layer ids)"));
    if (!m.ok)
        return R::failure(FileError{FileError::Kind::Corrupt, m.problem});
    out.strayTracks = m.strayTracks;
    out.notes = builder.notes;
    out.content.state.layers.setNextIdValue(nextId);
    out.content.state.current = LayerId(current);
    return out;
}

// A pattern from its chunk's bytes, head and checksum included; null when any of them is wrong.
std::shared_ptr<const PatternPicture> patternFrom(const QByteArray& chunk, const ListedPattern& listed) {
    ByteReader r(chunk, ByteOrder::Little);
    const bool named = std::memcmp(r.span(4), kPatternChunk, 4) == 0;
    const bool measured = r.u64() == std::uint64_t(listed.bytes);
    const QByteArray payload = chunk.mid(kChunkHeadBytes, listed.bytes);
    r.span(std::size_t(listed.bytes));
    if (!named || !measured || r.u32() != chunkCrc(kPatternChunk, payload))
        return nullptr;
    const qsizetype row = listed.size.width() * kPatternPixelBytes, all = row * listed.size.height();
    const std::optional<QByteArray> pixels =
        io::unpackQCompressed(reinterpret_cast<const std::uint8_t*>(payload.constData()), std::size_t(payload.size()), std::size_t(all));
    if (!pixels || pixels->size() != all)
        return nullptr;
    QImage image(listed.size, QImage::Format_RGBA8888);
    for (int y = 0; y < image.height(); ++y)
        std::memcpy(image.scanLine(y), pixels->constData() + y * row, std::size_t(row));
    auto picture = PatternPicture::make({}, image);
    return picture->id == listed.id ? picture : nullptr;
}

// The patterns' chunks, stepped over by the lengths the manifest gives, never their own: a damaged one leaves the reading of the paint
// after it where it should be, and is only left out.
FileResult<Patterns> readPatternChunks(QIODevice& device, const std::vector<ListedPattern>& listed, file_limits::DecodeBudget& budget) {
    using R = FileResult<Patterns>;
    Patterns out;
    for (const ListedPattern& p : listed) {
        if (!budget.take(p.size.width() * std::int64_t{kPatternPixelBytes} * p.size.height()))
            return R::failure({FileError::Kind::TooLarge, QStringLiteral("(patterns)")});
        const auto chunk = readExact(device, std::uint64_t(kChunkHeadBytes + p.bytes + kChunkCrcBytes));
        if (!chunk)
            return R::failure(chunk.error());
        out.emplace(p.id, patternFrom(chunk.value(), p));
    }
    return out;
}

// Set on the thread reading a recovery copy back to check it (checkReadBack). Kept by the thread, as the frames read back reach the
// decoding through their loader (FrameLayers::peek), the same one that frames opened on demand use on other threads.
// - Its tiles are decoded giving way to a stroke being painted (parallelForGivingWay), as the copy's writing does, since the copy is
//   made in the background while the painter works. Save, which the painter waits for, and opening use every core.
// - A frame it can't read isn't told to the painter: a save replaced the file the copy points into since it was written, so the copy is
//   refused, while the canvas's own frames read from the new file.
thread_local bool t_checkingCopy = false;

template <typename F> void decodeEach(int n, F&& f) {
    if (t_checkingCopy)
        parallelForGivingWay(n, std::forward<F>(f));
    else
        parallelFor(n, std::forward<F>(f));
}

FileResult<> readLayerChunk(const Chunk& chunk, LayerNode& layer, file_limits::DecodeBudget& budget, TileSource* source = nullptr,
                            qint64 payloadAt = 0) {
    ByteReader r(chunk.payload, ByteOrder::Little);
    const std::uint32_t id = r.u32();
    const std::uint32_t count = r.u32();
    if (!r.ok() || id != layer.props.id.value())
        return FileResult<>::failure(corrupt(QStringLiteral("(layer chunk does not match the layer list)")));
    // A layer can hold pixels past the canvas's edge. Each tile is listed with its column, row and length (4 bytes each), so the
    // count can't be more than the bytes left hold: what is set aside for the list is then no more than the file's size.
    constexpr std::size_t kTileEntryBytes = 12;
    const QRect tileArea = layer.pixels.tileRange(layer.pixels.paintArea());
    if (count > std::size_t(tileArea.width()) * std::size_t(tileArea.height()) || count > r.remaining() / kTileEntryBytes)
        return FileResult<>::failure(corrupt(QStringLiteral("(too many tiles in layer \"%1\")").arg(layer.props.name)));
    if (!budget.take(std::int64_t{count} * std::int64_t{sizeof(Tile)}))
        return FileResult<>::failure({FileError::Kind::TooLarge, QStringLiteral("(layer \"%1\")").arg(layer.props.name)});

    struct Pending {
        int tx, ty;
        const std::uint8_t* blob;
        std::size_t size;
        qint64 at;  // the blob's place in the file
    };
    struct Pointing {
        int tx, ty;
        qint64 target;
        std::uint32_t length;
    };
    std::vector<Pending> pending;
    std::vector<Pointing> pointing;
    pending.reserve(count);
    const auto damaged = [&layer] { return FileResult<>::failure(corrupt(QStringLiteral("(tile data of layer \"%1\")").arg(layer.props.name))); };
    std::unordered_set<TileCoord, TileCoordHash> seen;
    for (std::uint32_t i = 0; i < count; ++i) {
        const int tx = r.i32(), ty = r.i32();
        const std::uint32_t length = r.u32();
        const std::uint8_t* blob = r.span(length);
        if (!r.ok())
            return FileResult<>::failure(corrupt(QStringLiteral("(tile list of layer \"%1\")").arg(layer.props.name)));
        if (!tileArea.contains(tx, ty) || !seen.insert({tx, ty}).second)
            return FileResult<>::failure(corrupt(QStringLiteral("(tile position in layer \"%1\")").arg(layer.props.name)));
        const qint64 at = payloadAt + qint64(blob - reinterpret_cast<const std::uint8_t*>(chunk.payload.constData()));
        if (length >= 1 && static_cast<Codec>(blob[0]) == Codec::SameAs) {
            if (!source || !source->allowed || length != std::uint32_t(kSameAsBytes))
                return damaged();
            ByteReader target(blob + 1, std::size_t(kSameAsBytes - 1), ByteOrder::Little);
            const auto targetAt = static_cast<qint64>(target.u64());
            const std::uint32_t targetLength = target.u32();
            // Inside the file and wholly before this blob: never itself, never ahead, so never a loop.
            if (targetLength < 1 || qint64(targetLength) > kLongestBlob || targetAt < qint64(sizeof(std::uint32_t)) ||
                targetAt > at - qint64(targetLength) || targetAt + qint64(targetLength) > source->fileSize)
                return damaged();
            pointing.push_back({tx, ty, targetAt, targetLength});
            continue;
        }
        pending.push_back({tx, ty, blob, length, at});
    }
    if (!r.atEnd())
        return FileResult<>::failure(corrupt(QStringLiteral("(extra data in layer \"%1\")").arg(layer.props.name)));

    std::vector<TilePtr> tiles(pending.size());  // none where a tile is empty
    std::atomic<bool> bad{false};
    decodeEach(static_cast<int>(pending.size()), [&](int i) {
        if (bad.load(std::memory_order_relaxed))
            return;
        const Pending& p = pending[static_cast<std::size_t>(i)];
        auto tile = std::make_shared<Tile>();
        if (!decodeValues(p.blob, p.size, 4, tile->px.data(), source && source->splitTiles, source && source->modelledTiles))
            bad = true;
        else if (isAllZero(*tile))
            budget.giveBack(sizeof(Tile));
        else
            tiles[static_cast<std::size_t>(i)] = budget.kept(std::move(tile));
    });
    if (bad)
        return damaged();
    if (source)
        for (std::size_t i = 0; i < pending.size(); ++i)
            source->decoded[pending[i].at] = {std::uint32_t(pending[i].size), tiles[i]};
    for (std::size_t i = 0; i < pending.size(); ++i)
        if (tiles[i])
            layer.pixels.setTile(pending[i].tx, pending[i].ty, std::move(tiles[i]));
    // A SameAs takes the tile its target decoded to: one read here, or read from the file now.
    // Targets this reading hasn't decoded (in other frames' chunks, for a frame read on demand) are read from the file: each must be
    // a blob, its length written just before it as the tile list writes it, not a SameAs, and decode in exactly that length.
    // Decoded on several threads, as a chunk's own tiles are.
    std::vector<std::pair<qint64, std::uint32_t>> fetch;
    for (const Pointing& p : pointing)
        if (!source->decoded.contains(p.target) &&
            std::ranges::find(fetch, std::make_pair(p.target, p.length)) == fetch.end())
            fetch.emplace_back(p.target, p.length);
    std::vector<QByteArray> fetched(fetch.size());
    for (std::size_t i = 0; i < fetch.size(); ++i) {
        const auto [target, length] = fetch[i];
        constexpr qint64 kLengthBytes = sizeof(std::uint32_t);
        std::optional<QByteArray> bytes = source->fetch ? source->fetch(target - kLengthBytes, qint64(length) + kLengthBytes) : std::nullopt;
        if (!bytes || bytes->size() != qsizetype(length) + kLengthBytes ||
            ByteReader(*bytes, ByteOrder::Little).u32() != length || static_cast<Codec>(std::uint8_t(bytes->at(kLengthBytes))) == Codec::SameAs)
            return damaged();
        fetched[i] = bytes->mid(kLengthBytes);
    }
    std::vector<std::shared_ptr<Tile>> fresh(fetch.size());
    decodeEach(static_cast<int>(fetch.size()), [&](int i) {
        if (bad.load(std::memory_order_relaxed))
            return;
        auto tile = std::make_shared<Tile>();
        const QByteArray& bytes = fetched[std::size_t(i)];
        if (decodeValues(reinterpret_cast<const std::uint8_t*>(bytes.constData()), std::size_t(bytes.size()), 4, tile->px.data(),
                         source->splitTiles, source->modelledTiles))
            fresh[std::size_t(i)] = std::move(tile);
        else
            bad = true;
    });
    if (bad)
        return damaged();
    // Each SameAs took sizeof(Tile) of the budget: kept for a tile decoded now (DecodeBudget::kept), given back for the rest.
    std::int64_t kept = 0;
    for (std::size_t i = 0; i < fetch.size(); ++i) {
        TilePtr tile;
        if (!isAllZero(*fresh[i])) {
            tile = budget.kept(std::move(fresh[i]));
            ++kept;
        }
        source->decoded.emplace(fetch[i].first, std::make_pair(fetch[i].second, std::move(tile)));
    }
    budget.giveBack(std::int64_t(sizeof(Tile)) * (std::int64_t(pointing.size()) - kept));
    for (const Pointing& p : pointing) {
        const auto found = source->decoded.find(p.target);
        if (found->second.first != p.length)
            return damaged();
        if (found->second.second)
            layer.pixels.setTile(p.tx, p.ty, found->second.second);
    }
    return {};
}

// The bytes a tile's entry takes at least: its place (two i32) and its kind (u8).
constexpr std::size_t kLeastCoverageEntry = 2 * sizeof(std::int32_t) + sizeof(std::uint8_t);
// The bytes, about, a shared full tile's entry in a mask's list of tiles takes (its place, its pointer, the map's own node):
// charged to the decode budget for each past the canvas, where a file holds as many as the painting's reach, not the canvas's.
constexpr std::int64_t kTileEntryBytes = 64;

// A selection's or a layer mask's tiles. With offCanvas (a layer mask in a kOffCanvasMaskVersion file) they may lie past the
// canvas, as far as a layer mask keeps them; otherwise what lies past it is 0.
FileResult<SelectionMask> readCoverage(ByteReader& r, const QSize& size, file_limits::DecodeBudget& budget, const QString& what,
                                       bool offCanvas = false) {
    using R = FileResult<SelectionMask>;
    SelectionMask mask(size);
    if (offCanvas)
        mask.keepOffCanvas();
    const std::uint32_t count = r.u32();
    const std::size_t most = offCanvas ? r.remaining() / kLeastCoverageEntry : std::size_t(mask.tilesX()) * std::size_t(mask.tilesY());
    if (!r.ok() || count > most)
        return R::failure(corrupt(QStringLiteral("(%1 tile count)").arg(what)));
    const QRect places = mask.tileRange(mask.area());
    struct Pending {
        int tx, ty;
        const std::uint8_t* blob;  // null: fully selected
        std::size_t size;
    };
    std::vector<Pending> pending;
    std::unordered_set<TileCoord, TileCoordHash> seen;
    for (std::uint32_t i = 0; i < count; ++i) {
        const int tx = r.i32(), ty = r.i32();
        const std::uint8_t kind = r.u8();
        const std::uint8_t* blob = nullptr;
        std::size_t length = 0;
        if (kind == 0) {
            length = r.u32();
            blob = r.span(length);
        } else if (kind != 1) {
            return R::failure(corrupt(QStringLiteral("(%1 tile kind)").arg(what)));
        }
        if (!r.ok())
            return R::failure(corrupt(QStringLiteral("(%1 tile list)").arg(what)));
        if (!places.contains(tx, ty) || !seen.insert({tx, ty}).second)
            return R::failure(corrupt(QStringLiteral("(%1 tile position)").arg(what)));
        // A full tile is the one they all share, except on the edge of its area; past the canvas its entry in the list counts.
        const bool pastCanvas = !mask.rect().intersects(SelectionMask::tileRect(tx, ty));
        const std::int64_t takes = blob || mask.isEdgeTile(tx, ty) ? std::int64_t{sizeof(SelectionTile)} : pastCanvas ? kTileEntryBytes : 0;
        if (takes > 0 && !budget.take(takes))
            return R::failure({FileError::Kind::TooLarge, QStringLiteral("(%1)").arg(what)});
        pending.push_back({tx, ty, blob, length});
    }
    if (!r.atEnd())
        return R::failure(corrupt(QStringLiteral("(extra data in %1)").arg(what)));

    std::vector<std::shared_ptr<SelectionTile>> tiles(pending.size());
    std::atomic<bool> bad{false};
    decodeEach(static_cast<int>(pending.size()), [&](int i) {
        const Pending& p = pending[static_cast<std::size_t>(i)];
        if (!p.blob)
            return;
        auto tile = std::make_shared<SelectionTile>();
        if (!decodeValues(p.blob, p.size, 1, tile->v.data())) {
            bad = true;
            return;
        }
        // Coverage outside its area is always 0.
        const QRect inside = TileCoord{p.tx, p.ty}.pixelRect().intersected(mask.area());
        for (int y = 0; y < SelectionTile::kSize; ++y)
            for (int x = 0; x < SelectionTile::kSize; ++x) {
                const bool in = inside.contains(p.tx * SelectionTile::kSize + x, p.ty * SelectionTile::kSize + y);
                std::uint16_t& v = tile->v[static_cast<std::size_t>(y * SelectionTile::kSize + x)];
                v = in ? std::min<std::uint16_t>(v, SelectionMask::kOne) : 0;
            }
        tiles[static_cast<std::size_t>(i)] = std::move(tile);
    });
    if (bad)
        return R::failure(corrupt(QStringLiteral("(%1 tile data)").arg(what)));
    for (std::size_t i = 0; i < pending.size(); ++i) {
        if (pending[i].blob)
            mask.setTile(pending[i].tx, pending[i].ty, std::move(tiles[i]));
        else
            mask.setUniform(pending[i].tx, pending[i].ty, SelectionMask::kOne);
    }
    mask.squeeze();
    return mask;
}

FileResult<SelectionMask> readSelectionChunk(const Chunk& chunk, const QSize& size, file_limits::DecodeBudget& budget) {
    ByteReader r(chunk.payload, ByteOrder::Little);
    auto mask = readCoverage(r, size, budget, QStringLiteral("the selection"));
    if (mask && mask.value().isEmpty())
        return FileResult<SelectionMask>::failure(corrupt(QStringLiteral("(the selection is empty)")));
    return mask;
}

// A layer mask: the layer's id, then its tiles. Unlike a selection it may be empty (it hides the whole layer).
FileResult<> readMaskChunk(const Chunk& chunk, LayerNode& layer, const QSize& size, file_limits::DecodeBudget& budget, bool offCanvas) {
    ByteReader r(chunk.payload, ByteOrder::Little);
    if (r.u32() != layer.props.id.value() || !r.ok())
        return FileResult<>::failure(corrupt(QStringLiteral("(mask chunk does not match the layer list)")));
    auto mask = readCoverage(r, size, budget, QStringLiteral("the mask of layer \"%1\"").arg(layer.props.name), offCanvas);
    if (!mask)
        return FileResult<>::failure(mask.error());
    layer.mask = mask.value();
    layer.mask->keepOffCanvas();  // from here on, whatever the file's version
    if (!offCanvas)
        showPaintPastCanvas(*layer.mask, layer);  // written when masks ended at the canvas: its paint past it showed, and still does
    return {};
}
}

namespace doodle_file {

bool writeChunk(QIODevice& device, const char type[4], const QByteArray& payload) {
    return doodlebold::writeChunk(device, type, payload);
}

FileResult<Chunk> readChunk(QIODevice& device) {
    return doodlebold::readChunk(device);
}

}

namespace {

DoodleFormat::SaveFaults& saveFaults() {
    static DoodleFormat::SaveFaults faults;
    return faults;
}

// Whether saved files are held open for their frames (kHoldsSavedFiles), but where a test has them closed.
bool holdsSavedFiles() {
    return DoodleFormat::kHoldsSavedFiles && !saveFaults().closesFiles;
}

}

// A .doodle file frames are read from later: the one a canvas was opened from (opening on demand), or saved to
// (saveKeepingFrames), as it was then. Held open where DoodleFormat::kHoldsSavedFiles says, so it stays readable however its path
// changes. A read checks the file is still as it was (its size and modification time, of the held file itself where held), and waits while
// a save replaces a file (io::FileReading).
class SavedFile {
public:
    static std::shared_ptr<SavedFile> open(const QString& path) {
        const io::FileReading reading;
        auto file = std::make_shared<SavedFile>();
        file->m_path = path;
        file->m_key = io::pathKey(path);
        QFile perRead(path);
        QFile* in = &perRead;
        if (holdsSavedFiles()) {
            file->m_held = std::make_unique<QFile>(path);
            in = file->m_held.get();
        }
        if (!in->open(QIODevice::ReadOnly))
            return nullptr;
        file->m_size = in->size();
        file->m_modified = in->fileTime(QFileDevice::FileModificationTime);
        // Its version, from the header: whether its tiles may point at each other (Codec::SameAs).
        constexpr qint64 kVersionBytes = 4;
        if (!in->seek(kVersionOffset))
            return nullptr;
        const QByteArray version = in->read(kVersionBytes);
        if (version.size() != kVersionBytes)
            return nullptr;
        file->m_version = ByteReader(version, ByteOrder::Little).u32();
        return file;
    }

    // The bytes from `at` to `end`; nothing if the file has changed or gone since it was opened.
    std::optional<QByteArray> read(qint64 at, qint64 end) {
        const io::FileReading reading;
        const std::scoped_lock lock(m_mutex);  // one seek and read at a time on the held file
        QFile perRead(m_path);
        QFile* in = opened(perRead);
        if (!in || !in->seek(at))
            return std::nullopt;
        QByteArray bytes = in->read(end - at);
        if (bytes.size() != end - at)
            return std::nullopt;
        return bytes;
    }

    // The CRCs of the chunks from `at` to `end`, read from their trailers; nothing if the file has changed or gone, or the range
    // isn't whole chunks.
    std::optional<std::vector<std::uint32_t>> chunkCrcs(qint64 at, qint64 end) {
        const io::FileReading reading;
        const std::scoped_lock lock(m_mutex);
        QFile perRead(m_path);
        QFile* in = opened(perRead);
        if (!in)
            return std::nullopt;
        std::vector<std::uint32_t> crcs;
        for (qint64 pos = at; pos < end;) {
            if (!in->seek(pos))
                return std::nullopt;
            const QByteArray head = in->read(qint64(kChunkHeadBytes));
            if (head.size() != qint64(kChunkHeadBytes))
                return std::nullopt;
            ByteReader h(head, ByteOrder::Little);
            h.span(4);
            const std::uint64_t length = h.u64();
            if (length > kMaxChunk || !in->seek(pos + qint64(kChunkHeadBytes) + qint64(length)))
                return std::nullopt;
            const QByteArray crc = in->read(qint64(kChunkCrcBytes));
            if (crc.size() != qint64(kChunkCrcBytes))
                return std::nullopt;
            crcs.push_back(ByteReader(crc, ByteOrder::Little).u32());
            pos += qint64(kChunkHeadBytes) + qint64(length) + qint64(kChunkCrcBytes);
        }
        return crcs;
    }

    qint64 size() const { return m_size; }
    const QDateTime& modified() const { return m_modified; }
    std::uint32_t version() const { return m_version; }
    // How many frames were given it as their copy (opened from it, saved to it, or pointed into by a restored recovery copy).
    void addFrame() { ++m_frames; }
    int frames() const { return m_frames.load(); }

    const QString& path() const { return m_path; }
    const QString& key() const { return m_key; }  // io::pathKey, worked out once for all its frames

private:
    // The file to read, if it is still as it was: the held one, or `perRead` opened now. Under m_mutex.
    QFile* opened(QFile& perRead) {
        if (QFile* held = m_held.get())
            return held->size() == m_size && held->fileTime(QFileDevice::FileModificationTime) == m_modified ? held : nullptr;
        const QFileInfo now(m_path);
        // Opened for each read and closed after: saving over it, on Windows too, finds it free.
        if (now.size() != m_size || now.lastModified() != m_modified || !perRead.open(QIODevice::ReadOnly))
            return nullptr;
        return &perRead;
    }

    QString m_path;
    QString m_key;
    qint64 m_size = 0;
    QDateTime m_modified;
    std::uint32_t m_version = 0;
    std::mutex m_mutex;
    std::unique_ptr<QFile> m_held;
    std::atomic<int> m_frames{0};
};

// Where a frame's pixels are in a saved file: its chunks from `at` to `end`, and their CRCs, so a recovery copy can point there
// (kFrameRefChunk) and a restore can tell the file is still the one pointed at.
struct FrameFileRef {
    std::shared_ptr<SavedFile> file;
    qint64 at = 0;
    qint64 end = 0;
    std::vector<std::uint32_t> crcs;
};

namespace {

// The file a canvas is being read from, to read its frames from later: none for anything but a file on disk (read whole).
std::shared_ptr<SavedFile> savedFileOf(QIODevice& device) {
    const auto* file = qobject_cast<const QFile*>(&device);
    if (!file || file->fileName().isEmpty() || device.isSequential())
        return nullptr;
    return SavedFile::open(QFileInfo(file->fileName()).absoluteFilePath());
}

// A frame written by writeCanvas: its handle, and where its pixels' chunks are in the file.
struct WrittenFrame {
    FrameHandle handle;
    qint64 at = 0;
    qint64 end = 0;
};

// A save's read-back compares each layer as it is read (ReadCheck): false where it differs from the layer written.
using CompareLayer = std::function<bool(LayerNode& read)>;

std::optional<FileError> readPixelsOf(QIODevice& device, std::vector<LayerNode>& nodes, QSize canvas, file_limits::DecodeBudget& budget,
                                      TileSource* source = nullptr, const CompareLayer* compare = nullptr);

// The frames whose copy is each file (opened from it, or saved to it), by its one name whatever path it was opened or saved by
// (io::pathKey: a file opened as WALKAN~1.DOO and saved over by its long name has the same frames), for a save over it to read first where
// files aren't held open: those of every canvas, the undo steps' too.
std::mutex s_waitingMutex;
std::map<QString, std::vector<std::weak_ptr<const FrameLayers>>> s_waiting;  // under s_waitingMutex

void noteWaiting(const SavedFile& file, const FrameHandle& handle) {
    if (t_checkingCopy)  // gone once compared; a save meanwhile would read them all, and tell the painter of any it finds replaced
        return;
    if (const std::shared_ptr<const FrameFileRef> ref = handle->fileRef())
        ref->file->addFrame();
    const std::scoped_lock lock(s_waitingMutex);
    std::vector<std::weak_ptr<const FrameLayers>>& list = s_waiting[file.key()];
    std::erase_if(list, [](const auto& h) { return h.expired(); });
    list.push_back(handle);
}

// Every frame whose copy is `path` read into the frame store, no faster than it packs, so the file can be written over, moved or
// deleted (where it isn't held open). Saving the canvas over it then makes the new file their copy again. Those in `written`, which
// a save over the file is about to write (copied or packed, while the old file is still there: saveSafely replaces it only once the
// new one is whole), are left as they are, waiting still, so a save that fails leaves them reading from the old file.
void readWaitingFrames(const QString& path, const std::unordered_set<const FrameLayers*>& written = {}) {
    std::vector<FrameHandle> handles;
    {
        const QString key = io::pathKey(path);
        const std::scoped_lock lock(s_waitingMutex);
        const auto found = s_waiting.find(key);
        if (found == s_waiting.end())
            return;
        std::vector<std::weak_ptr<const FrameLayers>> kept;
        for (const auto& weak : found->second)
            if (FrameHandle handle = weak.lock()) {
                if (written.contains(handle.get()))
                    kept.push_back(weak);
                else
                    handles.push_back(std::move(handle));
            }
        if (kept.empty())
            s_waiting.erase(found);
        else
            found->second = std::move(kept);
    }
    const std::shared_ptr<FrameStore> store = FrameStore::shared();
    for (const FrameHandle& handle : handles) {
        const FrameLease held = handle->read();
        handle->dropFile();  // packed into the store now, while held in memory
        if (store)
            store->waitForJobsAtMost(FrameStore::kJobsAhead);
    }
}

// The share of a replaced file's frames, at most, that are read into the frame store after a save over it (releaseReplaced): a
// quarter. Below it, the few frames only undo steps hold cost their own size in the store instead of the whole old file on disk
// (an edit of one frame of a minute of 1080p video and a save kept about 4.5 GB, deleted but held open: storage bench, round
// after round). Above it, as for the undo of an edit of every frame, the old file is kept: it is the most compact copy there is,
// and reading most of it into the store would make the save take about as long again.
constexpr double kCopyOutShare = 0.25;

// After a save made `current` where files are held open: the frames that still read from a version it replaced (an undo step's
// only) keep that whole file on disk, deleted from its folder. When they are a small share of it they are read into the store,
// and the old file goes with the last of them.
void releaseReplaced(const std::shared_ptr<SavedFile>& current) {
    std::map<const SavedFile*, std::vector<FrameHandle>> pinning;
    {
        const std::scoped_lock lock(s_waitingMutex);
        const auto found = s_waiting.find(current->key());
        if (found == s_waiting.end())
            return;
        std::erase_if(found->second, [](const auto& h) { return h.expired(); });
        for (const auto& weak : found->second)
            if (FrameHandle handle = weak.lock())
                if (const std::shared_ptr<const FrameFileRef> ref = handle->fileRef(); ref && ref->file != current)
                    pinning[ref->file.get()].push_back(std::move(handle));
    }
    const std::shared_ptr<FrameStore> store = FrameStore::shared();
    for (const auto& [file, handles] : pinning) {
        if (double(handles.size()) > kCopyOutShare * double(file->frames()))
            continue;
        for (const FrameHandle& handle : handles) {
            const FrameLease held = handle->read();
            handle->dropFile();  // packed into the store while held: the old file no longer its copy
            if (store)
                store->waitForJobsAtMost(FrameStore::kJobsAhead);
        }
    }
}

// Reads a frame from the file that is its copy: its chunks from `at` to `end`, decoded once read. Nothing if the file has changed
// since, or is gone where it isn't held (the frame shows what it can, and is never saved as if whole: FrameLayers::damaged).
FrameLayers::Loader loaderOf(const std::shared_ptr<SavedFile>& file, qint64 at, qint64 end, QSize canvas) {
    return [file, at, end, canvas](const FrameNodes& outline) -> std::optional<FrameNodes> {
        const auto unreadable = [&file]() -> std::optional<FrameNodes> {
            if (const std::shared_ptr<FrameStore> store = FrameStore::shared(); store && !t_checkingCopy)
                store->tellFileUnreadable(file->path());
            return std::nullopt;
        };
        std::optional<QByteArray> bytes = file->read(at, end);
        if (!bytes)
            return unreadable();
        QBuffer in(&*bytes);
        if (!in.open(QIODevice::ReadOnly))
            return unreadable();
        FrameNodes nodes = outline;
        file_limits::DecodeBudget budget;
        TileSource source = tilesOf(file->version());
        source.base = at;
        source.fileSize = file->size();
        source.fetch = [&file](qint64 target, qint64 length) { return file->read(target, target + length); };
        if (readPixelsOf(in, nodes, canvas, budget, &source))
            return unreadable();
        return nodes;
    };
}

// The pixels of a list of layers: LAYR (and LMSK) per raster layer in list order, then the folders' masks. With `compare`, each
// layer is compared once its pixels and mask are read (a folder once its mask is), and then let go: its pixels and mask left empty,
// and the tiles kept for SameAs blobs to point at, and to share, forgotten (a later SameAs reads its target from the file again, as
// a frame read on demand does), so the reading holds one layer at a time.
std::optional<FileError> readPixelsOf(QIODevice& device, std::vector<LayerNode>& nodes, QSize canvas, file_limits::DecodeBudget& budget,
                                      TileSource* source, const CompareLayer* compare) {
    const auto comparedAndLetGo = [&](LayerNode& n) {
        if (!compare)
            return true;
        if (!(*compare)(n))
            return false;
        if (!n.isFolder())
            n.pixels = TiledImage(canvas);
        if (n.mask)
            n.mask = SelectionMask(canvas);
        if (source)
            source->decoded.clear();
        budget.forgetKept();
        return true;
    };
    const auto unlike = [] { return corrupt(QStringLiteral("(a layer read back unlike the layer written)")); };
    std::unordered_map<LayerId, LayerNode*> byId;
    std::vector<LayerNode*> rasters;
    const auto walk = [&](auto&& self, std::vector<LayerNode>& list) -> void {
        for (LayerNode& n : list) {
            byId[n.props.id] = &n;
            if (n.isFolder()) {
                self(self, n.children);
            } else {
                n.pixels = TiledImage(canvas);
                rasters.push_back(&n);
            }
        }
    };
    walk(walk, nodes);
    for (LayerNode* layer : rasters) {
        const qint64 payloadAt = (source ? source->base : 0) + device.pos() + kChunkHeadBytes;
        auto chunk = readChunk(device);
        if (!chunk)
            return chunk.error();
        if (!chunk.value().is(kLayerChunk))
            return corrupt(QStringLiteral("(layer \"%1\" has no pixel data)").arg(layer->props.name));
        if (auto done = readLayerChunk(chunk.value(), *layer, budget, source, payloadAt); !done)
            return done.error();
        if (layer->mask) {
            auto maskChunk = readChunk(device);
            if (!maskChunk)
                return maskChunk.error();
            if (!maskChunk.value().is(kMaskChunk))
                return corrupt(QStringLiteral("(the mask of layer \"%1\" is missing)").arg(layer->props.name));
            if (auto done = readMaskChunk(maskChunk.value(), *layer, canvas, budget, source && source->offCanvasMasks); !done)
                return done.error();
        }
        if (!comparedAndLetGo(*layer))
            return unlike();
    }
    LayerNode holder;
    holder.children = nodes;  // only to list the masked folders, in order
    for (const LayerNode* f : maskedFolders(holder)) {
        LayerNode& folder = *byId.at(f->props.id);
        auto maskChunk = readChunk(device);
        if (!maskChunk)
            return maskChunk.error();
        if (!maskChunk.value().is(kMaskChunk))
            return corrupt(QStringLiteral("(the mask of folder \"%1\" is missing)").arg(folder.props.name));
        if (auto done = readMaskChunk(maskChunk.value(), folder, canvas, budget, source && source->offCanvasMasks); !done)
            return done.error();
        if (!comparedAndLetGo(folder))
            return unlike();
    }
    return std::nullopt;
}

// How many chunks a list of layers' pixels take (readPixelsOf): one LAYR a raster layer, one LMSK for each with a mask, one for
// each masked folder.
int pixelChunksOf(const std::vector<LayerNode>& nodes) {
    int count = 0;
    const auto walk = [&count](const auto& self, const std::vector<LayerNode>& list) -> void {
        for (const LayerNode& n : list) {
            count += n.isFolder() ? (n.mask ? 1 : 0) : (n.mask ? 2 : 1);
            if (n.isFolder())
                self(self, n.children);
        }
    };
    walk(walk, nodes);
    return count;
}

// A frame's pixel chunks stepped over (skipChunks): whether a LAYR among them lists any tile, and their CRCs.
struct SkippedChunks {
    bool drawn = false;
    std::vector<std::uint32_t> crcs;
};

// Steps over `count` chunks without reading their payloads (a frame opened on demand), reading only their heads and CRCs.
FileResult<SkippedChunks> skipChunks(QIODevice& device, int count) {
    constexpr std::uint64_t kEmptyLayerPayload = 8;  // id and tile count, both 32-bit
    SkippedChunks out;
    for (int i = 0; i < count; ++i) {
        auto head = readExact(device, std::uint64_t(kChunkHeadBytes));
        if (!head)
            return FileResult<SkippedChunks>::failure(head.error());
        ByteReader h(head.value(), ByteOrder::Little);
        const char* type = reinterpret_cast<const char*>(h.span(4));
        const std::uint64_t length = h.u64();
        if (length > kMaxChunk || !device.seek(device.pos() + qint64(length)))
            return FileResult<SkippedChunks>::failure(corrupt(QStringLiteral("(chunk length)")));
        auto crc = readExact(device, std::uint64_t(kChunkCrcBytes));
        if (!crc)
            return FileResult<SkippedChunks>::failure(crc.error());
        out.crcs.push_back(ByteReader(crc.value(), ByteOrder::Little).u32());
        out.drawn = out.drawn || (std::memcmp(type, kLayerChunk, 4) == 0 && length > kEmptyLayerPayload);
    }
    return out;
}

}

namespace {

// The header's version made `to` (kEightBitVersion, kSharedTilesVersion), the device left at its end.
bool markVersion(QIODevice& device, std::uint32_t to) {
    const qint64 end = device.pos();
    ByteWriter version(ByteOrder::Little);
    version.u32(to);
    return device.seek(kVersionOffset) && writeAll(device, version.data().constData(), version.data().size()) && device.seek(end);
}

}

void DoodleFormat::readFramesWaitingIn(const QString& path) {
    readWaitingFrames(path);
}

bool DoodleFormat::recognizes(QIODevice& device) const {
    const QByteArray head = device.read(static_cast<qint64>(kMagic.size()));
    return head.size() == static_cast<qint64>(kMagic.size()) && isOurMagic(head.constData());
}

namespace {

// Whether a layer's mask needs kOffCanvasMaskVersion: it holds something past the canvas, or its layer paints there, where a
// reader of an earlier version would make it show.
bool maskNeedsOffCanvas(const LayerNode& n, const QSize& canvas) {
    return n.mask && (n.mask->holdsOffCanvas() || !paintPastCanvas(n, canvas).isEmpty());
}

bool masksNeedOffCanvas(const std::vector<LayerNode>& nodes, const QSize& canvas) {
    return std::ranges::any_of(nodes, [&](const LayerNode& n) {
        return maskNeedsOffCanvas(n, canvas) || (n.isFolder() && masksNeedOffCanvas(n.children, canvas));
    });
}

// Save and Save As of a frame unchanged since the file it was opened from or last saved to (storage item 1's reference): its pixel
// chunks are copied from there, its tiles' blobs byte for byte, instead of read and packed again. Packing is most of a save's time
// (a minute of 1080p video took about 90 s, every save). Nothing is copied that couldn't be verified: the file must still be as it
// was (size and time, and every chunk whole with the CRC its reference recorded), of a version whose chunks this build writes, and
// the frame must decode from those bytes as reading it would. Then its layer chunks are made as a fresh save makes them (a tile the
// file has had points there, Codec::SameAs; the others keep their blob, or one packed again where the old one pointed at a tile this
// file hasn't had), and its masks' as they were. Anything in doubt: the frame is packed as before.
class FrameCopier {
public:
    FrameCopier(QSize canvas, WrittenTiles& shared, TilePacking& packing, bool& usedOffCanvas)
        : m_canvas(canvas), m_shared(shared), m_packing(packing), m_usedOffCanvas(usedOffCanvas) {}

    // The frame's chunks written at the device's place, copied; false with nothing written when anything is in doubt, or with
    // `failed` set when the device couldn't be written.
    bool copy(const FrameLayers& frame, QIODevice& device, bool& failed) {
        const std::shared_ptr<const FrameFileRef> ref = frame.fileRef();
        if (!ref || frame.damaged())
            return false;
        if (const KnownVersion* from = knownVersion(ref->file->version()); !from || !from->framesCopied)
            return false;
        const std::optional<QByteArray> bytes = ref->file->read(ref->at, ref->end);  // nothing if the file has changed
        if (!bytes)
            return false;
        const std::optional<std::vector<RawChunk>> chunks = verifiedChunks(*ref, *bytes);
        if (!chunks)
            return false;
        std::optional<FrameNodes> nodes = decoded(frame, *ref, *bytes);
        // Save and Save As, the copier's only callers, keep only what lies on the canvas: a frame holding anything past it is
        // packed, cropped, instead (cropToCanvas).
        if (!nodes || holdsPastCanvas(*nodes, m_canvas))
            return false;
        // A mask from before kOffCanvasMaskVersion is written as it was read (showing its layer's paint past the canvas).
        const bool remakeMasks = ref->file->version() < DoodleFormat::kOffCanvasMaskVersion;
        std::optional<std::vector<QByteArray>> payloads = remade(*chunks, *nodes, device.pos(), remakeMasks);
        if (!payloads)
            return false;
        for (std::size_t i = 0; i < chunks->size(); ++i)
            if (!writeChunk(device, (*chunks)[i].type.data(), (*payloads)[i])) {
                failed = true;
                return false;
            }
        for (const auto& [sum, blob] : m_pending)
            m_shared.bySum.emplace(sum, blob);
        m_shared.used = m_shared.used || m_pendingShared;
        if (m_pendingEightBit)
            m_packing.usedEightBit = true;
        if (m_pendingSplit)
            m_packing.usedSplit = true;
        if (m_pendingModelled)
            m_packing.usedModelled = true;
        if (m_pendingMismatch)
            m_packing.mismatch = true;
        if (masksNeedOffCanvas(*nodes, m_canvas))  // its masks are copied, past the canvas too
            m_usedOffCanvas = true;
        return true;
    }

private:
    struct RawChunk {
        std::array<char, 5> type{};  // with its terminating zero, for writeChunk
        QByteArray payload;
    };

    // The frame's chunks from its bytes: each whole, a layer's or a mask's, its CRC right and the one its reference recorded.
    static std::optional<std::vector<RawChunk>> verifiedChunks(const FrameFileRef& ref, const QByteArray& bytes) {
        std::vector<RawChunk> chunks;
        ByteReader r(bytes, ByteOrder::Little);
        while (!r.atEnd()) {
            if (chunks.size() >= ref.crcs.size() || r.remaining() < std::size_t(kChunkHeadBytes + kChunkCrcBytes))
                return std::nullopt;
            RawChunk chunk;
            std::memcpy(chunk.type.data(), r.span(4), 4);
            const std::uint64_t length = r.u64();
            if (length > kMaxChunk || length + std::uint64_t(kChunkCrcBytes) > r.remaining())
                return std::nullopt;
            chunk.payload = QByteArray(reinterpret_cast<const char*>(r.span(std::size_t(length))), qsizetype(length));
            const std::uint32_t crc = r.u32();
            const bool known = std::memcmp(chunk.type.data(), kLayerChunk, 4) == 0 || std::memcmp(chunk.type.data(), kMaskChunk, 4) == 0;
            if (!r.ok() || !known || crc != chunkCrc(chunk.type.data(), chunk.payload) || crc != ref.crcs[chunks.size()])
                return std::nullopt;
            chunks.push_back(std::move(chunk));
        }
        if (chunks.size() != ref.crcs.size())
            return std::nullopt;
        return chunks;
    }

    // The frame's layers decoded from its bytes as reading it from the file would (loaderOf), every byte used.
    std::optional<FrameNodes> decoded(const FrameLayers& frame, const FrameFileRef& ref, const QByteArray& bytes) const {
        QByteArray copy = bytes;
        QBuffer in(&copy);
        const FrameLease outline = frame.outline();
        if (!outline || !in.open(QIODevice::ReadOnly))
            return std::nullopt;
        FrameNodes nodes = *outline;
        file_limits::DecodeBudget budget;
        TileSource source = tilesOf(ref.file->version());
        source.base = ref.at;
        source.fileSize = ref.file->size();
        const std::shared_ptr<SavedFile> file = ref.file;
        source.fetch = [file](qint64 target, qint64 length) { return file->read(target, target + length); };
        if (readPixelsOf(in, nodes, m_canvas, budget, &source) || !in.atEnd())
            return std::nullopt;
        return nodes;
    }

    // The chunks' payloads for the new file, the first at `at`: a layer's remade from its decoded tiles, a mask's as it was.
    std::optional<std::vector<QByteArray>> remade(const std::vector<RawChunk>& chunks, const FrameNodes& nodes, qint64 at,
                                                  bool remakeMasks) {
        std::unordered_map<LayerId, const LayerNode*> byId;
        const auto walk = [&byId](const auto& self, const std::vector<LayerNode>& list) -> void {
            for (const LayerNode& n : list) {
                byId[n.props.id] = &n;
                self(self, n.children);
            }
        };
        walk(walk, nodes);
        m_pending.clear();
        m_pendingShared = false;
        m_pendingEightBit = false;
        m_pendingSplit = false;
        m_pendingModelled = false;
        m_pendingMismatch = false;
        std::vector<QByteArray> payloads;
        for (const RawChunk& chunk : chunks) {
            const qint64 payloadAt = at + kChunkHeadBytes;
            if (std::memcmp(chunk.type.data(), kLayerChunk, 4) == 0) {
                std::optional<QByteArray> payload = remadeLayer(chunk.payload, byId, payloadAt);
                if (!payload)
                    return std::nullopt;
                payloads.push_back(std::move(*payload));
            } else if (remakeMasks && std::memcmp(chunk.type.data(), kMaskChunk, 4) == 0) {
                ByteReader r(chunk.payload, ByteOrder::Little);
                const auto layer = byId.find(LayerId(r.u32()));
                if (!r.ok() || layer == byId.end() || !layer->second->mask)
                    return std::nullopt;
                std::atomic<bool> mismatch{false};
                payloads.push_back(
                    coveragePayload(*layer->second->mask, m_packing.checkTiles ? &mismatch : nullptr, layer->second->props.id));
                m_pendingMismatch = m_pendingMismatch || mismatch;
            } else {
                payloads.push_back(chunk.payload);
            }
            at = payloadAt + qint64(payloads.back().size()) + kChunkCrcBytes;
        }
        return payloads;
    }

    // A LAYR payload as layerPayload would make it of the decoded layer, its whole blobs taken from the old payload.
    std::optional<QByteArray> remadeLayer(const QByteArray& old, const std::unordered_map<LayerId, const LayerNode*>& byId,
                                          qint64 payloadAt) {
        ByteReader r(old, ByteOrder::Little);
        const LayerId id(r.u32());
        const std::uint32_t count = r.u32();
        const auto layer = byId.find(id);
        if (!r.ok() || layer == byId.end())
            return std::nullopt;
        struct Record {
            int tx, ty;
            const Tile* tile;
            QByteArray blob;
        };
        std::vector<Record> records;
        for (std::uint32_t i = 0; i < count; ++i) {
            const int tx = r.i32();
            const int ty = r.i32();
            const std::uint32_t length = r.u32();
            const std::uint8_t* blob = r.span(length);
            if (!r.ok())
                return std::nullopt;
            if (const Tile* tile = layer->second->pixels.tile(tx, ty))  // an all-zero tile is left out, as a fresh save leaves it
                records.push_back({tx, ty, tile, QByteArray(reinterpret_cast<const char*>(blob), qsizetype(length))});
        }
        std::vector<TileSum> sums(records.size());
        parallelForGivingWay(int(records.size()), [&](int i) { sums[std::size_t(i)] = sumOf(*records[std::size_t(i)].tile); });
        ByteWriter w(ByteOrder::Little);
        w.u32(id.value());
        w.u32(std::uint32_t(records.size()));
        for (std::size_t i = 0; i < records.size(); ++i) {
            QByteArray& blob = records[i].blob;
            if (blob.isEmpty())
                return std::nullopt;
            const bool pointed = static_cast<Codec>(blob[0]) == Codec::SameAs;
            const WrittenTiles::Blob* first = had(sums[i]);
            if (first && qsizetype(first->length) - kSameAsBytes >= kLeastSharedSaving) {
                blob = sameAsBlob(*first);
                m_pendingShared = true;
            } else if (pointed) {  // its target isn't in this file: its pixels packed alone, as a fresh save would
                TilePacking alone;
                alone.eightBitAllowed = true;
                alone.splitAllowed = m_packing.splitAllowed;
                alone.modelledAllowed = m_packing.modelledAllowed;
                alone.checkTiles = m_packing.checkTiles;
                blob = tileBlob(*records[i].tile, alone);
                m_pendingMismatch = m_pendingMismatch || alone.mismatch;
            }
            // A blob kept as it was needs the version it came in: an earlier file's Split blob makes this one kSplitTilesVersion too.
            m_pendingEightBit = m_pendingEightBit || static_cast<Codec>(blob[0]) == Codec::EightBitPlanes;
            m_pendingSplit = m_pendingSplit || static_cast<Codec>(blob[0]) == Codec::Split;
            m_pendingModelled = m_pendingModelled || static_cast<Codec>(blob[0]) == Codec::Modelled;
            w.i32(records[i].tx);
            w.i32(records[i].ty);
            w.u32(std::uint32_t(blob.size()));
            if (!first)
                m_pending.emplace(sums[i], WrittenTiles::Blob{payloadAt + qint64(w.size()), std::uint32_t(blob.size())});
            w.bytes(blob);
        }
        return w.take();
    }

    // Where the new file holds a tile with these pixels, if it does: written before, or earlier in this frame.
    const WrittenTiles::Blob* had(const TileSum& sum) const {
        if (const auto found = m_shared.bySum.find(sum); found != m_shared.bySum.end())
            return &found->second;
        const auto pending = m_pending.find(sum);
        return pending != m_pending.end() ? &pending->second : nullptr;
    }

    QSize m_canvas;
    WrittenTiles& m_shared;
    TilePacking& m_packing;
    bool& m_usedOffCanvas;
    std::unordered_map<TileSum, WrittenTiles::Blob, TileSumHash> m_pending;  // this frame's whole blobs, until it is written
    bool m_pendingShared = false;
    bool m_pendingEightBit = false;
    bool m_pendingSplit = false;
    bool m_pendingModelled = false;
    bool m_pendingMismatch = false;
};

// `references`: a recovery copy, whose frames that are in a saved file still as it was are written as references into it
// (kFrameRefChunk), not as their pixels. `crop`: Save and Save As, which write only what lies on the canvas (cropToCanvas), the
// stack's layers and every frame's; the open canvas keeps all it has.
// The canvas as writeCanvas writes it: a track ended at the playhead with its last frame in the stack, as files always have had
// them, and for a save (`crop`) the stack's layers cropped to the canvas. The frames away from the stack are cropped as they are
// written, one at a time (frameAsWritten). A copy, which shares the tiles.
DocumentContent asWritten(const DocumentContent& given, bool crop) {
    DocumentContent content = given;
    if (hasComposites(given.state.animation))
        content.state = animation_ops::withoutCopies(given.state);
    else if (animation_ops::hasEndedTracks(given.state))
        content.state = animation_ops::withEndedTracksLoaded(given.state);
    if (crop && holdsPastCanvas(content.state.layers.root().children, given.size()))
        cropToCanvas(content.state.layers.root().children, given.size());
    return content;
}

// A frame's layers as writeCanvas writes them: for a save (`crop`), cropped to the canvas when they hold anything past it.
FrameNodes frameAsWritten(const FrameNodes& nodes, bool crop, QSize canvas) {
    FrameNodes out = nodes;
    if (crop && holdsPastCanvas(out, canvas))
        cropToCanvas(out, canvas);
    return out;
}

// `target`: the file the device's bytes will replace, where the device is a temporary file (saveSafely); otherwise the device's
// own file name, if it has one (as QSaveFile names its target, for exports through io::saveFile).
FileResult<> writeCanvas(const DocumentContent& given, QIODevice& device, std::vector<WrittenFrame>* written, bool references, bool crop,
                         const QString& target = {}, bool checkTiles = true) {
    const DocumentContent content = asWritten(given, crop);
    const FileError failed{FileError::Kind::CannotWrite, device.errorString()};
    // Saving over a file frames are read from: where it isn't held open (Windows), they are read first, as it is replaced, but for
    // those Save and Save As write now. A held file stays readable after it is replaced.
    QString replacing = target;
    if (const auto* file = qobject_cast<const QFileDevice*>(&device); replacing.isEmpty() && file)
        replacing = file->fileName();
    if (!holdsSavedFiles() && !replacing.isEmpty()) {
        std::unordered_set<const FrameLayers*> writing;
        if (written)
            for (const animation_ops::FramePlace& place : animation_ops::everyFrame(content.state.animation))
                if (place.frame().layers)
                    writing.insert(place.frame().layers.get());
        readWaitingFrames(replacing, writing);
    }
    ByteWriter head(ByteOrder::Little);
    head.bytes(reinterpret_cast<const char*>(kMagic.data()), kMagic.size());
    const Animation& animation = content.state.animation;
    const bool composites = hasComposites(animation), styled = hasStyles(content);
    head.u32(styled                    ? DoodleFormat::kStylesVersion
             : composites              ? DoodleFormat::kCompositesVersion
             : hasAnimation(animation) ? DoodleFormat::kAnimationVersion
                                       : DoodleFormat::kVersion);
    // Every frame, the tracks' before the composites': counted, pointed at and written in this order, and read in it.
    const std::vector<animation_ops::FramePlace> frames = animation_ops::everyFrame(animation);
    const bool recording = content.timelapse && !content.timelapse->isEmpty();
    // Nothing is written that the reader would refuse: the file would save, then not open.
    if (const int layers = layersIn(content); layers > kMaxLayers)
        return FileResult<>::failure(
            {FileError::Kind::TooLarge, QStringLiteral("(%1 layers and folders; a file holds at most %2)").arg(layers).arg(kMaxLayers)});
    if (animation_ops::pastFileLimits(animation))
        return FileResult<>::failure({FileError::Kind::TooLarge, QStringLiteral("(its composites are more than a file holds)")});
    // A recovery copy's frame references, and the files they point into, listed in its manifest.
    std::map<const FrameLayers*, std::pair<int, std::shared_ptr<const FrameFileRef>>> refs;
    QJsonArray referencedFiles;
    if (references) {
        std::map<const SavedFile*, int> fileIndex;
        // Each file as a restore will find it, by its path: a held file may have been moved, deleted or saved over since (its old
        // version kept readable for the frames still pointing into it), and then a reference would bring nothing back.
        std::map<const SavedFile*, std::shared_ptr<SavedFile>> byPath;
        const auto atItsPath = [&byPath](const SavedFile& held) {
            const auto [it, added] = byPath.emplace(&held, nullptr);
            if (added) {
                std::shared_ptr<SavedFile> now = SavedFile::open(held.path());
                it->second = now && now->size() == held.size() && now->modified() == held.modified() ? now : nullptr;
            }
            return it->second;
        };
        for (const animation_ops::FramePlace& place : frames) {
            const AnimationFrame& frame = place.frame();
            std::shared_ptr<const FrameFileRef> ref = frame.layers ? frame.layers->fileRef() : nullptr;
            if (!ref || frame.layers->damaged())
                continue;  // its pixels are written: no file to point at
            const std::shared_ptr<SavedFile> found = atItsPath(*ref->file);
            if (!found || found->chunkCrcs(ref->at, ref->end) != ref->crcs)
                continue;  // nor if the file at its path isn't the one the frame is in
            const auto [it, added] = fileIndex.emplace(ref->file.get(), int(fileIndex.size()));
            if (added) {
                QJsonObject f;
                f[QLatin1String("path")] = ref->file->path();
                f[QLatin1String("size")] = static_cast<qint64>(ref->file->size());
                f[QLatin1String("modified")] = ref->file->modified().toMSecsSinceEpoch();
                referencedFiles.append(f);
            }
            refs[frame.layers.get()] = {it->second, std::move(ref)};
        }
    }
    const std::vector<PackedPattern> patterns = packedPatterns(content);
    if (!writeAll(device, head.data().constData(), head.data().size()) ||
        !writeChunk(device, kManifestChunk, manifest(content, referencedFiles, &patterns)))
        return FileResult<>::failure(failed);
    // Before the pixels: a frame's preview, made on another thread while the rest is read, draws the patterns.
    for (const PackedPattern& p : patterns)
        if (!writeChunk(device, kPatternChunk, p.payload))
            return FileResult<>::failure(failed);
    std::optional<FileError> refused;
    // An animation's 8-bit tiles take the smaller codec, and the header says kEightBitVersion once any did: written over at the
    // end, so a device that can't go back (a pipe) writes them as before. Likewise a layer tile takes Split, and the header says
    // kSplitTilesVersion once any did; then EightBitPlanes isn't tried: Split packs 8-bit tiles smaller (research, phase 2).
    const bool eightBitAllowed = hasAnimation(animation) && !device.isSequential();
    TilePacking packing;
    packing.checkTiles = checkTiles;
    const DoodleFormat::TileCodecs codecs = tileCodecsWritten().load();
    packing.splitAllowed = !device.isSequential() && codecs != DoodleFormat::TileCodecs::Earlier;
    packing.modelledAllowed = !device.isSequential() && codecs == DoodleFormat::TileCodecs::Modelled;
    packing.eightBitAllowed = eightBitAllowed && !packing.splitAllowed;
    // And a tile whose pixels were written before points there (Codec::SameAs), under the same conditions: kSharedTilesVersion.
    WrittenTiles sharedTiles;
    WrittenTiles* const shared = eightBitAllowed ? &sharedTiles : nullptr;
    // A layer mask's part past the canvas, or a masked layer's paint there, makes the header kOffCanvasMaskVersion, written over
    // at the end as the others are; a device that can't go back gets the canvas's part alone, read as an earlier version's.
    const bool offCanvasAllowed = !device.isSequential();
    std::atomic<bool>* const tileCheck = packing.checkTiles ? &packing.mismatch : nullptr;  // masks' and the selection's tiles
    bool usedOffCanvas = false;
    const auto maskPayload = [&](const LayerNode& node) {
        if (!maskNeedsOffCanvas(node, content.size()))
            return coveragePayload(*node.mask, tileCheck, node.props.id);
        if (!offCanvasAllowed)
            return coveragePayload(node.mask->onCanvas(), tileCheck, node.props.id);
        usedOffCanvas = true;
        return coveragePayload(*node.mask, tileCheck, node.props.id);
    };
    // Save and Save As copy unchanged frames from their file (FrameCopier); exports and recovery copies pack every frame, as before.
    std::optional<FrameCopier> copier;
    if (written && shared)
        copier.emplace(content.size(), sharedTiles, packing, usedOffCanvas);
    const auto writePixels = [&](const LayerNode& root) {
        std::vector<const LayerNode*> rasters;
        collectRastersPreorder(root, rasters);
        for (const LayerNode* layer : rasters) {
            const QByteArray payload = layerPayload(*layer, packing, shared, device.pos() + kChunkHeadBytes);
            if (packing.mismatch) {
                refused = notReadBack();
                return false;
            }
            if (std::uint64_t(payload.size()) > kMaxChunk) {
                refused = FileError{FileError::Kind::TooLarge, QStringLiteral("(layer \"%1\")").arg(layer->props.name)};
                return false;
            }
            if (!writeChunk(device, kLayerChunk, payload))
                return false;
            if (layer->mask && !writeChunk(device, kMaskChunk, maskPayload(*layer)))
                return false;
        }
        for (const LayerNode* folder : maskedFolders(root))
            if (!writeChunk(device, kMaskChunk, maskPayload(*folder)))
                return false;
        if (packing.mismatch) {
            refused = notReadBack();
            return false;
        }
        return true;
    };
    if (!writePixels(content.state.layers.root()))
        return FileResult<>::failure(refused.value_or(failed));
    const auto writeHeld = [&](const std::vector<LayerNode>& layers, bool cropped) {
        LayerNode holder;
        holder.children = layers;
        if (cropped)
            cropToCanvas(holder.children, content.size());
        return writePixels(holder);
    };
    for (const animation_ops::FramePlace& place : frames) {
        const FrameHandle& held = place.frame().layers;
        if (!held)
            continue;
        if (const auto ref = refs.find(held.get()); ref != refs.end()) {
            const FrameFileRef& r = *ref->second.second;
            ByteWriter w(ByteOrder::Little);
            w.u32(static_cast<std::uint32_t>(ref->second.first));
            w.u64(static_cast<std::uint64_t>(r.at));
            w.u64(static_cast<std::uint64_t>(r.end));
            w.u8(held->hasDrawing() ? 1 : 0);
            w.u32(static_cast<std::uint32_t>(r.crcs.size()));
            for (const std::uint32_t crc : r.crcs)
                w.u32(crc);
            if (!writeChunk(device, kFrameRefChunk, w.take()))
                return FileResult<>::failure(failed);
            continue;
        }
        if (copier) {
            const qint64 at = device.pos();
            bool writeFailed = false;
            if (copier->copy(*held, device, writeFailed)) {
                if (packing.mismatch)
                    return FileResult<>::failure(notReadBack());
                written->push_back({held, at, device.pos()});
                continue;
            }
            if (writeFailed)
                return FileResult<>::failure(failed);
        }
        const FrameLease nodes = held->read();  // one frame's layers in memory at a time
        if (const std::shared_ptr<FrameStore> store = FrameStore::shared())
            store->waitForJobsAtMost(FrameStore::kJobsAhead);  // read no faster than the store packs
        // Never written as if its lost tiles were blank: the file being saved over keeps what it had (saveSafely).
        if (held->damaged())
            return FileResult<>::failure(
                {FileError::Kind::CannotWrite,
                 QStringLiteral("(frame %1 of track \"%2\" could not be read back from the animation frames' files)")
                     .arg(place.index + 1)
                     .arg(place.track->name)});
        const qint64 at = device.pos();
        const bool cropped = crop && holdsPastCanvas(*nodes, content.size());
        if (!writeHeld(*nodes, cropped))
            return FileResult<>::failure(refused.value_or(failed));
        // A frame cropped in the file keeps what it has past the canvas in the open canvas: the new file doesn't become its
        // copy, and if its copy was the file it waited in, the store packs it now, while held, as the file may be replaced.
        if (cropped)
            held->dropFile();
        else if (written)
            written->push_back({held, at, device.pos()});
    }
    if (content.state.selection && !writeChunk(device, kSelectionChunk, coveragePayload(*content.state.selection, tileCheck)))
        return FileResult<>::failure(failed);
    if (packing.mismatch)
        return FileResult<>::failure(notReadBack());
    for (const SoundClip& clip : animation.sounds) {
        ByteWriter w(ByteOrder::Little);
        w.u32(static_cast<std::uint32_t>(clip.id));
        if (clip.data)
            w.bytes(*clip.data);
        if (!writeChunk(device, kSoundChunk, w.take()))
            return FileResult<>::failure(failed);
    }
    if (recording && !timelapse_file::write(device, *content.timelapse))
        return FileResult<>::failure(failed);
    if (!writeChunk(device, kEndChunk, {}))
        return FileResult<>::failure(failed);
    // The highest version the file needs: each holds what those before it may. A canvas with styles or composites said its own at the
    // start.
    if (styled || composites)
        return {};
    if (packing.usedModelled ? !markVersion(device, DoodleFormat::kModelledTilesVersion)
        : packing.usedSplit  ? !markVersion(device, DoodleFormat::kSplitTilesVersion)
        : usedOffCanvas    ? !markVersion(device, DoodleFormat::kOffCanvasMaskVersion)
        : sharedTiles.used ? !markVersion(device, DoodleFormat::kSharedTilesVersion)
                           : packing.usedEightBit && !markVersion(device, DoodleFormat::kEightBitVersion))
        return FileResult<>::failure(failed);
    return {};
}
}

// ---- Saving safely: written to a temporary file, read back and compared, and only then put in the old file's place ----

namespace {

// Whether two images hold the same pixels: the same size, and the same tiles where either holds anything (an all-zero tile is as
// good as none, as files leave those out).
bool sameImage(const TiledImage& a, const TiledImage& b) {
    if (a.size() != b.size())
        return false;
    const auto holds = [](const TilePtr& t) { return t && !isAllZero(*t); };
    for (const auto& [coord, tile] : a.tiles()) {
        const Tile* other = b.tile(coord.x, coord.y);
        if (holds(tile) ? !other || other->px != tile->px : other && !isAllZero(*other))
            return false;
    }
    for (const auto& [coord, tile] : b.tiles())
        if (holds(tile) && !a.tile(coord.x, coord.y))
            return false;
    return true;
}

// Where two layer lists differ (properties, pixels, masks, text, children), said in words; nothing where they are the same.
// Without `pixels`, their pixels and masks' coverage aren't compared (already compared as they were read: ReadCheck), only whether
// each has a mask.
std::optional<QString> differentLayers(const std::vector<LayerNode>& a, const std::vector<LayerNode>& b, const QString& where,
                                       bool pixels = true) {
    if (a.size() != b.size())
        return QStringLiteral("the layers of %1").arg(where);
    for (std::size_t i = 0; i < a.size(); ++i) {
        const LayerNode& x = a[i];
        const LayerNode& y = b[i];
        const QString name = QStringLiteral("layer \"%1\" of %2").arg(x.props.name, where);
        if (!(x.props == y.props) || x.text != y.text)
            return QStringLiteral("the settings of %1").arg(name);
        if (pixels && !sameImage(x.pixels, y.pixels))
            return QStringLiteral("the pixels of %1").arg(name);
        if (x.mask.has_value() != y.mask.has_value() || (pixels && x.mask && !(*x.mask == *y.mask)))
            return QStringLiteral("the mask of %1").arg(name);
        if (auto inside = differentLayers(x.children, y.children, where, pixels))
            return inside;
    }
    return std::nullopt;
}

// A save's read-back compared as it is read (readPixelsOf, readDoodle): each layer of the canvas, once its pixels and mask are read,
// with the layer of the same id as written, and the selection with the selection, each then let go; so the check holds one layer
// at a time, not a second canvas. The rest (the layer list and settings, frames, sounds, the timelapse) is compared once the file is
// read (differenceAfterReading). `written`: the canvas as written (asWritten), kept while the file is read.
class ReadCheck {
public:
    explicit ReadCheck(const DocumentContent& written) : m_written(written) {
        const auto walk = [this](const auto& self, const std::vector<LayerNode>& list) -> void {
            for (const LayerNode& n : list) {
                m_byId.emplace(n.props.id, &n);
                self(self, n.children);
            }
        };
        walk(walk, written.state.layers.root().children);
    }

    // False where `read` differs from the layer written with its id, or none was, or it was read before; difference() says what.
    bool layer(LayerNode& read) {
        if (saveFaults().readLayer)
            saveFaults().readLayer(read);
        const auto found = m_byId.find(read.props.id);
        if (found == m_byId.end() || found->second->isFolder() != read.isFolder() || !m_compared.insert(read.props.id).second)
            return differs(QStringLiteral("the layers of the canvas"));
        const LayerNode& written = *found->second;
        const QString name = QStringLiteral("layer \"%1\" of the canvas").arg(written.props.name);
        if (!written.isFolder() && !sameImage(written.pixels, read.pixels))
            return differs(QStringLiteral("the pixels of %1").arg(name));
        if (written.mask.has_value() != read.mask.has_value() || (written.mask && !(*written.mask == *read.mask)))
            return differs(QStringLiteral("the mask of %1").arg(name));
        return true;
    }

    bool selection(SelectionMask& read) {
        if (saveFaults().readSelection)
            saveFaults().readSelection(read);
        if (!m_written.state.selection || !(*m_written.state.selection == read))
            return differs(QStringLiteral("the selection"));
        m_selectionCompared = true;
        return true;
    }

    // Once the file is read: a layer written with pixels (or a mask) that the file didn't give to compare, or the selection.
    std::optional<QString> uncompared() const {
        for (const auto& [id, n] : m_byId)
            if ((!n->isFolder() || n->mask) && !m_compared.contains(id))
                return QStringLiteral("the layers of the canvas");
        if (m_written.state.selection && !m_selectionCompared)
            return QStringLiteral("the selection");
        return std::nullopt;
    }

    const std::optional<QString>& difference() const { return m_difference; }

private:
    bool differs(const QString& what) {
        m_difference = what;
        return false;
    }

    const DocumentContent& m_written;
    std::unordered_map<LayerId, const LayerNode*> m_byId;
    std::unordered_set<LayerId> m_compared;
    bool m_selectionCompared = false;
    std::optional<QString> m_difference;
};

FileResult<LoadedDocument> readDoodle(QIODevice& device, bool references, ReadCheck* check);

QByteArray timelapseBytes(const std::shared_ptr<const Timelapse>& recording) {
    QBuffer out;
    out.open(QIODevice::WriteOnly);
    if (recording && !recording->isEmpty())
        (void)timelapse_file::write(out, *recording);
    return out.data();
}

// Where the canvas read back from a saved file differs from the canvas as written (asWritten; its frames cropped as written when
// `crop`), said in words; nothing where they are the same. The manifest, rebuilt from each, holds every setting of the canvas, its
// layers, tracks, frames, clips and view; the rest is compared as it is: the layers' settings and text, each frame's layers (read
// one at a time), the sounds' bytes and the timelapse. The canvas's pixels, masks and selection were compared as they were read
// (ReadCheck) and let go: here only whether each is there.
std::optional<QString> differenceAfterReading(const DocumentContent& written, bool crop, const DocumentContent& back) {
    if (manifest(written) != manifest(back))
        return QStringLiteral("the canvas's settings, layers or frames");
    if (auto layers =
            differentLayers(written.state.layers.root().children, back.state.layers.root().children, QStringLiteral("the canvas"), false))
        return layers;
    if (written.state.selection.has_value() != back.state.selection.has_value())
        return QStringLiteral("the selection");
    // Their tracks and composites are as many and as long: the manifests say so.
    const std::vector<animation_ops::FramePlace> frames = animation_ops::everyFrame(written.state.animation);
    const std::vector<animation_ops::FramePlace> backFrames = animation_ops::everyFrame(back.state.animation);
    if (frames.size() != backFrames.size())
        return QStringLiteral("the frames");
    for (std::size_t f = 0; f < frames.size(); ++f) {
        const FrameHandle& mine = frames[f].frame().layers;
        const FrameHandle& theirs = backFrames[f].frame().layers;
        const QString where = QStringLiteral("frame %1 of track \"%2\"").arg(frames[f].index + 1).arg(frames[f].track->name);
        if (bool(mine) != bool(theirs))
            return where;
        if (!mine)
            continue;
        // Looked at, not kept: a long animation's frames stay where they were (in their file, or packed in the store).
        const FrameLease expected = mine->peek();
        const FrameLease read = theirs->peek();
        if (!expected || !read)
            return QStringLiteral("%1, which couldn't be read").arg(where);
        if (auto layers = differentLayers(frameAsWritten(*expected, crop, written.size()), *read, where))
            return layers;
    }
    const auto& sounds = written.state.animation.sounds;
    const auto& backSounds = back.state.animation.sounds;
    if (sounds.size() != backSounds.size())
        return QStringLiteral("the sounds");
    for (std::size_t i = 0; i < sounds.size(); ++i) {
        const QByteArray none;
        if ((sounds[i].data ? *sounds[i].data : none) != (backSounds[i].data ? *backSounds[i].data : none))
            return QStringLiteral("the sound \"%1\"").arg(sounds[i].name);
    }
    if (timelapseBytes(written.timelapse) != timelapseBytes(back.timelapse))
        return QStringLiteral("the timelapse recording");
    return std::nullopt;
}

// Forgets the frames a reading of `path` left noted as waiting in it (noteWaiting): a temporary file read back and gone.
void forgetWaiting(const QString& path) {
    const QString key = io::pathKey(path);
    const std::scoped_lock lock(s_waitingMutex);
    s_waiting.erase(key);
}

// The temporary file read back whole through the reader (a recovery copy's as one, following its references) and compared with
// the canvas as written, its layers as they are read (ReadCheck); an error that says what went wrong, or nothing.
std::optional<FileError> checkReadBack(const DocumentContent& content, const io::ReplacingFile& out, bool references, bool crop) {
    const auto unlike = [](const QString& what) {
        return FileError{FileError::Kind::CannotWrite,
                         QStringLiteral("(the file written didn't read back as it was saved: %1; the old file was kept)").arg(what)};
    };
    const DocumentContent written = asWritten(content, crop);
    std::optional<FileError> problem;
    {
        struct CheckingCopy {  // a recovery copy's reading (`references`), on this thread, while it lasts
            bool was = std::exchange(t_checkingCopy, true);
            ~CheckingCopy() { t_checkingCopy = was; }
        };
        std::optional<CheckingCopy> checkingCopy;
        if (references)
            checkingCopy.emplace();
        ReadCheck check(written);
        QFile in(out.temporaryPath());
        const FileResult<LoadedDocument> back = in.open(QIODevice::ReadOnly)
                                                    ? readDoodle(in, references, &check)
                                                    : FileResult<LoadedDocument>::failure({FileError::Kind::CannotOpen, in.errorString()});
        if (check.difference()) {
            problem = unlike(*check.difference());
        } else if (!back) {
            problem = unlike(back.error().describe());
        } else if (auto missing = check.uncompared()) {
            problem = unlike(*missing);
        } else {
            DocumentContent read = back.value().content;  // a copy, sharing the tiles, for a test's fault to change
            if (saveFaults().readBack)
                saveFaults().readBack(read);
            // Both sides as the writer writes them: the reader undoes some of what the writer does (a track ended at the playhead
            // comes back ended, not with its last frame in the stack), so the canvas read back is taken through the same step
            // before it is compared; what it can't give back the same then shows as a difference, and nothing else does.
            if (auto difference = differenceAfterReading(written, crop, asWritten(read, false)))
                problem = unlike(*difference);
        }
    }  // the reading's frames, and its hold on the temporary file, let go before it is renamed
    forgetWaiting(out.temporaryPath());
    return problem;
}

// Writes the canvas to a temporary file beside `path` (io::ReplacingFile), reads it back whole and compares it with what was
// written, and only then puts it in place of the file at `path`. Anything that fails keeps the old file as it was and removes the
// temporary one. `references`: a recovery copy's frames may point into saved files; `crop`: Save's, the canvas part alone. `swap`: made
// just before the file is replaced, for the caller to end once the frames know the new file; none for a recovery copy, which no frame is
// read from.
FileResult<> saveSafely(const DocumentContent& content, const QString& path, std::vector<WrittenFrame>* written, bool references, bool crop,
                        std::optional<io::FileSwap>* swap) {
    io::ReplacingFile out(path);
    QString why;
    const auto cannot = [&why] { return FileResult<>::failure({FileError::Kind::CannotWrite, why}); };
    if (!out.open(&why))
        return cannot();
    if (auto done = writeCanvas(content, out.file(), written, references, crop, out.target(), false); !done)
        return done;
    if (!out.syncToDisk(&why))
        return cannot();
    if (saveFaults().written)
        saveFaults().written(out.temporaryPath());
    if (auto problem = checkReadBack(content, out, references, crop))
        return FileResult<>::failure(*problem);
    if (swap)
        swap->emplace();
    if (saveFaults().replacing && !saveFaults().replacing(out.target())) {
        why = QStringLiteral("(a test had the replacing fail)");
        return cannot();
    }
    if (!out.replace(&why))
        return cannot();
    out.removeLeftovers();
    return {};
}

}  // namespace

FileResult<> DoodleFormat::write(const DocumentContent& content, QIODevice& device, const ExportOptions&) const {
    return writeCanvas(content, device, nullptr, false, false);
}

FileResult<> DoodleFormat::writeRecoveryCopy(const DocumentContent& content, const QString& path) {
    return saveSafely(content, path, nullptr, true, false, nullptr);
}

std::size_t DoodleFormat::animationTileBytes(const Tile& tile) {
    TilePacking packing;  // as a save packs it
    const TileCodecs codecs = tileCodecsWritten().load();
    packing.splitAllowed = codecs != TileCodecs::Earlier;
    packing.modelledAllowed = codecs == TileCodecs::Modelled;
    packing.eightBitAllowed = !packing.splitAllowed;
    return std::size_t(tileBlob(tile, packing).size());
}

void DoodleFormat::setTileCodecsWritten(TileCodecs codecs) {
    tileCodecsWritten() = codecs;
}

void DoodleFormat::setSaveFaultsForTests(SaveFaults faults) {
    saveFaults() = std::move(faults);
}

FileResult<> DoodleFormat::saveKeepingFrames(const DocumentContent& content, const QString& path) {
    std::vector<WrittenFrame> written;
    std::optional<io::FileSwap> swap;
    if (auto done = saveSafely(content, path, &written, false, true, &swap); !done)
        return done;
    if (written.empty() || !FrameStore::shared())
        return {};
    const std::shared_ptr<SavedFile> saved = SavedFile::open(QFileInfo(path).absoluteFilePath());
    if (!saved)
        return {};  // saved, but not readable again: the frames keep the copies they have
    for (const WrittenFrame& w : written) {
        std::optional<std::vector<std::uint32_t>> crcs = saved->chunkCrcs(w.at, w.end);
        auto ref = crcs ? std::make_shared<FrameFileRef>(FrameFileRef{saved, w.at, w.end, std::move(*crcs)}) : nullptr;
        w.handle->keepIn(loaderOf(saved, w.at, w.end, content.size()), std::move(ref));
        noteWaiting(*saved, w.handle);
    }
    swap.reset();
    if (holdsSavedFiles())
        releaseReplaced(saved);
    return {};
}

namespace {

// A recovery copy's frame reference (kFrameRefChunk): where in which listed file, and whether the file is still the one pointed at.
struct PointedFrame {
    int fileIndex = 0;
    bool drawn = false;
    std::optional<FrameFileRef> ref;  // none: the file is gone, or not as it was
};

FileResult<PointedFrame> readFrameRef(const Chunk& chunk, const std::vector<Manifest::ReferencedFile>& files,
                                      std::vector<std::optional<std::shared_ptr<SavedFile>>>& opened) {
    using R = FileResult<PointedFrame>;
    constexpr qsizetype kFixedBytes = 4 + 8 + 8 + 1 + 4;  // index, at, end, drawn, CRC count
    constexpr qsizetype kCrcBytes = 4;
    const QByteArray& payload = chunk.payload;
    if (payload.size() < kFixedBytes)
        return R::failure(corrupt(QStringLiteral("(frame reference)")));
    ByteReader r(payload, ByteOrder::Little);
    PointedFrame out;
    const std::uint32_t index = r.u32();
    const auto at = static_cast<qint64>(r.u64());
    const auto end = static_cast<qint64>(r.u64());
    out.drawn = r.u8() != 0;
    const std::uint32_t count = r.u32();
    if (index >= files.size() || at < 0 || end < at || payload.size() != kFixedBytes + qsizetype(count) * kCrcBytes)
        return R::failure(corrupt(QStringLiteral("(frame reference)")));
    out.fileIndex = int(index);
    std::vector<std::uint32_t> crcs(count);
    for (std::uint32_t& crc : crcs)
        crc = r.u32();
    std::optional<std::shared_ptr<SavedFile>>& file = opened[index];
    if (!file) {
        const Manifest::ReferencedFile& listed = files[index];
        std::shared_ptr<SavedFile> now = SavedFile::open(listed.path);
        file = now && now->size() == listed.size && now->modified().toMSecsSinceEpoch() == listed.modified ? now : nullptr;
    }
    if (*file && (*file)->chunkCrcs(at, end) == crcs)
        out.ref = FrameFileRef{*file, at, end, std::move(crcs)};
    return out;
}

// Each raster layer's pixels made empty at the canvas's size, as a frame with nothing drawn has them.
void blankPixels(std::vector<LayerNode>& nodes, QSize canvas) {
    for (LayerNode& n : nodes) {
        if (!n.isFolder())
            n.pixels = TiledImage(canvas);
        blankPixels(n.children, canvas);
    }
}

}

FileResult<LoadedDocument> DoodleFormat::read(QIODevice& device) const {
    return readDoodle(device, false, nullptr);
}

FileResult<LoadedDocument> DoodleFormat::loadRecoveryCopy(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return FileResult<LoadedDocument>::failure({FileError::Kind::CannotOpen, file.errorString()});
    return readDoodle(file, true, nullptr);
}

namespace {

// `references`: a recovery copy, whose frames may point into other files. `check`: a save's read-back, which compares the canvas's
// layers and selection as they are read and lets them go (ReadCheck), with no limit on what the file holds decoded (a writer
// checks none: FileLimits.h); its LoadedDocument then has them empty.
FileResult<LoadedDocument> readDoodle(QIODevice& device, bool references, ReadCheck* check) {
    using R = FileResult<LoadedDocument>;
    auto head = readExact(device, kHeaderSize);
    if (!head) {
        // A file shorter than the magic cannot be one of ours; one that starts with the magic and stops is damaged.
        return R::failure(FileError{FileError::Kind::NotADoodleFile, {}});
    }
    ByteReader h(head.value(), ByteOrder::Little);
    if (!isOurMagic(reinterpret_cast<const char*>(h.span(kMagic.size()))))
        return R::failure(FileError{FileError::Kind::NotADoodleFile, {}});
    const std::uint32_t version = h.u32();
    if (!knownVersion(version))
        return R::failure(FileError{FileError::Kind::UnsupportedVersion, QStringLiteral("(file version %1)").arg(version)});

    auto first = readChunk(device);
    if (!first)
        return R::failure(first.error());
    if (!first.value().is(kManifestChunk))
        return R::failure(corrupt(QStringLiteral("(the canvas description is missing)")));
    const bool repairs = !check && repairedVersion(version);  // a save's read-back must refuse what the save got wrong

    // The patterns, every layer's pixels and mask, the canvas's and the frames', and the selection together.
    std::optional<file_limits::DecodeBudget> budgetHeld;
    if (check)
        budgetHeld.emplace(file_limits::DecodeBudget::ReadingBack{});
    else
        budgetHeld.emplace();
    file_limits::DecodeBudget& budget = *budgetHeld;
    auto parsed = parseManifest(first.value().payload, version, repairs,
                                [&](const std::vector<ListedPattern>& listed) { return readPatternChunks(device, listed, budget); });
    if (!parsed)
        return R::failure(parsed.error());
    Manifest description = parsed.value();
    DocumentContent& content = description.content;
    TileSource tiles = tilesOf(version);
    tiles.fileSize = device.isSequential() ? std::numeric_limits<qint64>::max() : device.size();
    if (!device.isSequential())  // a blob in a frame left in the file (opened on demand) is read from there
        tiles.fetch = [&device](qint64 at, qint64 length) -> std::optional<QByteArray> {
            const qint64 back = device.pos();
            const bool sought = device.seek(at);
            QByteArray bytes = sought ? device.read(length) : QByteArray();
            if (!device.seek(back) || !sought)
                return std::nullopt;
            return bytes;
        };
    const auto readPixels = [&](std::vector<LayerNode>& nodes) { return readPixelsOf(device, nodes, content.size(), budget, &tiles); };
    const CompareLayer compare = [check](LayerNode& read) { return check->layer(read); };
    if (auto failed =
            readPixelsOf(device, content.state.layers.root().children, content.size(), budget, &tiles, check ? &compare : nullptr))
        return R::failure(*failed);
    Animation& animation = content.state.animation;
    const std::shared_ptr<FrameStore> store = FrameStore::shared();
    const std::shared_ptr<SavedFile> file = store ? savedFileOf(device) : nullptr;
    // A recovery copy's referenced files, opened when first pointed into (null: not as they were); and the frames each can't give.
    std::vector<std::optional<std::shared_ptr<SavedFile>>> referenced(description.referencedFiles.size());
    std::vector<int> unrecovered(description.referencedFiles.size(), 0);
    // A track's frames, each given a handle with its pixels, or one that reads them from the file when they are wanted.
    const auto readFrames = [&](AnimationTrack& track) -> std::optional<FileError> {
        for (AnimationFrame& frame : track.frames) {
            if (!frame.layers)
                continue;
            FrameNodes nodes = *frame.layers->read();
            if (device.peek(4) == QByteArray(kFrameRefChunk, 4)) {
                // Only a recovery copy may point into other files: an ordinary file doing it is refused, never followed.
                if (!references)
                    return corrupt(QStringLiteral("(a frame reference outside a recovery copy)"));
                auto chunk = readChunk(device);
                if (!chunk)
                    return chunk.error();
                auto read = readFrameRef(chunk.value(), description.referencedFiles, referenced);
                if (!read)
                    return read.error();
                PointedFrame pointed = read.value();
                if (pointed.ref) {
                    const std::shared_ptr<SavedFile> from = pointed.ref->file;
                    const qint64 at = pointed.ref->at, end = pointed.ref->end;
                    frame.layers = FrameLayers::fromFile(std::move(nodes), pointed.drawn, loaderOf(from, at, end, content.size()),
                                                         std::make_shared<FrameFileRef>(std::move(*pointed.ref)));
                    noteWaiting(*from, frame.layers);
                } else {
                    // Its file isn't as it was: the frame comes back blank, so the canvas can still be saved; the notes say so.
                    ++unrecovered[pointed.fileIndex];
                    blankPixels(nodes, content.size());
                    frame.layers = FrameLayers::make(std::move(nodes));
                }
                continue;
            }
            if (file) {
                // Opened on demand: its pixels stay in the file until first needed (frames-off-memory design, part 6).
                const qint64 at = device.pos();
                FileResult<SkippedChunks> skipped = skipChunks(device, pixelChunksOf(nodes));
                if (!skipped)
                    return skipped.error();
                const qint64 end = device.pos();
                auto ref = std::make_shared<FrameFileRef>(FrameFileRef{file, at, end, std::move(skipped.value().crcs)});
                frame.layers = FrameLayers::fromFile(std::move(nodes), skipped.value().drawn, loaderOf(file, at, end, content.size()),
                                                     std::move(ref));
                noteWaiting(*file, frame.layers);
                continue;
            }
            if (auto failed = readPixels(nodes))
                return *failed;
            frame.layers = FrameLayers::make(std::move(nodes));
            if (store)
                store->waitForJobsAtMost(FrameStore::kJobsAhead);  // read no faster than the store packs
        }
        return std::nullopt;
    };
    for (std::size_t i = 0; i < animation.tracks.size(); ++i) {
        AnimationTrack& track = animation.tracks[i];
        if (auto failed = readFrames(track))
            return R::failure(*failed);
        if (i < description.heldShared.size()) {
            if (auto failed = readPixels(description.heldShared[i]))
                return R::failure(*failed);
            keepHeldShared(track, animation.beat, description.heldShared[i]);
        }
    }
    for (CompositeHandle& c : animation.composites) {  // after the tracks, as they are written
        Composite composite = *c;
        for (AnimationTrack& track : composite.tracks)
            if (auto failed = readFrames(track))
                return R::failure(*failed);
        c = std::make_shared<const Composite>(std::move(composite));
    }
    if (description.hasSelection) {
        auto chunk = readChunk(device);
        if (!chunk)
            return R::failure(chunk.error());
        if (!chunk.value().is(kSelectionChunk))
            return R::failure(corrupt(QStringLiteral("(the selection is missing)")));
        auto mask = readSelectionChunk(chunk.value(), content.size(), budget);
        if (!mask)
            return R::failure(mask.error());
        content.state.selection = mask.value();
        if (check) {  // a read-back's, let go once compared
            if (!check->selection(*content.state.selection))
                return R::failure(corrupt(QStringLiteral("(the selection read back unlike the selection written)")));
            content.state.selection = SelectionMask(content.size());
        }
    }
    QStringList notes = description.notes;
    auto end = readChunk(device);
    for (SoundClip& clip : content.state.animation.sounds) {
        if (!end)
            return R::failure(end.error());
        if (!end.value().is(kSoundChunk))
            return R::failure(corrupt(QStringLiteral("(the sound \"%1\" is missing)").arg(clip.name)));
        ByteReader r(end.value().payload, ByteOrder::Little);
        if (end.value().payload.size() < 4 || r.u32() != static_cast<std::uint32_t>(clip.id))
            return R::failure(corrupt(QStringLiteral("(sound chunk does not match the sound list)")));
        clip.data = std::make_shared<const QByteArray>(end.value().payload.mid(4));
        end = readChunk(device);
    }
    if (end && end.value().is(timelapse_file::kHeaderChunk)) {
        auto recording = timelapse_file::read(device, end.value(), content.size());
        if (!recording)
            return R::failure(recording.error());
        if (recording.value().isEmpty())
            notes << QCoreApplication::translate("DoodleFormat",
                                                 "The timelapse recording does not belong to this picture and was left out.");
        else
            content.timelapse = std::make_shared<const Timelapse>(recording.value());
        end = readChunk(device);
    }
    if (!end)
        return R::failure(end.error());
    if (!end.value().is(kEndChunk) || !end.value().payload.isEmpty())
        return R::failure(corrupt(QStringLiteral("(unexpected data after the last layer)")));
    char extra;
    if (device.read(&extra, 1) > 0)
        return R::failure(corrupt(QStringLiteral("(data after the end of the file)")));
    for (std::size_t f = 0; f < unrecovered.size(); ++f)
        if (unrecovered[f] > 0)
            notes << QCoreApplication::translate("DoodleFormat",
                                                 "%n frame(s) couldn't be recovered from “%1”: it was moved, changed or deleted since. "
                                                 "They are left blank.",
                                                 nullptr, unrecovered[f])
                         .arg(QDir::toNativeSeparators(description.referencedFiles[f].path));
    for (AnimationTrack& t : animation.tracks) {
        if (!description.strayTracks.contains(t.id))
            continue;
        const int made = static_cast<int>(t.layers.size());  // a folder is one, as it was made
        if (!animation_ops::putAwayStrayLayers(content.state, t))
            return R::failure(corrupt(QStringLiteral("(animation track %1)").arg(t.name)));
        notes << putAwayNote(t.name, made);
    }
    animation_ops::normalize(content.state);  // a version 20 file's layers join its only track
    if (const AnimationTrack* t = animation.track(); t && t->onBlock())
        (void)animation_ops::goToCell(content.state, animation.currentTrack, t->current);  // one of the layers it shows is current
    return LoadedDocument{std::move(content), notes};
}

}  // namespace
}
