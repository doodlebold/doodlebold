#include "ThreadCheck.h"
#include "CompositeTestSupport.h"

#include "core/io/ByteIO.h"
#include "core/io/FileLimits.h"
#include "core/selection/SelectionOps.h"

#include <QBuffer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

// Layer styles in .doodle files (DoodleFormat::kStylesVersion): every setting comes back, and damage to them never touches the paint.
using namespace doodlebold;
using namespace doodlebold::testing;

namespace {

constexpr int kVersionAt = 8, kHeaderBytes = 12, kChunkHead = 12, kCrc = 4;

QByteArray saved(const DocumentContent& c) {
    QBuffer buf;
    buf.open(QIODevice::ReadWrite);
    const auto r = DoodleFormat().write(c, buf, {});
    EXPECT_TRUE(r.ok()) << (r.ok() ? "" : qPrintable(r.error().describe()));
    return buf.data();
}

FileResult<LoadedDocument> parse(const QByteArray& bytes) {
    QBuffer buf;
    buf.setData(bytes);
    buf.open(QIODevice::ReadOnly);
    return DoodleFormat().read(buf);
}

struct Placed {
    QByteArray type;
    qsizetype at = 0, size = 0;  // its payload
};

std::vector<Placed> chunksOf(const QByteArray& file) {
    io::ByteReader r(file, io::ByteOrder::Little);
    r.skip(kHeaderBytes);
    std::vector<Placed> out;
    qsizetype at = kHeaderBytes;
    while (!r.atEnd() && r.ok()) {
        Placed c;
        c.type = r.bytes(4);
        c.size = qsizetype(r.u64());
        c.at = at + kChunkHead;
        r.skip(std::size_t(c.size) + kCrc);
        at = c.at + c.size + kCrc;
        out.push_back(c);
    }
    return out;
}

int countOf(const QByteArray& file, const char* type) {
    return int(std::ranges::count_if(chunksOf(file), [&](const Placed& c) { return c.type == type; }));
}

QByteArray manifestJson(const QByteArray& file) {
    const Placed m = chunksOf(file).front();
    return qUncompress(file.mid(m.at, m.size));
}

// The file with another manifest, whole and with its checksum right: what is wrong is only what the manifest says.
QByteArray withManifest(const QByteArray& file, const QByteArray& json) {
    const Placed old = chunksOf(file).front();
    const QByteArray payload = qCompress(json);
    io::ByteWriter w(io::ByteOrder::Little);
    w.bytes(QByteArrayLiteral("MNFT"));
    w.u64(std::uint64_t(payload.size()));
    w.bytes(payload);
    std::uint32_t crc = io::crc32(0, reinterpret_cast<const std::uint8_t*>("MNFT"), 4);
    crc = io::crc32(crc, reinterpret_cast<const std::uint8_t*>(payload.constData()), std::size_t(payload.size()));
    w.u32(crc);
    return file.left(kHeaderBytes) + w.data() + file.mid(old.at + old.size + kCrc);
}

QImage picture(int w, int h, unsigned seed) {
    QImage out(w, h, QImage::Format_RGBA8888);
    std::mt19937 rng(seed);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w * 4; ++x)
            out.scanLine(y)[x] = std::uint8_t(rng());  // colour where alpha is 0 too: it comes back as it is
    return out;
}

LayerStyles everyStyle(unsigned seed = 1) {
    LayerStyles s;
    s.dropShadow = {true, {BlendMode::Multiply, 0xff102030, 41}, {false, -77}, 13, 24, 35};
    s.outerGlow = {true, {BlendMode::Screen, 0xffa0b0c0, 52}, 17, 28, LayerStyles::GlowSource::Edge};
    s.innerGlow = {true, {BlendMode::Overlay, 0xff010203, 63}, 6, 7, LayerStyles::GlowSource::Center};
    s.innerShadow = {true, {BlendMode::Normal, 0xfffefdfc, 74}, {true, LayerStyles::kDefaultLight}, 8, 9, 10};
    s.stroke = {true, {BlendMode::Normal, 0xff00ff80, 85}, 11, LayerStyles::StrokePosition::Center};
    s.bevel.on = true;
    s.bevel.style = LayerStyles::BevelStyle::PillowEmboss;
    s.bevel.technique = LayerStyles::BevelTechnique::ChiselSoft;
    s.bevel.depth = 321;
    s.bevel.down = true;
    s.bevel.size = 22;
    s.bevel.soften = 5;
    s.bevel.light = {false, 180};
    s.bevel.altitude = 61;
    s.bevel.highlight = {BlendMode::Screen, 0xff778899, 33};
    s.bevel.shade = {BlendMode::Multiply, 0xff112233, 44};
    s.pattern = {true, BlendMode::Multiply, 58, PatternPicture::make(QStringLiteral("Größe 紙"), picture(9, 7, seed)), 250, {-12, 345}};
    return s;
}

// richContent's layers and masks, two of them, a folder among them, with styles.
DocumentContent styledContent() {
    DocumentContent c = richContent();
    int given = 0;
    const auto walk = [&](const auto& self, std::vector<LayerNode>& nodes) -> void {
        for (LayerNode& n : nodes) {
            if (n.isFolder() || given == 0) {
                n.props.styles = everyStyle();
                ++given;
            }
            self(self, n.children);
        }
    };
    walk(walk, c.state.layers.root().children);
    EXPECT_GE(given, 2);
    return c;
}

bool samePaint(const std::vector<LayerNode>& a, const std::vector<LayerNode>& b) {
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        LayerProps x = a[i].props, y = b[i].props;
        x.styles = y.styles = {};
        if (!(x == y) || a[i].mask.has_value() != b[i].mask.has_value() || (a[i].mask && !(*a[i].mask == *b[i].mask)))
            return false;
        const auto holds = [](const TilePtr& t) { return t && std::ranges::any_of(t->px, [](Channel v) { return v != 0; }); };
        for (const auto& [from, to] : {std::pair(&a[i], &b[i]), std::pair(&b[i], &a[i])})
            for (const auto& [coord, tile] : from->pixels.tiles())
                if (const Tile* other = to->pixels.tile(coord.x, coord.y); holds(tile) && (!other || other->px != tile->px))
                    return false;
        if (!samePaint(a[i].children, b[i].children))
            return false;
    }
    return true;
}

bool samePaint(const DocumentContent& a, const DocumentContent& b) {
    return a.state.layers.size() == b.state.layers.size() && a.state.selection == b.state.selection &&
           samePaint(a.state.layers.root().children, b.state.layers.root().children);
}

}

TEST(StylesInFiles, EverySettingRoundTrips) {
    DocumentContent c = richContent();
    LayerNode& n = c.state.layers.root().children.front();
    const LayerStyles all = everyStyle();
    std::vector<LayerStyles> cases{all};
    // Each switch and choice, and each number at both ends of its range.
    const auto with = [&](const auto& change) {
        LayerStyles s = all;
        change(s);
        cases.push_back(s);
    };
    for (const int end : {-1, 1}) {
        constexpr int kFar = 1 << 28;
        with([=](LayerStyles& s) {
            s.dropShadow = {false, {BlendMode::Normal, 0xff000000, end * kFar}, {end > 0, end * 180}, end * kFar, end * kFar, end * kFar};
            s.innerShadow = {false, {BlendMode::Normal, 0xffffffff, end * kFar}, {end < 0, end * 180}, end * kFar, end * kFar, end * kFar};
            s.outerGlow.on = s.innerGlow.on = s.stroke.on = s.bevel.on = s.pattern.on = false;
            s.outerGlow.size = s.innerGlow.size = s.outerGlow.spread = s.innerGlow.spread = s.stroke.size = end * kFar;
            s.bevel.depth = s.bevel.size = s.bevel.soften = s.bevel.altitude = end * kFar;
            s.pattern.scale = s.pattern.opacity = end * kFar;
            s.pattern.offset = {end * kFar, -end * kFar};
        });
    }
    for (int i = 0; i < 5; ++i)
        with([=](LayerStyles& s) {
            s.bevel.style = LayerStyles::BevelStyle(i);
            s.bevel.technique = LayerStyles::BevelTechnique(i % 3);
            s.stroke.position = LayerStyles::StrokePosition(i % 3);
            s.innerGlow.source = LayerStyles::GlowSource(i % 2);
        });
    for (int m = 0; m < kBlendModeCount; ++m)
        with([=](LayerStyles& s) { s.pattern.mode = s.bevel.shade.mode = s.stroke.paint.mode = BlendMode(m); });
    with([](LayerStyles& s) { s.pattern.picture = nullptr; });
    with([](LayerStyles& s) { s.pattern.picture = PatternPicture::make({}, picture(1024, 1, 5)); });
    c.state.globalLight = -45;
    for (std::size_t i = 0; i < cases.size(); ++i) {
        n.props.styles = cases[i];
        const QByteArray file = saved(c);
        ASSERT_EQ(quint8(file[kVersionAt]), DoodleFormat::kStylesVersion);
        const auto back = parse(file);
        ASSERT_TRUE(back.ok()) << i << ": " << qPrintable(back.error().describe());
        EXPECT_TRUE(back.value().notes.isEmpty()) << i;
        const LayerProps& read = back.value().content.state.layers.root().children.front().props;
        ASSERT_TRUE(read == n.props) << "case " << i;
        EXPECT_EQ(back.value().content.state.globalLight, -45);
        if (const auto kept = n.props.styles->pattern.picture) {
            EXPECT_EQ(read.styles->pattern.picture->name, kept->name);
            EXPECT_EQ(read.styles->pattern.picture->image, kept->image);
        }
        EXPECT_EQ(saved(back.value().content), file) << "saved again, the same bytes";
    }
    expectSavesSafely(c);
}

TEST(StylesInFiles, OnePictureIsWrittenOnce) {
    DocumentContent c = styledContent();
    EXPECT_EQ(countOf(saved(c), "PTRN"), 1);
    LayerStyles other = everyStyle(2);
    c.state.layers.root().children.front().props.styles = other;
    EXPECT_EQ(countOf(saved(c), "PTRN"), 2);
    other.pattern.picture = nullptr;
    for (LayerNode& n : c.state.layers.root().children)
        n.props.styles = other;
    EXPECT_LE(countOf(saved(c), "PTRN"), 1);
    // The same picture under two names: one chunk, and each layer keeps its name for it.
    LayerStyles a = everyStyle(), b = everyStyle();
    b.pattern.picture = PatternPicture::make(QStringLiteral("again"), picture(9, 7, 1));
    DocumentContent two = richContent();
    auto& kids = two.state.layers.root().children;
    ASSERT_GE(kids.size(), 2u);
    kids[0].props.styles = a;
    kids[1].props.styles = b;
    const QByteArray file = saved(two);
    EXPECT_EQ(countOf(file, "PTRN"), 1);
    const auto back = parse(file);
    ASSERT_TRUE(back.ok());
    EXPECT_EQ(back.value().content.state.layers.root().children[1].props.styles->pattern.picture->name, QStringLiteral("again"));
}

// The canvas's light alone isn't worth a version that earlier builds can't open.
TEST(StylesInFiles, WithoutStylesNothingIsAdded) {
    DocumentContent c = richContent();
    const QByteArray before = saved(c);
    c.state.globalLight = 10;
    EXPECT_EQ(saved(c), before);
    EXPECT_LT(quint8(before[kVersionAt]), DoodleFormat::kStylesVersion);
    EXPECT_FALSE(manifestJson(before).contains("globalLight"));
}

// Every byte of the pictures' chunks, their heads and checksums too, damaged in turn: the file opens, every pixel of paint as it was,
// and only the Pattern Overlays are off, and said to be.
TEST(StylesInFiles, DamagedPictureLeavesThePaint) {
    const DocumentContent c = styledContent();
    const QByteArray file = saved(c);
    const auto chunks = chunksOf(file);
    ASSERT_EQ(chunks[1].type, QByteArrayLiteral("PTRN"));
    int tried = 0, number = 0;
    for (qsizetype at = chunks[1].at - kChunkHead; at < chunks[1].at + chunks[1].size + kCrc; ++at)
        for (const int flip : {0x01, 0x80, 0xff}) {
            if (thread_check::leftOut(number++))
                continue;
            QByteArray damaged = file;
            damaged[at] = char(damaged[at] ^ flip);
            const auto back = parse(damaged);
            ASSERT_TRUE(back.ok()) << "byte " << at << ": " << qPrintable(back.error().describe());
            ASSERT_TRUE(samePaint(c, back.value().content)) << "byte " << at;
            ASSERT_GE(back.value().notes.size(), 2) << "one for each layer that had it";
            back.value().content.state.layers.forEach([&](const LayerNode& n) {
                if (!n.props.styles)
                    return;
                LayerStyles expected = everyStyle();
                expected.pattern.on = false;
                expected.pattern.picture = nullptr;
                EXPECT_TRUE(*n.props.styles == expected) << "byte " << at;
                EXPECT_TRUE(back.value().notes.join(u'\n').contains(n.props.name));
            });
            ++tried;
        }
    std::printf("[damage] pictures: %d changed bytes, every file opened with its paint whole\n", tried);
}

// Everything else in the file is refused when damaged, as in one without styles: cut anywhere, with a byte changed outside the pictures,
// with more after its end, or marked as any other version.
TEST(StylesInFiles, OtherDamageIsStillRefused) {
    const QByteArray file = saved(styledContent());
    const auto chunks = chunksOf(file);
    const qsizetype from = chunks[1].at - kChunkHead, to = chunks[1].at + chunks[1].size + kCrc;
    int cuts = 0, flips = 0, number = 0;
    constexpr qsizetype kFar = 97;  // past the pictures, every so many bytes: what is there is as in any other file
    for (qsizetype n = 0; n < file.size(); n += n < to + kChunkHead ? 1 : kFar) {
        if (thread_check::leftOut(number++))
            continue;
        ASSERT_FALSE(parse(file.left(n)).ok()) << "cut at " << n;
        ++cuts;
    }
    for (qsizetype at = 0; at < file.size(); at += at < to + kChunkHead ? 1 : kFar) {
        if ((at >= from && at < to) || thread_check::leftOut(number++))
            continue;
        QByteArray damaged = file;
        damaged[at] = char(damaged[at] ^ 0x5a);
        ASSERT_FALSE(parse(damaged).ok()) << "byte " << at;
        ++flips;
    }
    EXPECT_FALSE(parse(file + 'x').ok());
    for (int version = 0; version < 64; ++version) {
        QByteArray other = file;
        other[kVersionAt] = char(version);
        EXPECT_EQ(parse(other).ok(), version == int(DoodleFormat::kStylesVersion)) << version;
    }
    std::printf("[damage] %d cuts and %d changed bytes outside the pictures, all refused\n", cuts, flips);
}

// Every character of what the manifest says of styles and pictures changed in turn, its checksum right all the same (a fault in the
// writer, or damage made to pass): whatever opens has its paint whole.
TEST(StylesInFiles, WrongManifestLeavesThePaint) {
    const DocumentContent c = styledContent();
    const QByteArray file = saved(c), json = manifestJson(file);
    std::vector<std::pair<qsizetype, qsizetype>> parts;
    // The canvas's own light comes first, before any layer's; what follows its number isn't about styles.
    const qsizetype light = json.indexOf("\"globalLight\":");
    parts.emplace_back(light, json.indexOf(',', light));
    for (const char* key : {"\"styles\":{", "\"patterns\":["})
        for (qsizetype at = json.indexOf(key); at >= 0; at = json.indexOf(key, at + 1)) {
            qsizetype end = at + qsizetype(std::strlen(key));
            for (int depth = 1; depth > 0 && end < json.size(); ++end)
                depth += json[end] == '{' || json[end] == '[' ? 1 : json[end] == '}' || json[end] == ']' ? -1 : 0;
            parts.emplace_back(at, end);
        }
    int tried = 0, opened = 0, whole = 0, number = 0;
    for (const auto& [from, to] : parts)
        for (qsizetype at = from; at < to; ++at)
            for (const char put : {'0', '9', '-', 'x', '"', ' '}) {
                if (json[at] == put || thread_check::leftOut(number++))
                    continue;
                QByteArray changed = json;
                changed[at] = put;
                const auto back = parse(withManifest(file, changed));
                ++tried;
                if (!back.ok())
                    continue;
                ++opened;
                const bool same = samePaint(c, back.value().content);
                EXPECT_TRUE(same) << changed.mid(at - 30, 60).toStdString();
                whole += same;
            }
    std::printf("[damage] manifest: %d changes, %d opened, %d of them with their paint whole; the rest refused\n", tried, opened, whole);
    EXPECT_GT(opened, tried / 2);
}

TEST(StylesInFiles, BadStyleIsLeftOutByName) {
    const DocumentContent c = styledContent();
    const QByteArray file = saved(c);
    const QJsonObject good = QJsonDocument::fromJson(manifestJson(file)).object();
    const QJsonObject styles = good[QStringLiteral("layers")].toArray()[0].toObject()[QStringLiteral("styles")].toObject();
    const QString layer = c.state.layers.root().children[0].props.name;
    int tried = 0, number = 0;
    for (const QString& style : styles.keys())
        for (const QString& key : styles[style].toObject().keys())
            for (const QJsonValue& bad : {QJsonValue(), QJsonValue(1e9), QJsonValue(-1e9), QJsonValue(0.5), QJsonValue(QStringLiteral("?")),
                                          QJsonValue(QJsonArray()), QJsonValue(QJsonObject())}) {
                if ((key == QLatin1String("name") || key == QLatin1String("pattern")) && bad.isString())
                    continue;  // a name may be anything; a picture not there is the test above
                if (thread_check::leftOut(number++))
                    continue;
                QJsonObject root = good, damaged = styles[style].toObject();
                QJsonArray layers = root[QStringLiteral("layers")].toArray();
                QJsonObject first = layers[0].toObject(), all = styles;
                damaged[key] = bad;
                all[style] = damaged;
                first[QStringLiteral("styles")] = all;
                layers[0] = first;
                root[QStringLiteral("layers")] = layers;
                const auto back = parse(withManifest(file, QJsonDocument(root).toJson(QJsonDocument::Compact)));
                ++tried;
                ASSERT_TRUE(back.ok()) << qPrintable(style) << "." << qPrintable(key);
                EXPECT_TRUE(samePaint(c, back.value().content));
                ASSERT_EQ(back.value().notes.size(), 1) << qPrintable(style) << "." << qPrintable(key);
                EXPECT_TRUE(back.value().notes[0].contains(layer));
                EXPECT_EQ(back.value().notes[0].contains(QStringLiteral("Bevel & Emboss")), style == QLatin1String("bevel"));
                // Only that one is gone: the other six are as they were.
                const LayerStyles& read = *back.value().content.state.layers.root().children[0].props.styles;
                const LayerStyles whole = everyStyle();
                const int kept = (read.dropShadow == whole.dropShadow) + (read.outerGlow == whole.outerGlow) +
                                 (read.innerGlow == whole.innerGlow) + (read.innerShadow == whole.innerShadow) +
                                 (read.stroke == whole.stroke) + (read.bevel == whole.bevel) + (read.pattern == whole.pattern);
                EXPECT_EQ(kept, 6) << qPrintable(style) << "." << qPrintable(key);
                expectSavesSafely(back.value().content);
            }
    std::printf("[damage] %d bad values: each left out its own style alone\n", tried);
}

// A save whose styles or pictures didn't reach the disk as they are is refused, and the old file stays.
TEST(StylesInFiles, DamagedSaveKeepsTheOldFile) {
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("canvas.doodle"));
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(richContent(), path).ok());
    const auto bytesOf = [&] {
        QFile f(path);
        EXPECT_TRUE(f.open(QIODevice::ReadOnly));
        return f.readAll();
    };
    const QByteArray before = bytesOf();
    const DocumentContent c = styledContent();
    const QByteArray file = saved(c);
    const auto chunks = chunksOf(file);
    struct Clear {
        ~Clear() { DoodleFormat::setSaveFaultsForTests({}); }
    } clear;
    int tried = 0, number = 0;
    const qsizetype end = chunks[1].at + chunks[1].size + kCrc;
    for (qsizetype at = kVersionAt; at < end; at += at < kHeaderBytes || at >= chunks[1].at - kChunkHead ? 1 : 7) {
        if (thread_check::leftOut(number++))
            continue;
        DoodleFormat::SaveFaults faults;
        faults.written = [at](const QString& temporary) {
            QFile f(temporary);
            ASSERT_TRUE(f.open(QIODevice::ReadWrite));
            f.seek(at);
            const char byte = f.peek(1).at(0);
            f.write(QByteArray(1, char(byte ^ (at == kVersionAt ? 0x02 : 0x40))));  // 30 to 28, which reads what it knows
        };
        DoodleFormat::setSaveFaultsForTests(std::move(faults));
        ASSERT_FALSE(DoodleFormat::saveKeepingFrames(c, path).ok()) << "byte " << at;
        ASSERT_EQ(bytesOf(), before) << "byte " << at;
        ++tried;
    }
    std::printf("[damage] %d damaged saves refused, the old file kept\n", tried);
    DoodleFormat::setSaveFaultsForTests({});
    EXPECT_TRUE(DoodleFormat::saveKeepingFrames(c, path).ok());
}

// Frames with styles, in tracks and in a composite, their tiles shared, some left in the file; saved again, copied to a recovery copy
// that points into the saved file, and opened from both.
TEST(StylesInFiles, FramesAndCompositesKeepThem) {
    for (const bool composites : {false, true})
        for (const bool store : {false, true}) {
            SCOPED_TRACE(composites ? "composites" : "frames");
            const Store frames(store);
            Document doc(kCompositeCanvas, Qt::white);
            const auto style = [&doc](unsigned seed) {
                LayerProps p = doc.currentLayer()->props;
                p.styles = everyStyle(seed);
                ASSERT_TRUE(doc.setLayerProps(doc.currentLayerId(), p).ok());
            };
            stroke(doc, 1);
            style(1);
            ASSERT_TRUE(doc.duplicateFrames({0}).ok());  // shares its tiles
            ASSERT_TRUE(doc.newFrame().ok());
            stroke(doc, 3);
            style(2);
            ASSERT_TRUE(doc.newFrame().ok());
            stroke(doc, 4);
            if (composites) {
                ASSERT_TRUE(doc.makeComposite(cellsOf(0, {1, 2}), QStringLiteral("scene")).ok());
            }
            ASSERT_TRUE(doc.setGlobalLight(33).ok());
            ASSERT_TRUE(doc.goToBeat(0).ok());
            const std::vector<QImage> before = pictures(doc.state());

            QTemporaryDir dir;
            const QString path = dir.filePath(QStringLiteral("a.doodle")), again = dir.filePath(QStringLiteral("b.doodle"));
            const auto open = [](const QString& at) {
                QFile f(at);
                EXPECT_TRUE(f.open(QIODevice::ReadOnly));
                return DoodleFormat().read(f);
            };
            ASSERT_TRUE(DoodleFormat::saveKeepingFrames(doc.content(), path).ok());
            const auto back = open(path);
            ASSERT_TRUE(back.ok()) << qPrintable(back.error().describe());
            EXPECT_TRUE(back.value().notes.isEmpty());
            EXPECT_EQ(back.value().content.state.globalLight, 33);
            expectSamePictures(pictures(back.value().content.state), before, "opened");
            Document opened(back.value().content);
            ASSERT_TRUE(DoodleFormat::saveKeepingFrames(opened.content(), again).ok());
            const auto twice = open(again);
            ASSERT_TRUE(twice.ok());
            expectSamePictures(pictures(twice.value().content.state), before, "its frames copied from file to file");
            const QString copy = dir.filePath(QStringLiteral("copy.doodle"));
            ASSERT_TRUE(DoodleFormat::writeRecoveryCopy(opened.content(), copy).ok());
            const auto recovered = DoodleFormat::loadRecoveryCopy(copy);
            ASSERT_TRUE(recovered.ok());
            expectSamePictures(pictures(recovered.value().content.state), before, "recovered");
            QFile raw(copy);
            ASSERT_TRUE(raw.open(QIODevice::ReadOnly));
            const QByteArray bytes = raw.readAll();
            EXPECT_EQ(countOf(bytes, "FREF") > 0, store) << "with a store, the copy points into the saved file";
            EXPECT_EQ(countOf(bytes, "PTRN"), 2) << "and has the pictures itself";
        }
}

// A mask kept past the canvas, on a styled layer.
TEST(StylesInFiles, OffCanvasMasksComeBackWithThem) {
    DocumentContent c = styledContent();
    LayerNode& n = c.state.layers.root().children.front();
    n.mask = SelectionMask(c.size());
    n.mask->keepOffCanvas();
    n.mask->setUniform(-1, 0, SelectionMask::kOne);
    n.mask->setUniform(0, 0, SelectionMask::kOne);
    n.pixels.setTile(-1, 0, TiledImage::uniformTile({kChannelOne, 0, 0, kChannelOne}));
    const auto back = parse(saved(c));
    ASSERT_TRUE(back.ok());
    EXPECT_TRUE(samePaint(c, back.value().content));
    EXPECT_TRUE(back.value().content.state.layers.root().children.front().props == n.props);
}

// A picture larger than any style keeps, or more than the machine may use, is refused before anything is set aside for it.
TEST(StylesInFiles, PicturesAreBounded) {
    const QByteArray file = saved(styledContent());
    const QJsonObject good = QJsonDocument::fromJson(manifestJson(file)).object();
    for (const auto& [key, value] : {std::pair("width", 1025.0), std::pair("height", 1e9), std::pair("bytes", 1e18),
                                     std::pair("bytes", 0.0), std::pair("width", -1.0)}) {
        QJsonObject root = good;
        QJsonArray patterns = root[QStringLiteral("patterns")].toArray();
        QJsonObject first = patterns[0].toObject();
        first[QLatin1String(key)] = value;
        patterns[0] = first;
        root[QStringLiteral("patterns")] = patterns;
        EXPECT_FALSE(parse(withManifest(file, QJsonDocument(root).toJson())).ok()) << key << " " << value;
    }
    file_limits::decodeBudgetOverride() = 100;
    EXPECT_FALSE(parse(file).ok());
    file_limits::decodeBudgetOverride() = 0;
}
