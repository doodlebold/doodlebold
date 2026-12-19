#include "IoTestSupport.h"

#include "core/document/Document.h"
#include "core/io/DoodleFormat.h"
#include "core/io/FileIo.h"
#include "core/io/ModelledTileCodec.h"
#include "core/io/SplitTileCodec.h"
#include "core/io/ByteIO.h"
#include "core/selection/SelectionOps.h"
#include "core/transform/Lift.h"
#include "core/transform/Resample.h"
#include "core/util/CpuCores.h"

#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <algorithm>
#include <functional>

#include <gtest/gtest.h>

using namespace doodlebold;
using namespace doodlebold::testing;

namespace {

QByteArray saved(const DocumentContent& c) {
    QBuffer buf;
    buf.open(QIODevice::WriteOnly);
    const auto r = DoodleFormat().write(c, buf, {});
    EXPECT_TRUE(r.ok());
    return buf.data();
}

FileResult<LoadedDocument> parse(const QByteArray& bytes) {
    QBuffer buf;
    buf.setData(bytes);
    buf.open(QIODevice::ReadOnly);
    return DoodleFormat().read(buf);
}

struct Chunk {
    QByteArray type;
    QByteArray payload;
};

std::vector<Chunk> chunksOf(const QByteArray& file) {
    io::ByteReader r(file, io::ByteOrder::Little);
    r.skip(12);
    std::vector<Chunk> out;
    while (!r.atEnd()) {
        Chunk c;
        c.type = r.bytes(4);
        c.payload = r.bytes(r.u64());
        r.u32();
        EXPECT_TRUE(r.ok());
        out.push_back(c);
    }
    return out;
}

QByteArray build(const QByteArray& header, const std::vector<Chunk>& chunks) {
    QByteArray out = header.left(12);
    for (const Chunk& c : chunks) {
        io::ByteWriter w(io::ByteOrder::Little);
        w.bytes(c.type);
        w.u64(static_cast<std::uint64_t>(c.payload.size()));
        w.bytes(c.payload);
        std::uint32_t crc = io::crc32(0, reinterpret_cast<const std::uint8_t*>(c.type.constData()), 4);
        crc = io::crc32(crc, reinterpret_cast<const std::uint8_t*>(c.payload.constData()), static_cast<std::size_t>(c.payload.size()));
        w.u32(crc);
        out += w.data();
    }
    return out;
}

QJsonObject manifestOf(const Chunk& c) {
    return QJsonDocument::fromJson(qUncompress(c.payload)).object();
}

Chunk manifestChunk(const QJsonObject& o) {
    return {QByteArrayLiteral("MNFT"), qCompress(QJsonDocument(o).toJson(QJsonDocument::Compact))};
}

}

TEST(DoodleFormat, RoundTripIsBitExact) {
    const DocumentContent original = richContent();
    const auto loaded = parse(saved(original));
    ASSERT_TRUE(loaded.ok()) << qPrintable(loaded.error().describe());
    expectSavesSafely(loaded.value().content);
    expectSameContent(original, loaded.value().content);
    EXPECT_TRUE(loaded.value().notes.isEmpty());
}

TEST(DoodleFormat, WritesTheDoodleMagic) {
    const DocumentContent c = richContent();
    QByteArray file = saved(c);
    EXPECT_EQ(file.left(8), QByteArray("\x89"
                                       "DOODLE"
                                       "\x1A",
                                       8));
    QBuffer buffer(&file);
    buffer.open(QIODevice::ReadOnly);
    EXPECT_TRUE(DoodleFormat().recognizes(buffer));
    EXPECT_EQ(DoodleFormat().extensions(), (QStringList{QStringLiteral("doodle")}));
}

TEST(DoodleFormat, LayerMasksRoundTrip) {
    DocumentContent c = richContent();
    std::vector<LayerNode*> rasters;
    std::function<void(LayerNode&)> walk = [&](LayerNode& n) {
        for (LayerNode& k : n.children)
            k.isFolder() ? walk(k) : rasters.push_back(&k);
    };
    walk(c.state.layers.root());
    ASSERT_GE(rasters.size(), 2u);
    SelectionMask soft(c.size());
    std::vector<std::uint16_t> row(std::size_t(c.size().width()));
    for (int y = 0; y < c.size().height(); ++y) {
        for (int x = 0; x < c.size().width(); ++x)
            row[std::size_t(x)] = static_cast<std::uint16_t>((x * 97 + y * 31) % (SelectionMask::kOne + 1));
        soft.writeRow(y, 0, c.size().width(), row.data());
    }
    soft.squeeze();
    rasters[0]->mask = soft;
    rasters[1]->mask = SelectionMask(c.size());
    rasters[1]->props.maskEnabled = false;
    QByteArray file = saved(c);
    const auto loaded = parse(file);
    ASSERT_TRUE(loaded.ok()) << qPrintable(loaded.error().describe());
    expectSavesSafely(loaded.value().content);
    expectSameContent(c, loaded.value().content);
}

TEST(DoodleFormat, TextLayersRoundTrip) {
    DocumentContent c = richContent();
    LayerStack& s = c.state.layers;
    TextContent t;
    t.origin = QPointF(12.5, 30.25);
    t.vertical = true;
    t.fitToPixelGrid = true;
    TextStyle a{QStringLiteral("DejaVu Sans"), 20.0, false, false, Qt::black};
    TextStyle b{QStringLiteral("Adwaita Mono"), 33.5, true, true, QColor(200, 10, 30)};
    t.insert(0, QStringLiteral("Hello é中\n"), a);
    t.insert(t.length(), QStringLiteral("Ink"), b);
    t.emptyStyle = b;
    LayerNode node = s.makeText(QStringLiteral("Text1"), t);
    scribble(node.pixels, QRect(10, 10, 40, 20), 9);
    s.insert(std::move(node), kNoLayer, -1);
    QByteArray file = saved(c);
    const auto loaded = parse(file);
    ASSERT_TRUE(loaded.ok()) << qPrintable(loaded.error().describe());
    expectSavesSafely(loaded.value().content);
    expectSameContent(c, loaded.value().content);
    EXPECT_TRUE(loaded.value().content.state.layers.root().children.back().isText());
}

TEST(DoodleFormat, SavingTwiceGivesTheSameBytes) {
    const DocumentContent c = richContent();
    EXPECT_EQ(saved(c), saved(c));
}

TEST(DoodleFormat, AnEmptyDocumentRoundTrips) {
    Document doc(QSize(70, 33), QColor(1, 2, 3));
    const DocumentContent original = doc.content();
    EXPECT_FALSE(original.view.value_or(ViewState{}).flipH);
    const auto loaded = parse(saved(original));
    ASSERT_TRUE(loaded.ok());
    expectSameContent(original, loaded.value().content);
    EXPECT_FALSE(loaded.value().content.state.selection.has_value());
}

TEST(DoodleFormat, DeepFoldersRefused) {
    const auto nested = [](int levels) {
        DocumentContent c;
        LayerStack& s = c.state.layers;
        s = LayerStack(QSize(8, 8));
        LayerId parent = kNoLayer;
        for (int i = 0; i < levels; ++i)
            parent = s.insert(s.makeFolder(QStringLiteral("f")), parent, -1);
        c.state.current = s.insert(s.makeRaster(QStringLiteral("inside")), parent, -1);
        return c;
    };
    EXPECT_TRUE(parse(saved(nested(10))).ok());
    const auto deeper = parse(saved(nested(11)));
    ASSERT_FALSE(deeper.ok());
    EXPECT_EQ(deeper.error().kind, FileError::Kind::Corrupt);
}

TEST(DoodleFormat, DocumentSurvivesSaveAndOpen) {
    Document doc(richContent());
    Document again(parse(saved(doc.content())).value().content);
    expectSameContent(doc.content(), again.content());
    EXPECT_EQ(again.currentLayerId(), doc.currentLayerId());
    const auto added = again.addLayer();
    ASSERT_TRUE(added.ok());
    EXPECT_GE(added.value().value(), doc.content().state.layers.nextIdValue());
}

// A layer keeps its pixels past the canvas edge, and Select Layer Region took those too: the file then didn't open.
TEST(DoodleFormat, EdgeSelectionRoundTrips) {
    Document doc(QSize(200, 100), Qt::white);
    ASSERT_TRUE(doc.fillLayer(doc.currentLayerId(), Qt::red).ok());
    ASSERT_TRUE(doc.moveLayerExactly(doc.currentLayerId(), transform::Turn::None, QPoint(-150, 0)).ok());
    ASSERT_TRUE(doc.selectionFromLayer(doc.currentLayerId()).ok());
    const auto reopened = parse(saved(doc.content()));
    ASSERT_TRUE(reopened.ok());
    expectSavesSafely(reopened.value().content);
    const auto& selection = reopened.value().content.state.selection;
    ASSERT_TRUE(selection);
    EXPECT_EQ(selection->bounds(true), QRect(0, 0, 50, 100));
}

TEST(DoodleFormat, FileRoundTripAndSniffing) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const DocumentContent original = richContent();
    const QString path = dir.filePath(QStringLiteral("picture.doodle"));
    ASSERT_TRUE(io::saveFile(original, path, DoodleFormat()).ok());
    auto loaded = io::loadFile(path);
    ASSERT_TRUE(loaded.ok()) << qPrintable(loaded.error().describe());
    expectSameContent(original, loaded.value().content);

    const QString odd = dir.filePath(QStringLiteral("picture.bin"));
    ASSERT_TRUE(QFile::copy(path, odd));
    loaded = io::loadFile(odd);
    ASSERT_TRUE(loaded.ok());
    expectSameContent(original, loaded.value().content);
}

TEST(DoodleFormat, FailedSaveLeavesTheOldFileAlone) {
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("keep.doodle"));
    ASSERT_TRUE(io::saveFile(richContent(), path, DoodleFormat()).ok());
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    const QByteArray before = f.readAll();
    f.close();

    class Failing : public DoodleFormat {
    public:
        FileResult<> write(const DocumentContent&, QIODevice& d, const ExportOptions&) const override {
            d.write("partial", 7);
            return FileResult<>::failure({FileError::Kind::CannotWrite, QStringLiteral("disk full")});
        }
    };
    const auto r = io::saveFile(richContent(), path, Failing());
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().kind, FileError::Kind::CannotWrite);
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    EXPECT_EQ(f.readAll(), before);
    EXPECT_EQ(QDir(dir.path()).entryList(QDir::Files).size(), 1);

    const auto missing = io::saveFile(richContent(), dir.filePath(QStringLiteral("no/such/dir/x.doodle")), DoodleFormat());
    ASSERT_FALSE(missing.ok());
    EXPECT_EQ(missing.error().kind, FileError::Kind::CannotWrite);
}

TEST(DoodleFormat, NotOurFiles) {
    EXPECT_EQ(parse({}).error().kind, FileError::Kind::NotADoodleFile);
    EXPECT_EQ(parse(QByteArray("this is certainly not a picture, but long enough")).error().kind, FileError::Kind::NotADoodleFile);
    EXPECT_EQ(parse(QByteArray("\x89PNG\r\n\x1a\n", 8)).error().kind, FileError::Kind::NotADoodleFile);
}

TEST(DoodleFormat, OtherVersionsRefused) {
    const doodlebold::testing::EarlierTileCodecs earlier;  // an earlier version's files
    const QByteArray good = saved(richContent());
    EXPECT_EQ(quint8(good[8]), DoodleFormat::kVersion);
    EXPECT_TRUE(parse(good).ok());
    expectSavesSafely(parse(good).value().content);  // version 10
    QTemporaryDir dir;
    // earlier builds' 1 … 9, 11 (a canvas with frames), and 29, past the newest (28, kModelledTilesVersion)
    for (const int version : {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 11, 12, 19, 29}) {
        QByteArray file = good;
        file[8] = static_cast<char>(version);
        const auto r = parse(file);
        ASSERT_FALSE(r.ok()) << version;
        EXPECT_EQ(r.error().kind, FileError::Kind::UnsupportedVersion) << version;
        EXPECT_TRUE(r.error().describe().startsWith(QStringLiteral("The file was saved by a different version of Doodlebold")));
        const QString path = dir.filePath(QStringLiteral("v%1.doodle").arg(version));
        QFile out(path);
        ASSERT_TRUE(out.open(QIODevice::WriteOnly));
        out.write(file);
        out.close();
        const auto opened = io::loadFile(path);
        ASSERT_FALSE(opened.ok()) << "opening the file itself: " << version;
        EXPECT_EQ(opened.error().kind, FileError::Kind::UnsupportedVersion) << version;
    }
}

TEST(DoodleFormat, EveryTruncationIsAnError) {
    const QByteArray file = saved(richContent());
    ASSERT_GT(file.size(), 200);
    for (qsizetype n = 0; n < file.size(); n += (n < 3000 ? 1 : 97)) {
        const auto r = parse(file.left(n));
        ASSERT_FALSE(r.ok()) << "cut at " << n;
    }
    const auto r = parse(file.left(file.size() - 1));
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().kind, FileError::Kind::Truncated);
}

TEST(DoodleFormat, EverySingleByteChangeIsDetected) {
    const QByteArray file = saved(richContent());
    const qsizetype step = std::max<qsizetype>(1, file.size() / 2500);
    for (qsizetype i = 0; i < file.size(); i += step) {
        QByteArray damaged = file;
        damaged[i] = static_cast<char>(damaged[i] ^ 0x5A);
        const auto r = parse(damaged);
        ASSERT_FALSE(r.ok()) << "flipped byte " << i;
    }
}

TEST(DoodleFormat, DataAfterTheEndIsAnError) {
    const auto r = parse(saved(richContent()) + QByteArray("x"));
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().kind, FileError::Kind::Corrupt);
}

TEST(DoodleFormat, ImpossibleContentRefused) {
    const QByteArray file = saved(richContent());
    const std::vector<Chunk> good = chunksOf(file);
    ASSERT_GE(good.size(), 5u);
    ASSERT_TRUE(parse(build(file, good)).ok());

    const auto withManifest = [&](const std::function<void(QJsonObject&)>& edit) {
        std::vector<Chunk> chunks = good;
        QJsonObject m = manifestOf(chunks[0]);
        edit(m);
        chunks[0] = manifestChunk(m);
        return parse(build(file, chunks));
    };
    const auto expectCorrupt = [](const FileResult<LoadedDocument>& r, const char* what) {
        ASSERT_FALSE(r.ok()) << what;
        EXPECT_EQ(r.error().kind, FileError::Kind::Corrupt) << what;
    };

    expectCorrupt(withManifest([](QJsonObject& m) { m["width"] = 0; }), "zero width");
    expectCorrupt(withManifest([](QJsonObject& m) { m["height"] = 1 << 30; }), "huge height");
    expectCorrupt(withManifest([](QJsonObject& m) { m["width"] = 1.5; }), "fractional width");
    expectCorrupt(withManifest([](QJsonObject& m) { m["background"] = QJsonObject{{"mode", "mauve"}, {"color", "#808080"}}; }),
                  "unknown background mode");
    expectCorrupt(withManifest([](QJsonObject& m) { m["background"] = QJsonObject{{"mode", "color"}, {"color", "no"}}; }),
                  "background colour");
    expectCorrupt(withManifest([](QJsonObject& m) { m["resolution"] = 0; }), "zero resolution");
    expectCorrupt(withManifest([](QJsonObject& m) { m["resolution"] = "high"; }), "resolution not a number");
    expectCorrupt(withManifest([](QJsonObject& m) { m.remove("background"); }), "no background");
    expectCorrupt(withManifest([](QJsonObject& m) { m.remove("resolution"); }), "no resolution");
    expectCorrupt(withManifest([](QJsonObject& m) { m["currentLayer"] = 999; }), "unknown current layer");
    expectCorrupt(withManifest([](QJsonObject& m) { m["nextLayerId"] = 1; }), "id counter below used ids");
    expectCorrupt(withManifest([](QJsonObject& m) { m["layers"] = QJsonArray(); }), "no layers");
    expectCorrupt(withManifest([](QJsonObject& m) { m["layers"] = 5; }), "layers not a list");
    expectCorrupt(withManifest([](QJsonObject& m) {
                      QJsonArray l = m["layers"].toArray();
                      QJsonObject first = l[0].toObject();
                      first["opacity"] = 101;
                      l[0] = first;
                      m["layers"] = l;
                  }),
                  "opacity above 100");
    expectCorrupt(withManifest([](QJsonObject& m) {
                      QJsonArray l = m["layers"].toArray();
                      QJsonObject first = l[0].toObject();
                      first["mode"] = 99;
                      l[0] = first;
                      m["layers"] = l;
                  }),
                  "unknown old blend mode number");
    expectCorrupt(withManifest([](QJsonObject& m) {
                      QJsonArray l = m["layers"].toArray();
                      QJsonObject first = l[0].toObject();
                      first["mode"] = "mauve";
                      l[0] = first;
                      m["layers"] = l;
                  }),
                  "unknown blend mode name");
    expectCorrupt(withManifest([](QJsonObject& m) {
                      QJsonArray l = m["layers"].toArray();
                      QJsonObject first = l[0].toObject();
                      first["mode"] = 0;
                      l[0] = first;
                      m["layers"] = l;
                  }),
                  "raster layer in Pass Through");
    expectCorrupt(withManifest([](QJsonObject& m) {
                      QJsonArray l = m["layers"].toArray();
                      QJsonObject second = l[1].toObject();
                      second["id"] = l[0].toObject()["id"];
                      l[1] = second;
                      m["layers"] = l;
                  }),
                  "duplicate layer id");
    expectCorrupt(withManifest([](QJsonObject& m) {
                      QJsonObject inner = m["layers"].toArray()[0].toObject();
                      for (int i = 0; i < 400; ++i) {
                          QJsonObject f;
                          f["id"] = 5000 + i;
                          f["kind"] = "folder";
                          f["name"] = "f";
                          f["mode"] = 0;
                          f["opacity"] = 100;
                          f["visible"] = f["clipping"] = f["preserveOpacity"] = f["locked"] = f["expanded"] = false;
                          f["children"] = QJsonArray{inner};
                          inner = f;
                      }
                      m["layers"] = QJsonArray{inner};
                      m["nextLayerId"] = 9000;
                  }),
                  "folders nested without limit");
    {
        std::vector<Chunk> chunks = good;
        chunks[0].payload = QByteArray("\x7f\xff\xff\xff\x78\x9c", 6);
        expectCorrupt(parse(build(file, chunks)), "manifest claiming 2 GiB");
    }
    {
        std::vector<Chunk> chunks = good;
        std::swap(chunks[1], chunks[2]);
        expectCorrupt(parse(build(file, chunks)), "layer chunks out of order");
    }
    {
        std::vector<Chunk> chunks = good;
        chunks.erase(chunks.begin() + 1);
        expectCorrupt(parse(build(file, chunks)), "layer chunk missing");
    }
    {
        std::vector<Chunk> chunks = good;
        QByteArray& p = chunks[1].payload;
        ASSERT_GT(p.size(), 20);
        p[11] = 0x7f;
        expectCorrupt(parse(build(file, chunks)), "tile beyond how far a layer reaches");
    }
    {
        std::vector<Chunk> chunks = good;
        chunks[1].payload[4] = 0x7f;
        expectCorrupt(parse(build(file, chunks)), "tile count");
    }
    {
        std::vector<Chunk> chunks = good;
        QByteArray& p = chunks[1].payload;
        p[4] = p[5] = p[6] = static_cast<char>(0xff);
        p[7] = 0x7f;
        expectCorrupt(parse(build(file, chunks)), "more tiles than the chunk has bytes for");
    }
    {
        std::vector<Chunk> chunks = good;
        QByteArray& p = chunks[1].payload;
        for (int i = 24; i < std::min<int>(static_cast<int>(p.size()), 60); ++i)
            p[i] = static_cast<char>(0xEE);
        expectCorrupt(parse(build(file, chunks)), "garbage tile");
    }
    {
        std::vector<Chunk> chunks = good;
        chunks.erase(chunks.end() - 2);
        expectCorrupt(parse(build(file, chunks)), "selection missing");
    }
    {
        std::vector<Chunk> chunks = good;
        chunks.pop_back();
        EXPECT_FALSE(parse(build(file, chunks)).ok());
    }
}

// A tile packed with the codecs before Split (Raw, PlanesDelta), a layer's or a mask's, whose zlib stream holds more than its prefix
// claims, or less, is damage: it is inflated into what a tile holds and no further, never into whatever the stream holds.
TEST(DoodleFormat, OlderCodecsBoundTheirStreams) {
    constexpr char kRaw = 0;          // Codec::Raw: a blob's first byte
    constexpr char kPlanesDelta = 1;  // Codec::PlanesDelta
    constexpr int kTileBytes = int(sizeof(Tile{}.px));
    constexpr int kMaskTileBytes = int(sizeof(SelectionTile{}.v));
    constexpr int kOverrun = 1 << 20;  // a MB of zeros past the claim, a KB or so packed
    DocumentContent c = richContent();
    c.state.layers.root().children[0].mask = SelectionMask(c.size());
    const QByteArray file = saved(c);
    const std::vector<Chunk> good = chunksOf(file);
    ASSERT_EQ(good[1].type, QByteArray("LAYR"));
    ASSERT_EQ(good[2].type, QByteArray("LMSK"));
    // The background's pixels, or its mask, made one tile at the canvas's corner packed with `codec` as `stream`.
    const auto withTile = [&](bool mask, char codec, const QByteArray& stream) {
        std::vector<Chunk> chunks = good;
        io::ByteWriter w(io::ByteOrder::Little);
        const QByteArray blob = QByteArray(1, codec) + stream;
        w.bytes(chunks[mask ? 2 : 1].payload.left(4));  // the layer's id
        w.u32(1);
        w.i32(0);
        w.i32(0);
        if (mask)
            w.u8(0);  // a tile with values, not a full one
        w.u32(std::uint32_t(blob.size()));
        w.bytes(blob);
        chunks[mask ? 2 : 1].payload = w.data();
        return parse(build(file, chunks));
    };
    // A zlib stream of `values` bytes of 1s behind a prefix claiming `claimed`.
    const auto stream = [](int values, int claimed) {
        QByteArray z = qCompress(QByteArray(values, '\1'));
        for (int i = 0; i < 4; ++i)
            z[i] = char(std::uint32_t(claimed) >> (8 * (3 - i)));
        return z;
    };
    for (const bool mask : {false, true})
        for (const char codec : {kRaw, kPlanesDelta}) {
            const int bytes = mask ? kMaskTileBytes : kTileBytes;
            const QString what = QStringLiteral("%1, codec %2").arg(mask ? "mask" : "layer").arg(int(codec));
            ASSERT_TRUE(withTile(mask, codec, stream(bytes, bytes)).ok()) << qPrintable(what);
            for (const int holds : {bytes + kOverrun, bytes + 1, bytes - 1}) {
                const auto loaded = withTile(mask, codec, stream(holds, bytes));
                ASSERT_FALSE(loaded.ok()) << qPrintable(what) << " holding " << holds;
                EXPECT_EQ(loaded.error().kind, FileError::Kind::Corrupt) << qPrintable(what) << " holding " << holds;
            }
        }
}

TEST(DoodleFormat, LongChunkIsTruncation) {
    QByteArray file = saved(richContent());
    // First chunk's length field (offset 12 + 4) set to nearly 3 GiB: must stop at the end of the file, not allocate.
    file[12 + 4 + 3] = 0x7f;
    const auto r = parse(file);
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().kind, FileError::Kind::Truncated);
}

TEST(DoodleFormat, TileCodecsBothOccur) {
    DocumentContent c;
    c.state.layers = LayerStack(QSize(128, 64));
    LayerNode n = c.state.layers.makeRaster(QStringLiteral("L"));
    n.pixels = TiledImage(c.state.layers.size());
    for (int y = 0; y < 64; ++y)
        for (int x = 0; x < 64; ++x) {
            Channel* a = n.pixels.writableTile(0, 0)->at(x, y);
            a[0] = a[1] = a[2] = fromUnorm8(x * 4);
            a[3] = kChannelOne;
            Channel* b = n.pixels.writableTile(1, 0)->at(x, y);
            b[0] = b[1] = b[2] = static_cast<Channel>(x * 251 + y * 3);
            b[3] = kChannelOne;
        }
    c.state.current = c.state.layers.insert(std::move(n), kNoLayer, -1);
    const auto loaded = parse(saved(c));
    ASSERT_TRUE(loaded.ok());
    expectSameContent(c, loaded.value().content);
}

namespace {

const LayerNode* firstRasterOf(const DocumentContent& c) {
    const LayerNode* found = nullptr;
    c.state.layers.forEach([&](const LayerNode& n) {
        if (!found && !n.isFolder())
            found = &n;
    });
    return found;
}

LayerNode* firstRaster(DocumentContent& c) {
    return const_cast<LayerNode*>(firstRasterOf(c));
}

}

TEST(DoodleFormat, LayerPaperRoundTrips) {
    DocumentContent c = richContent();
    LayerNode* a = firstRaster(c);
    ASSERT_NE(a, nullptr);
    a->props.paper = {QStringLiteral("Wasser Farbe é"), 80, 300};
    QByteArray file = saved(c);
    const auto loaded = parse(file);
    ASSERT_TRUE(loaded.ok()) << qPrintable(loaded.error().describe());
    expectSavesSafely(loaded.value().content);
    expectSameContent(c, loaded.value().content);
    EXPECT_EQ(firstRasterOf(loaded.value().content)->props.paper, a->props.paper);

    a->props.paper = {QString(), 80, 300};
    const auto kept = parse(saved(c));
    ASSERT_TRUE(kept.ok());
    EXPECT_EQ(firstRasterOf(kept.value().content)->props.paper, a->props.paper);
}

TEST(DoodleFormat, LayerPaperInTheManifestIsChecked) {
    DocumentContent c = richContent();
    firstRaster(c)->props.paper = {QStringLiteral("Weave"), 15, 100};
    QByteArray file = saved(c);
    const std::vector<Chunk> good = chunksOf(file);
    const auto withPaper = [&](const std::function<void(QJsonObject&)>& edit) {
        std::vector<Chunk> chunks = good;
        QJsonObject m = manifestOf(chunks[0]);
        QJsonArray layers = m["layers"].toArray();
        const std::function<bool(QJsonArray&)> editFirstRaster = [&](QJsonArray& list) {
            for (auto&& i : list) {
                QJsonObject o = i.toObject();
                if (o.contains("paper")) {
                    QJsonObject paper = o["paper"].toObject();
                    edit(paper);
                    o["paper"] = paper;
                    i = o;
                    return true;
                }
                if (o["kind"] == "folder") {
                    QJsonArray kids = o["children"].toArray();
                    if (editFirstRaster(kids)) {
                        o["children"] = kids;
                        i = o;
                        return true;
                    }
                }
            }
            return false;
        };
        EXPECT_TRUE(editFirstRaster(layers));
        m["layers"] = layers;
        chunks[0] = manifestChunk(m);
        QByteArray bytes = build(file, chunks);
        return parse(bytes);
    };
    EXPECT_TRUE(withPaper([](QJsonObject&) {}).ok());
    EXPECT_FALSE(withPaper([](QJsonObject& p) { p["scale"] = 9; }).ok()) << "scale below 10";
    EXPECT_FALSE(withPaper([](QJsonObject& p) { p["scale"] = 501; }).ok());
    EXPECT_FALSE(withPaper([](QJsonObject& p) { p["intensity"] = 101; }).ok());
    EXPECT_FALSE(withPaper([](QJsonObject& p) { p["texture"] = 3; }).ok());
}

TEST(DoodleFormat, EveryBlendModeHasItsOwnStoredName) {
    QSet<QString> keys;
    for (int m = 0; m < kBlendModeCount; ++m) {
        const auto mode = static_cast<BlendMode>(m);
        EXPECT_EQ(blendModeInfo(mode).mode, mode);
        const QString key = QString::fromLatin1(blendModeInfo(mode).key);
        keys.insert(key);
        EXPECT_EQ(blendModeFromKey(key), mode);
    }
    EXPECT_EQ(keys.size(), kBlendModeCount);
    EXPECT_FALSE(blendModeFromKey(QStringLiteral("mauve")));
}

TEST(DoodleFormat, ContentFarPastTheCanvasIsKept) {
    // px past the canvas, far beyond the 5120 px a layer once ended at
    constexpr int kFar = 3'000'000;
    DocumentContent original = richContent();
    TiledImage& px = original.state.layers.root().children[0].pixels;
    const QRect part(0, 0, 70, 40);
    px = transform::composeOver(px, transform::moveExactly(px, part, transform::Turn::None, QPoint(kFar, -kFar)));
    px = transform::composeOver(px, transform::moveExactly(px, part, transform::Turn::None, QPoint(-kFar, kFar)));

    const auto loaded = parse(saved(original));
    ASSERT_TRUE(loaded.ok()) << qPrintable(loaded.error().describe());
    expectSameContent(original, loaded.value().content);
    const TiledImage& back = loaded.value().content.state.layers.root().children[0].pixels;
    EXPECT_EQ(back.contentBounds(true), px.contentBounds(true));
    for (const QPoint& at : {QPoint(kFar, -kFar), QPoint(kFar + 69, -kFar + 39), QPoint(-kFar + 33, kFar + 21)})
        EXPECT_EQ(back.pixel(at.x(), at.y()), px.pixel(at.x(), at.y())) << at.x() << "," << at.y();
}

namespace {

// A canvas whose first layer's mask holds `past` past the canvas (tile coordinates, a corner of each tile set) and, at the right
// edge, a column just past it inside the canvas's own edge tile, as moving a mask past the edge leaves it.
DocumentContent offCanvasMaskContent(const std::vector<TileCoord>& past, bool edgeColumn) {
    DocumentContent c = richContent();
    LayerNode* layer = &c.state.layers.root().children.front();
    while (layer->isFolder())
        layer = &layer->children.front();
    SelectionMask mask = selection::rectangle(c.size(), QRectF(4, 4, 10, 10), false);
    mask.keepOffCanvas();
    for (const TileCoord t : past)
        mask.writableTile(t.x, t.y)->v[0] = SelectionMask::kOne;
    if (edgeColumn) {
        const int x = c.size().width();  // just past the canvas, in its edge tile when the width isn't a multiple of 64
        const int tx = TiledImage::tileOf(x);
        if (tx * Tile::kSize < x) {
            SelectionTile* t = mask.writableTile(tx, 0);
            t->row(1)[x - tx * Tile::kSize] = SelectionMask::kOne / 2;
        }
    }
    mask.squeeze();
    layer->mask = mask;
    return c;
}

const LayerNode& firstRaster(const LayerStack& layers) {
    const LayerNode* n = &layers.root().children.front();
    while (n->isFolder())
        n = &n->children.front();
    return *n;
}

}

// A mask holding something past the canvas is written as kOffCanvasMaskVersion, and opens with it all, to the last byte.
TEST(DoodleFormat, OffCanvasMaskRoundTrips) {
    const doodlebold::testing::EarlierTileCodecs earlier;  // an earlier version's files
    const DocumentContent c = offCanvasMaskContent({{-2, 0}, {0, -1}, {5, 5}, {-1000, 3}}, false);
    ASSERT_TRUE(firstRaster(c.state.layers).mask->holdsOffCanvas());
    const QByteArray file = saved(c);
    EXPECT_EQ(quint8(file[8]), DoodleFormat::kOffCanvasMaskVersion);
    const auto loaded = parse(file);
    ASSERT_TRUE(loaded.ok()) << qPrintable(loaded.error().describe());
    expectSavesSafely(loaded.value().content);
    const SelectionMask& mask = *firstRaster(loaded.value().content.state.layers).mask;
    EXPECT_TRUE(mask.keepsOffCanvas());
    EXPECT_EQ(mask, *firstRaster(c.state.layers).mask);
    EXPECT_EQ(mask.tile(-1000, 3)->v[0], SelectionMask::kOne);
}

// Past the canvas inside its own edge tile counts too: an older reader would set it to 0.
TEST(DoodleFormat, EdgeTileOffCanvasMaskKept) {
    const doodlebold::testing::EarlierTileCodecs earlier;  // an earlier version's files
    const DocumentContent c = offCanvasMaskContent({}, true);
    ASSERT_NE(c.size().width() % Tile::kSize, 0) << "the canvas's right edge must fall inside a tile";
    ASSERT_TRUE(firstRaster(c.state.layers).mask->holdsOffCanvas());
    const QByteArray file = saved(c);
    EXPECT_EQ(quint8(file[8]), DoodleFormat::kOffCanvasMaskVersion);
    const auto loaded = parse(file);
    ASSERT_TRUE(loaded.ok()) << qPrintable(loaded.error().describe());
    EXPECT_EQ(*firstRaster(loaded.value().content.state.layers).mask, *firstRaster(c.state.layers).mask);
}

// A mask that ends at the canvas keeps the file at the version it was, which earlier builds open, and opens as before: a layer's mask
// that keeps what is moved past the canvas from then on.
TEST(DoodleFormat, OnCanvasMaskKeepsOldVersion) {
    const doodlebold::testing::EarlierTileCodecs earlier;  // an earlier version's files
    const DocumentContent c = offCanvasMaskContent({}, false);
    const QByteArray file = saved(c);
    EXPECT_EQ(quint8(file[8]), DoodleFormat::kVersion);
    const auto loaded = parse(file);
    ASSERT_TRUE(loaded.ok()) << qPrintable(loaded.error().describe());
    expectSameContent(c, loaded.value().content);
    EXPECT_TRUE(firstRaster(loaded.value().content.state.layers).mask->keepsOffCanvas());
}

// Before kOffCanvasMaskVersion a mask's tile past the canvas is damage, as it always was; a selection's is in every version.
TEST(DoodleFormat, OffCanvasTilesNeedTheVersion) {
    QByteArray file = saved(offCanvasMaskContent({{-2, 0}}, false));
    file[8] = static_cast<char>(DoodleFormat::kVersion);
    const auto old = parse(file);
    ASSERT_FALSE(old.ok());
    EXPECT_EQ(old.error().kind, FileError::Kind::Corrupt);

    DocumentContent c = richContent();
    SelectionMask past = selection::rectangle(c.size(), QRectF(4, 4, 10, 10), false);
    past.keepOffCanvas();
    past.writableTile(-1, 0)->v[0] = SelectionMask::kOne;
    c.state.selection = past;  // a selection never holds this; written as if it did
    QByteArray withSelection = saved(c);
    withSelection[8] = static_cast<char>(DoodleFormat::kOffCanvasMaskVersion);
    const auto refused = parse(withSelection);
    ASSERT_FALSE(refused.ok());
    EXPECT_EQ(refused.error().kind, FileError::Kind::Corrupt);
}

// A mask's tile past the farthest a layer keeps is damage even in kOffCanvasMaskVersion.
TEST(DoodleFormat, MaskTileTooFarRefused) {
    const int beyond = TiledImage::tileOf(TiledImage::kOffCanvas) + 2;
    const auto parsed = parse(saved(offCanvasMaskContent({{-beyond, 0}}, false)));
    ASSERT_FALSE(parsed.ok());
    EXPECT_EQ(parsed.error().kind, FileError::Kind::Corrupt);
}

namespace {

// A device that can't go back, as a pipe is: the version can't be marked once the masks are written.
class Pipe : public QIODevice {
public:
    explicit Pipe(QByteArray& bytes) : m_bytes(bytes) { open(QIODevice::WriteOnly); }
    bool isSequential() const override { return true; }

protected:
    qint64 readData(char*, qint64) override { return -1; }
    qint64 writeData(const char* data, qint64 n) override {
        m_bytes.append(data, n);
        return n;
    }

private:
    QByteArray& m_bytes;
};

}

// Written where the version can't be marked after, a mask keeps the canvas's part alone, so the file opens as the version it says.
TEST(DoodleFormat, PipeGetsCanvasPartOfMask) {
    const DocumentContent c = offCanvasMaskContent({{-2, 0}}, true);
    QByteArray bytes;
    Pipe out(bytes);
    ASSERT_TRUE(DoodleFormat().write(c, out, {}).ok());
    EXPECT_EQ(quint8(bytes[8]), DoodleFormat::kVersion);
    const auto loaded = parse(bytes);
    ASSERT_TRUE(loaded.ok()) << qPrintable(loaded.error().describe());
    const SelectionMask& mask = *firstRaster(loaded.value().content.state.layers).mask;
    EXPECT_FALSE(mask.holdsOffCanvas());
    EXPECT_EQ(mask, firstRaster(c.state.layers).mask->onCanvas());
}

namespace {

// Saves as Save and Save As do (saveKeepingFrames) into `dir`, and opens the file again.
FileResult<LoadedDocument> savedAndOpened(const DocumentContent& c, const QTemporaryDir& dir, const QString& name) {
    const QString path = dir.filePath(name);
    if (auto done = DoodleFormat::saveKeepingFrames(c, path); !done)
        return FileResult<LoadedDocument>::failure(done.error());
    return io::loadFile(path);
}

QByteArray fileBytes(const QString& path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

// How far halfPastContent moves its first layer (px): half richContent's canvas, past its top right.
constexpr QPoint kHalfPast(100, -75);

// richContent with its first layer, painted over the whole canvas, moved half past the canvas's top right.
DocumentContent halfPastContent() {
    DocumentContent c = richContent();
    TiledImage& px = c.state.layers.root().children[0].pixels;
    px = transform::moveExactly(px, px.contentBounds(true), transform::Turn::None, kHalfPast);
    return c;
}

}

// Save keeps a layer moved half past the canvas as exactly its part on the canvas, and nothing past it; the canvas open keeps it all.
TEST(DoodleFormat, SaveKeepsOnlyTheCanvasPart) {
    DocumentContent c = halfPastContent();
    constexpr int kFar = 100'000;  // px: far past the canvas, many tiles from its edge
    TiledImage& px = c.state.layers.root().children[0].pixels;
    px = transform::composeOver(px, transform::moveExactly(px, QRect(120, 0, 40, 30), transform::Turn::None, QPoint(kFar, kFar)));
    const TileMap tilesBefore = c.state.layers.root().children[0].pixels.tiles();
    ASSERT_TRUE(holdsPastCanvas(c.state.layers.root().children, c.size()));
    QTemporaryDir dir;
    const auto loaded = savedAndOpened(c, dir, QStringLiteral("half.doodle"));
    ASSERT_TRUE(loaded) << qPrintable(loaded.error().describe());
    const DocumentContent& back = loaded.value().content;
    // The version a canvas with nothing past it has: Modelled tiles' (kModelledTilesVersion), not kOffCanvasMaskVersion.
    EXPECT_EQ(quint8(fileBytes(dir.filePath(QStringLiteral("half.doodle")))[8]), DoodleFormat::kModelledTilesVersion);
    expectCanvasPartOf(c.state.layers.root().children, back.state.layers.root().children, c.size());
    EXPECT_FALSE(holdsPastCanvas(back.state.layers.root().children, back.size()));
    EXPECT_TRUE(*back.state.selection == *c.state.selection);
    EXPECT_EQ(back.state.current, c.state.current);
    EXPECT_EQ(back.state.background, c.state.background);
    EXPECT_EQ(back.state.layers.nextIdValue(), c.state.layers.nextIdValue());
    // the content saved from is as it was: the same tiles, past the canvas too
    const TileMap& tilesAfter = c.state.layers.root().children[0].pixels.tiles();
    ASSERT_EQ(tilesAfter.size(), tilesBefore.size());
    for (const auto& [coord, t] : tilesBefore)
        EXPECT_EQ(tilesAfter.at(coord), t) << coord.x << "," << coord.y;
}

// The canvas's right and bottom edges cut tiles at every offset from 0 to 63 px: each cut tile keeps exactly its part on the canvas,
// layer and mask alike, with paint and mask values in every tile round the canvas, before it (negative tiles) and past it.
TEST(DoodleFormat, SaveCropsAtEveryEdgeOffset) {
    // the height's offset steps through every value too, in another order than the width's: 37 has no factor in common with 64
    constexpr int kHeightStep = 37;
    QTemporaryDir dir;
    std::mt19937 random(5);
    for (int offset = 0; offset < Tile::kSize; ++offset) {
        SCOPED_TRACE(offset);
        const QSize canvas(Tile::kSize + offset, Tile::kSize + offset * kHeightStep % Tile::kSize);
        DocumentContent c;
        c.state.layers = LayerStack(canvas);
        LayerNode n = c.state.layers.makeRaster(QStringLiteral("noise"));
        n.pixels = TiledImage(canvas);
        SelectionMask mask(canvas);
        mask.keepOffCanvas();
        for (int ty = -1; ty <= n.pixels.tilesY(); ++ty)
            for (int tx = -1; tx <= n.pixels.tilesX(); ++tx) {
                for (Channel& v : n.pixels.writableTile(tx, ty)->px)
                    v = Channel(random() % (kChannelOne + 1));
                for (std::uint16_t& v : mask.writableTile(tx, ty)->v)
                    v = std::uint16_t(random() % (SelectionMask::kOne + 1));
            }
        mask.squeeze();
        n.mask = mask;
        c.state.current = c.state.layers.insert(std::move(n), kNoLayer, -1);
        const auto loaded = savedAndOpened(c, dir, QStringLiteral("edge-%1.doodle").arg(offset));
        ASSERT_TRUE(loaded) << qPrintable(loaded.error().describe());
        expectCanvasPartOf(c.state.layers.root().children, loaded.value().content.state.layers.root().children, canvas);
        EXPECT_TRUE(loaded.value().content.state.layers.root().children[0].mask->keepsOffCanvas());
    }
}

// Masks past the canvas are saved as their canvas part, and with nothing else past it the file is the version it would be without
// them, which earlier builds open (not kOffCanvasMaskVersion); a mask that ends at the canvas is written as before.
TEST(DoodleFormat, SaveCropsMasksToTheCanvas) {
    const DocumentContent c = offCanvasMaskContent({{-2, 0}, {0, -1}, {5, 5}, {-1000, 3}}, true);
    ASSERT_TRUE(firstRaster(c.state.layers).mask->holdsOffCanvas());
    QTemporaryDir dir;
    const auto loaded = savedAndOpened(c, dir, QStringLiteral("masks.doodle"));
    ASSERT_TRUE(loaded) << qPrintable(loaded.error().describe());
    // The version a canvas with nothing past it has: Modelled tiles' (kModelledTilesVersion), not kOffCanvasMaskVersion.
    EXPECT_EQ(quint8(fileBytes(dir.filePath(QStringLiteral("masks.doodle")))[8]), DoodleFormat::kModelledTilesVersion);
    const SelectionMask& back = *firstRaster(loaded.value().content.state.layers).mask;
    EXPECT_FALSE(back.holdsOffCanvas());
    EXPECT_TRUE(back.keepsOffCanvas());
    EXPECT_EQ(back, firstRaster(c.state.layers).mask->onCanvas());
    expectCanvasPartOf(c.state.layers.root().children, loaded.value().content.state.layers.root().children, c.size());
}

// A canvas with nothing past it, a mask and a selection included, saves to the very bytes it did before saving cropped.
TEST(DoodleFormat, NothingPastSavesTheSameBytes) {
    DocumentContent c = offCanvasMaskContent({}, false);
    ASSERT_FALSE(holdsPastCanvas(c.state.layers.root().children, c.size()));
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("same.doodle"));
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(c, path));
    EXPECT_EQ(fileBytes(path), saved(c));
}

// A recovery copy brings back the canvas as it was, past the canvas too: only Save and Save As crop.
TEST(DoodleFormat, RecoveryCopyKeepsPastCanvas) {
    DocumentContent c = halfPastContent();
    c.state.layers.root().children[0].mask = offCanvasMaskContent({{-2, 0}, {9, 9}}, true).state.layers.root().children[0].mask;
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("recovery.doodle"));
    ASSERT_TRUE(DoodleFormat::writeRecoveryCopy(c, path));
    const auto loaded = DoodleFormat::loadRecoveryCopy(path);
    ASSERT_TRUE(loaded) << qPrintable(loaded.error().describe());
    const LayerNode& before = c.state.layers.root().children[0];
    const LayerNode& back = loaded.value().content.state.layers.root().children[0];
    ASSERT_EQ(back.pixels.tileCount(), before.pixels.tileCount());
    for (const auto& [coord, t] : before.pixels.tiles()) {
        const Tile* other = back.pixels.tile(coord.x, coord.y);
        ASSERT_TRUE(other) << coord.x << "," << coord.y;
        EXPECT_EQ(other->px, t->px) << coord.x << "," << coord.y;
    }
    EXPECT_EQ(*back.mask, *before.mask);
    EXPECT_TRUE(back.mask->holdsOffCanvas());
}

// Save As to another name, and Save over it again, write the canvas part each time; the canvas open keeps what is past it, so a
// move afterwards still brings it back, and saving after that move keeps what it brought onto the canvas.
TEST(DoodleFormat, SaveAsCropsAndCanvasKeepsAll) {
    QTemporaryDir dir;
    Document doc(halfPastContent());
    const LayerId moved = doc.content().state.layers.root().children[0].props.id;
    for (const QString& name : {QStringLiteral("first.doodle"), QStringLiteral("second.doodle"), QStringLiteral("second.doodle")}) {
        const auto loaded = savedAndOpened(doc.content(), dir, name);
        ASSERT_TRUE(loaded) << qPrintable(loaded.error().describe());
        expectCanvasPartOf(doc.content().state.layers.root().children, loaded.value().content.state.layers.root().children, doc.size());
    }
    const TiledImage before = doc.content().state.layers.root().children[0].pixels;
    ASSERT_TRUE(doc.moveLayersExactly({moved}, -kHalfPast));  // the half past the canvas comes back onto it
    const TiledImage returned = doc.content().state.layers.root().children[0].pixels;
    const QPoint corner(doc.size().width() - 1, 0);
    const QPoint from = corner + kHalfPast;  // where that pixel was, past the canvas
    ASSERT_NE(before.pixel(from.x(), from.y())[3], 0);
    EXPECT_EQ(returned.pixel(corner.x(), corner.y()), before.pixel(from.x(), from.y()));
    const auto again = savedAndOpened(doc.content(), dir, QStringLiteral("second.doodle"));
    ASSERT_TRUE(again) << qPrintable(again.error().describe());
    expectCanvasPartOf(doc.content().state.layers.root().children, again.value().content.state.layers.root().children, doc.size());
}

// The selection ends at the canvas: one drawn reaching past it is saved and opened as it is, holding nothing past it.
TEST(DoodleFormat, SavedSelectionEndsAtCanvas) {
    DocumentContent c = richContent();
    c.state.selection = selection::rectangle(c.size(), QRectF(-50, -40, 400, 100), true);
    ASSERT_FALSE(c.state.selection->holdsOffCanvas());
    QTemporaryDir dir;
    const auto loaded = savedAndOpened(c, dir, QStringLiteral("selection.doodle"));
    ASSERT_TRUE(loaded) << qPrintable(loaded.error().describe());
    const SelectionMask& back = *loaded.value().content.state.selection;
    EXPECT_TRUE(back == *c.state.selection);
    EXPECT_FALSE(back.holdsOffCanvas());
    EXPECT_TRUE(QRect(QPoint(0, 0), c.size()).contains(back.storedBounds(true)));
}

// ---- Split tiles (kSplitTilesVersion) ----

namespace {

// A layer of 16 tiles, each of another kind the split codec says something of (or nothing: noise), and one with every kind
// beside every other, so a file holds them all.
DocumentContent everyKindOfTile() {
    DocumentContent c;
    LayerStack& s = c.state.layers;
    s = LayerStack(QSize(8 * Tile::kSize, 2 * Tile::kSize));
    LayerNode layer = raster(s, QStringLiteral("Kinds"), BlendMode::Normal, 100);
    layer.pixels = TiledImage(s.size());
    std::mt19937 rng(27);
    const auto fillTile = [&](int tx, int ty, auto pixel) {
        Tile* t = layer.pixels.writableTile(tx, ty);
        for (int y = 0; y < Tile::kSize; ++y)
            for (int x = 0; x < Tile::kSize; ++x) {
                const std::array<int, 4> p = pixel(x, y);
                for (int k = 0; k < 4; ++k)
                    t->at(x, y)[k] = static_cast<Channel>(p[std::size_t(k)]);
            }
    };
    const auto level = [&] { return int(rng() % 256); };
    const auto straight = [](int r, int g, int b, int a) {
        const int alpha = fromUnorm8(a);
        return std::array<int, 4>{mulChannel(fromUnorm8(r), alpha), mulChannel(fromUnorm8(g), alpha), mulChannel(fromUnorm8(b), alpha),
                                  alpha};
    };
    scribble(layer.pixels, QRect(0, 0, Tile::kSize, Tile::kSize), 5);                                            // noise
    fillTile(1, 0, [&](int, int) { return std::array<int, 4>{level() * 257, level() * 257, level() * 257, kChannelOne}; });  // 8-bit
    fillTile(2, 0, [&](int, int) { return straight(level(), level(), level(), level()); });                                  // straight
    fillTile(3, 0, [&](int x, int y) {  // clear around a blob
        const int a = (x - 32) * (x - 32) + (y - 32) * (y - 32) < 300 ? 40000 + x * 7 : 0;
        return std::array<int, 4>{a / 3, a / 2, 0, a};
    });
    fillTile(4, 0,
             [&](int x, int y) { return std::array<int, 4>{((x / 8) % 3) * 21845, 1040 * ((y / 5) % 4), 0, kChannelOne}; });  // few colours
    fillTile(5, 0, [&](int, int) { return std::array<int, 4>{100, 200, 300, 400}; });  // flat
    fillTile(6, 0, [&](int x, int y) { return std::array<int, 4>{0, 0, 0, x == 9 && y == 40 ? 1 : 0}; });  // one value
    fillTile(7, 0, [&](int x, int y) {
        return std::array<int, 4>{kChannelOne - (x + y) % 3, (x * y) % 3, kChannelOne, kChannelOne};
    });  // edges of the range
    fillTile(0, 1, [&](int x, int y) {
        return std::array<int, 4>{(x + y) % 2 ? kChannelOne : 0, 0, (x + y) % 2 ? 0 : kChannelOne, kChannelOne};
    });
    fillTile(1, 1, [&](int x, int) { return std::array<int, 4>{x * 1000, x * 1000 + 1, 0, kChannelOne}; });  // colour above nothing
    fillTile(2, 1, [&](int x, int y) { return std::array<int, 4>{x * 900 + y * 7, (x + y) * 400, y * 1000, kChannelOne}; });  // gradient
    fillTile(3, 1, [&](int x, int y) { return std::array<int, 4>{x == 5 && y == 5 ? 9 : 0, 0, 0, 0}; });  // colour under clear
    c.state.current = s.insert(std::move(layer), kNoLayer, -1);
    return c;
}

}

TEST(DoodleFormat, StillsTakeTheModelledVersion) {
    const QByteArray file = saved(richContent());
    EXPECT_EQ(quint8(file[8]), DoodleFormat::kModelledTilesVersion);
    const auto loaded = parse(file);
    ASSERT_TRUE(loaded.ok()) << qPrintable(loaded.error().describe());
    expectSameContent(richContent(), loaded.value().content);
}

// Every kind of tile comes back to the bit through a file, and saving what was opened gives the same bytes.
TEST(DoodleFormat, EveryTileKindRoundTrips) {
    const DocumentContent original = everyKindOfTile();
    const QByteArray file = saved(original);
    EXPECT_EQ(quint8(file[8]), DoodleFormat::kModelledTilesVersion);
    const auto loaded = parse(file);
    ASSERT_TRUE(loaded.ok()) << qPrintable(loaded.error().describe());
    expectSameContent(original, loaded.value().content);
    EXPECT_EQ(saved(loaded.value().content), file);
}

// Split tiles in a file that says an earlier version are damage: no build before kSplitTilesVersion wrote them.
TEST(DoodleFormat, SplitRefusedInEarlierVersions) {
    QByteArray file;
    {
        const doodlebold::testing::SplitTileCodecs split;  // Split and Raw tiles alone, as version 27 files hold them
        file = saved(everyKindOfTile());
    }
    ASSERT_EQ(quint8(file[8]), DoodleFormat::kSplitTilesVersion);
    for (const std::uint32_t version : {DoodleFormat::kVersion, DoodleFormat::kOffCanvasMaskVersion}) {
        QByteArray older = file;
        older[8] = static_cast<char>(version);
        const auto loaded = parse(older);
        ASSERT_FALSE(loaded.ok()) << version;
        EXPECT_EQ(loaded.error().kind, FileError::Kind::Corrupt) << version;
    }
}

// Modelled tiles in a file that says an earlier version, Split's included, are damage: no build before kModelledTilesVersion wrote
// them.
TEST(DoodleFormat, ModelledRefusedInEarlierVersions) {
    const QByteArray file = saved(everyKindOfTile());
    ASSERT_EQ(quint8(file[8]), DoodleFormat::kModelledTilesVersion);
    for (const std::uint32_t version : {DoodleFormat::kVersion, DoodleFormat::kOffCanvasMaskVersion, DoodleFormat::kSplitTilesVersion}) {
        QByteArray older = file;
        older[8] = static_cast<char>(version);
        const auto loaded = parse(older);
        ASSERT_FALSE(loaded.ok()) << version;
        EXPECT_EQ(loaded.error().kind, FileError::Kind::Corrupt) << version;
    }
}

// The switch for tests writes what the builds of kSplitTilesVersion wrote: version 27, Split and Raw tiles, and it opens with the
// same pixels as the canvas written now.
TEST(DoodleFormat, SplitCodecsWriteVersion27) {
    const DocumentContent original = everyKindOfTile();
    QByteArray split;
    {
        const doodlebold::testing::SplitTileCodecs old;
        split = saved(original);
    }
    EXPECT_EQ(quint8(split[8]), DoodleFormat::kSplitTilesVersion);
    for (const Chunk& chunk : chunksOf(split)) {
        if (chunk.type != "LAYR")
            continue;
        io::ByteReader r(chunk.payload, io::ByteOrder::Little);
        r.u32();
        const std::uint32_t count = r.u32();
        constexpr std::uint8_t kModelled = 5;
        for (std::uint32_t i = 0; i < count; ++i) {
            r.i32();
            r.i32();
            const QByteArray blob = r.bytes(r.u32());
            ASSERT_TRUE(r.ok() && !blob.isEmpty());
            EXPECT_NE(std::uint8_t(blob[0]), kModelled);
        }
    }
    const auto before = parse(split);
    const auto now = parse(saved(original));
    ASSERT_TRUE(before.ok() && now.ok());
    expectSameContent(before.value().content, now.value().content);
    expectSameContent(original, now.value().content);
}

// The same canvas gives the same bytes however many cores pack it.
TEST(DoodleFormat, SameBytesOnEveryCoreCount) {
    const DocumentContent c = everyKindOfTile();
    const QByteArray onAll = saved(c);
    for (const int cores : {1, 2, 4}) {
        cpu_cores::setLimit(cores);
        EXPECT_EQ(saved(c), onAll) << cores << " cores";
    }
    cpu_cores::setLimit(0);
}

// A file as the builds before kSplitTilesVersion wrote it opens with the same pixels as the same canvas written now.
TEST(DoodleFormat, EarlierCodecsOpenTheSame) {
    const DocumentContent original = everyKindOfTile();
    QByteArray earlier;
    {
        const doodlebold::testing::EarlierTileCodecs old;
        earlier = saved(original);
    }
    EXPECT_EQ(quint8(earlier[8]), DoodleFormat::kVersion);
    const auto before = parse(earlier);
    const auto now = parse(saved(original));
    ASSERT_TRUE(before.ok() && now.ok());
    expectSameContent(before.value().content, now.value().content);
    expectSameContent(original, before.value().content);
}

// Every layer tile of a saved file is Modelled, Split or Raw, whichever of Modelled and Split is smaller, never larger than Raw: a
// tile neither can say anything of (noise) falls back to Raw.
TEST(DoodleFormat, TilesNeverLargerThanRaw) {
    const DocumentContent c = everyKindOfTile();
    const QByteArray file = saved(c);
    const LayerNode& layer = *firstRasterOf(c);
    constexpr std::uint8_t kRaw = 0;
    constexpr std::uint8_t kSplit = 4;
    constexpr std::uint8_t kModelled = 5;
    int raws = 0, splits = 0, modelled = 0;
    for (const Chunk& chunk : chunksOf(file)) {
        if (chunk.type != "LAYR")
            continue;
        io::ByteReader r(chunk.payload, io::ByteOrder::Little);
        r.u32();
        const std::uint32_t count = r.u32();
        for (std::uint32_t i = 0; i < count; ++i) {
            const int tx = r.i32(), ty = r.i32();
            const QByteArray blob = r.bytes(r.u32());
            ASSERT_TRUE(r.ok() && !blob.isEmpty());
            const auto codec = std::uint8_t(blob[0]);
            EXPECT_TRUE(codec == kRaw || codec == kSplit || codec == kModelled) << tx << "," << ty;
            QByteArray raw(int(sizeof(Tile::px)), Qt::Uninitialized);
            std::memcpy(raw.data(), layer.pixels.tile(tx, ty)->px.data(), sizeof(Tile::px));  // little-endian words, as Raw has them
            EXPECT_LE(blob.size(), 1 + qCompress(raw).size()) << tx << "," << ty;
            const std::uint16_t* px = layer.pixels.tile(tx, ty)->px.data();
            const qsizetype smaller = 1 + std::min(modelled_codec::pack(px).size(), split_codec::pack(px).size());
            if (codec == kRaw)
                EXPECT_GT(smaller, qsizetype(sizeof(Tile::px))) << tx << "," << ty;
            else
                EXPECT_EQ(blob.size(), smaller) << tx << "," << ty;
            raws += codec == kRaw;
            splits += codec == kSplit;
            modelled += codec == kModelled;
        }
    }
    EXPECT_GE(raws, 1) << "the noise tile falls back to Raw";
    EXPECT_GE(splits, 1) << "a tile Split packs smaller keeps Split";
    EXPECT_GE(modelled, 1);
}
