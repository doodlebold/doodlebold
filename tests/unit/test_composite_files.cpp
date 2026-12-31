#include "ThreadCheck.h"
#include "CompositeTestSupport.h"

#include "core/animation/FrameLayers.h"
#include "core/io/ByteIO.h"
#include "core/io/DoodleFormat.h"
#include "core/io/FileIo.h"
#include "core/io/FileLimits.h"
#include "core/io/RecoveryStore.h"

#include <QBuffer>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include <functional>
#include <limits>
#include <memory>
#include <numeric>
#include <thread>

// Canvases with composites in .doodle files (DoodleFormat::kCompositesVersion): what is saved comes back, a canvas with none is
// saved as it was before there were any, and a file that is damaged, or made to do harm, is refused before it can.

using namespace doodlebold;
using namespace doodlebold::testing;

namespace {

QByteArray saved(const DocumentContent& c) {
    QBuffer buf;
    buf.open(QIODevice::WriteOnly);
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

QByteArray bytesOf(const QString& path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

constexpr int kHeaderBytes = 12;  // the magic, then the version
constexpr int kVersionAt = 8;

struct Chunk {
    QByteArray type;
    QByteArray payload;
};

std::vector<Chunk> chunksOf(const QByteArray& file) {
    io::ByteReader r(file, io::ByteOrder::Little);
    r.skip(kHeaderBytes);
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
    QByteArray out = header.left(kHeaderBytes);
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

QJsonObject manifestOf(const QByteArray& file) {
    return QJsonDocument::fromJson(qUncompress(chunksOf(file)[0].payload)).object();
}

QByteArray withManifest(const QByteArray& file, const std::function<void(QJsonObject&)>& edit) {
    std::vector<Chunk> chunks = chunksOf(file);
    QJsonObject m = manifestOf(file);
    edit(m);
    chunks[0].payload = qCompress(QJsonDocument(m).toJson(QJsonDocument::Compact));
    return build(file, chunks);
}

// A value inside a manifest, by its path of keys and indexes, changed by `edit`: QJson hands out copies all the way down.
using Path = std::vector<QVariant>;
QJsonValue changed(const QJsonValue& in, const Path& path, const std::function<QJsonValue(QJsonValue)>& edit, std::size_t at = 0) {
    if (at == path.size())
        return edit(in);
    if (path[at].typeId() == QMetaType::Int) {
        QJsonArray a = in.toArray();
        const int i = path[at].toInt();
        EXPECT_LT(i, a.size());
        a[i] = changed(a.at(i), path, edit, at + 1);
        return a;
    }
    QJsonObject o = in.toObject();
    const QString key = path[at].toString();
    const QJsonValue now = changed(o.value(key), path, edit, at + 1);
    if (now.isUndefined())
        o.remove(key);
    else
        o[key] = now;
    return o;
}

QByteArray edited(const QByteArray& file, const Path& path, const std::function<QJsonValue(QJsonValue)>& edit) {
    return withManifest(file, [&](QJsonObject& m) { m = changed(m, path, edit).toObject(); });
}
QByteArray with(const QByteArray& file, const Path& path, const QJsonValue& value) {
    return edited(file, path, [&](const QJsonValue&) { return value; });
}

// The canvas read back is the one a file keeps of it: every frame in the same place with the same layers, and the same pictures.
void expectKept(const DocumentState& was, const DocumentState& back) {
    const DocumentState kept = animation_ops::withoutCopies(was), again = animation_ops::withoutCopies(back);
    DocumentContent a, b;
    a.state = kept;
    b.state = again;
    a.resolution = b.resolution = 72.0;
    expectSameContent(a, b);
    const Animation &x = kept.animation, &y = again.animation;
    ASSERT_EQ(x.composites.size(), y.composites.size());
    for (std::size_t i = 0; i < x.composites.size(); ++i) {
        EXPECT_EQ(x.composites[i]->id, y.composites[i]->id);
        EXPECT_EQ(x.composites[i]->name, y.composites[i]->name);
        EXPECT_EQ(x.composites[i]->label, y.composites[i]->label);
        EXPECT_EQ(x.composites[i]->colour, y.composites[i]->colour);
        EXPECT_EQ(x.composites[i]->beats(), y.composites[i]->beats());
    }
    EXPECT_EQ(x.nextCompositeId, y.nextCompositeId);
    EXPECT_EQ(x.currentTrack, y.currentTrack);
    EXPECT_EQ(x.beat, y.beat);
    EXPECT_EQ(x.playStart, y.playStart);
    EXPECT_EQ(x.playEnd, y.playEnd);
    EXPECT_EQ(x.sounds.size(), y.sounds.size());
    const auto mine = animation_ops::everyFrame(x), theirs = animation_ops::everyFrame(y);
    ASSERT_EQ(mine.size(), theirs.size());
    for (std::size_t i = 0; i < mine.size(); ++i) {
        const AnimationFrame &f = mine[i].frame(), &g = theirs[i].frame();
        EXPECT_EQ(f.id, g.id);
        EXPECT_EQ(f.composite, g.composite);
        EXPECT_EQ(f.hold, g.hold);
        EXPECT_EQ(f.holdAlways, g.holdAlways);
        EXPECT_EQ(f.current, g.current);
        EXPECT_EQ(mine[i].track->hidden, theirs[i].track->hidden);
        EXPECT_EQ(mine[i].track->locked, theirs[i].track->locked);
        EXPECT_EQ(mine[i].track->opacity, theirs[i].track->opacity);
        EXPECT_EQ(mine[i].track->label, theirs[i].track->label);
        EXPECT_EQ(mine[i].track->colour, theirs[i].track->colour);
        EXPECT_EQ(mine[i].track->name, theirs[i].track->name);
        ASSERT_EQ(bool(f.layers), bool(g.layers));
        if (!f.layers)
            continue;
        const FrameLease own = f.layers->read(), read = g.layers->read();
        ASSERT_EQ(own->size(), read->size());
        for (std::size_t n = 0; n < own->size(); ++n)
            expectSameNode((*own)[n], (*read)[n]);
    }
    constexpr int kCompared = 40;  // beats: past the longest canvas here but the one with a block of 14400
    const int beats = std::min(kCompared, x.totalBeats());
    expectSamePictures(pictures(kept, beats), pictures(back, beats), "read back");
}

// Every kind of canvas with composites there is to save.
struct Kind {
    const char* name;
    std::function<void(Document&)> make;
};
const std::vector<Kind>& kinds() {
    static const std::vector<Kind> all = {
        {"used", [](Document& d) { drawWithComposite(d); }},
        {"on the block",
         [](Document& d) {
             drawWithComposite(d);
             ASSERT_TRUE(d.goToCell(0, 1).ok());
         }},
        {"unused",
         [](Document& d) {
             drawWithComposite(d);
             ASSERT_TRUE(d.deleteFrames({1}).ok());
             ASSERT_EQ(d.animation().composites.size(), 1u);
         }},
        {"nothing but a block",
         [](Document& d) {
             drawFrames(d, 3, 7);
             ASSERT_TRUE(d.makeComposite(cellsOf(0, {0, 1, 2})).ok());
             ASSERT_EQ(d.animation().tracks[0].frameCount(), 1);
         }},
        {"longest block",
         [](Document& d) {
             drawFrames(d, 3, 7);
             ASSERT_TRUE(d.makeComposite(cellsOf(0, {0, 1})).ok());
             ASSERT_TRUE(d.setFramesHold({0}, AnimationFrame::kMaxBlockBeats).ok());
         }},
        {"open", [](Document& d) { ASSERT_TRUE(d.openComposite(drawWithComposite(d), 2).ok()); }},
        {"open and made longer",
         [](Document& d) {
             ASSERT_TRUE(d.setHoldAlways(0, true).ok());
             ASSERT_TRUE(d.addTrack().ok());
             drawFrames(d, 3, 7);
             const auto made = d.makeComposite(cellsOf(1, {0, 1}));
             ASSERT_TRUE(made.ok());
             ASSERT_TRUE(d.openComposite(made.value()).ok());
             ASSERT_TRUE(d.addFrames(4).ok());
         }},
        {"two, on two tracks",
         [](Document& d) {
             const int id = drawWithComposite(d);
             ASSERT_TRUE(d.placeComposite(id, -1, 0).ok());
             ASSERT_TRUE(d.makeComposite(cellsOf(2, {0})).ok());
             ASSERT_TRUE(d.goToBeat(3).ok());
         }},
        {"hidden, locked and faded inside",
         [](Document& d) {
             const int id = drawWithComposite(d);
             ASSERT_TRUE(d.openComposite(id).ok());
             ASSERT_TRUE(d.addTrack().ok());
             ASSERT_TRUE(d.goToCell(0, 0).ok());
             ASSERT_TRUE(d.setTrackOpacity(0, 35).ok());
             ASSERT_TRUE(d.setTrackHidden(1, true).ok());
             ASSERT_TRUE(d.setTrackLocked(2, true).ok());
             ASSERT_TRUE(d.closeComposite().ok());
         }},
        {"held always, in and out",
         [](Document& d) {
             drawTwoTracks(d);
             ASSERT_TRUE(d.goToCell(0, 5).ok());
             ASSERT_TRUE(d.setHoldAlways(5, true).ok());
             std::vector<animation_ops::FrameCell> cells = cellsOf(0, {4, 5});
             cells.push_back({1, 1});
             ASSERT_TRUE(d.makeComposite(cells).ok());
             (void)d.goToCell(0, d.animation().tracks[0].frameCount() - 1);
             ASSERT_TRUE(d.setHoldAlways(d.animation().tracks[0].frameCount() - 1, true).ok());
         }},
        {"held past the longest block",
         [](Document& d) {
             drawFrames(d, 3, 7);
             ASSERT_TRUE(d.makeComposite(cellsOf(0, {0, 1, 2})).ok());
             ASSERT_TRUE(d.addTrack().ok());
             constexpr int kLongHolds = AnimationFrame::kMaxBlockBeats / AnimationFrame::kMaxHold + 1;
             ASSERT_TRUE(d.addFrames(kLongHolds).ok());
             std::vector<int> frames(kLongHolds);
             std::iota(frames.begin(), frames.end(), 0);
             ASSERT_TRUE(d.setFramesHold(frames, AnimationFrame::kMaxHold).ok());
             ASSERT_TRUE(d.goToCell(0, 0).ok());
             ASSERT_TRUE(d.setHoldAlways(0, true).ok());
             ASSERT_TRUE(d.setHoldAlways(0, false).ok());
             ASSERT_GT(d.animation().tracks[0].frames[0].hold, AnimationFrame::kMaxBlockBeats);
         }},
        {"folders and masks inside",
         [](Document& d) {
             drawFrames(d, 2, 7);
             ASSERT_TRUE(d.addLayerMask(d.currentLayerId()).ok());
             ASSERT_TRUE(d.addFolder().ok());
             ASSERT_TRUE(d.addLayer().ok());
             stroke(d, 70);
             ASSERT_TRUE(d.makeComposite(cellsOf(0, {0, 1})).ok());
             ASSERT_TRUE(d.goToBeat(1).ok());
         }},
        {"sounds, set aside",
         [](Document& d) {
             const int id = drawWithComposite(d);
             SoundClip clip;
             clip.name = QStringLiteral("a.wav");
             clip.seconds = 0.5;
             clip.data = std::make_shared<const QByteArray>("RIFF");
             ASSERT_TRUE(d.addSound(clip).ok());
             ASSERT_TRUE(d.setPlayRange(1, 4).ok());
             ASSERT_TRUE(d.openComposite(id).ok());
         }},
        {"a still picture's, blank and unused",
         [](Document& d) {
             stroke(d, 7);
             ASSERT_TRUE(d.newComposite().ok());
         }},
        {"in colours of their own, one open",
         [](Document& d) {
             const int id = drawWithComposite(d), blank = d.newComposite().value();
             (void)d.labelComposites({id}, 6);  // refused where it is Lavender already
             ASSERT_TRUE(d.colourComposites({id}, qRgb(0x4b, 0x1f, 0x6f)).ok());
             ASSERT_TRUE(d.colourComposites({blank}, qRgb(0, 0, 0)).ok());
             ASSERT_TRUE(d.setTrackColour(0, qRgb(1, 2, 3)).ok());
             ASSERT_TRUE(d.openComposite(id).ok());
             ASSERT_TRUE(d.setTrackLabel(0, 4).ok());
             ASSERT_TRUE(d.setTrackColour(0, qRgb(255, 255, 254)).ok());
         }},
        {"blank, played after a frame",
         [](Document& d) {
             stroke(d, 7);
             ASSERT_TRUE(d.placeComposite(d.newComposite().value(), 0, 1).ok());
         }},
    };
    return all;
}

std::unique_ptr<Document> canvasOf(const Kind& kind) {
    auto doc = std::make_unique<Document>(kCompositeCanvas, Qt::white);
    kind.make(*doc);
    return doc;
}

// One fault each, the other none.
DoodleFormat::SaveFaults onReadBack(std::function<void(DocumentContent&)> fault) {
    DoodleFormat::SaveFaults faults;
    faults.readBack = std::move(fault);
    return faults;
}
DoodleFormat::SaveFaults onWritten(std::function<void(const QString&)> fault) {
    DoodleFormat::SaveFaults faults;
    faults.written = std::move(fault);
    return faults;
}

// Refused for `why`, the check's own words: a file wrong in one way is often wrong in another too, and would be refused without it.
void expectCorrupt(const QByteArray& file, const char* why, const char* what) {
    const auto r = parse(file);
    ASSERT_FALSE(r.ok()) << what;
    EXPECT_TRUE(r.error().describe().contains(QString::fromLatin1(why))) << what << ": " << qPrintable(r.error().describe());
    EXPECT_EQ(r.error().kind, FileError::Kind::Corrupt) << what << ": " << qPrintable(r.error().describe());
}

}

TEST(CompositeFiles, EveryKindRoundTrips) {
    for (const bool store : {false, true}) {
        const Store frames(store);
        int number = store;
        for (const Kind& kind : kinds()) {
            if (thread_check::leftOut(number++, 2))
                continue;  // each kind once, by turns with a frame store and without
            SCOPED_TRACE(std::string(kind.name) + (store ? ", with a frame store" : ""));
            const auto doc = canvasOf(kind);
            const QByteArray file = saved(doc->content());
            EXPECT_EQ(quint8(file[kVersionAt]), DoodleFormat::kCompositesVersion);
            const auto back = parse(file);
            ASSERT_TRUE(back.ok()) << qPrintable(back.error().describe());
            EXPECT_TRUE(back.value().notes.isEmpty());
            expectWhole(back.value().content.state);
            expectKept(doc->state(), back.value().content.state);
            EXPECT_EQ(saved(back.value().content), file) << "saved again, the same file";
            expectSavesSafely(doc->content());
            expectSavesSafely(back.value().content);
            Document opened(back.value().content);
            for (int beat = 0; beat < std::min(20, opened.animation().totalBeats()); ++beat) {
                (void)opened.goToBeat(beat);
                expectWhole(opened.state());
            }
        }
    }
}

TEST(CompositeFiles, EarlierTilesRoundTrip) {
    for (const Kind& kind : kinds()) {
        SCOPED_TRACE(kind.name);
        const auto doc = canvasOf(kind);
        QByteArray split, earlier;
        {
            const SplitTileCodecs codecs;
            split = saved(doc->content());
        }
        {
            const EarlierTileCodecs codecs;
            earlier = saved(doc->content());
        }
        for (const QByteArray& file : {split, earlier}) {
            EXPECT_EQ(quint8(file[kVersionAt]), DoodleFormat::kCompositesVersion) << "whatever its tiles need";
            const auto back = parse(file);
            ASSERT_TRUE(back.ok()) << qPrintable(back.error().describe());
            expectKept(doc->state(), back.value().content.state);
        }
    }
}

// A canvas that has no composite any more leaves nothing of them in its file, which earlier builds open.
TEST(CompositeFiles, NoneLeftNoTrace) {
    Document plain(kCompositeCanvas, Qt::white), undone(kCompositeCanvas, Qt::white), deleted(kCompositeCanvas, Qt::white);
    for (Document* d : {&plain, &undone, &deleted})
        drawTwoTracks(*d);
    ASSERT_TRUE(undone.makeComposite(cellsOf(0, {1, 2})).ok());
    ASSERT_TRUE(undone.undo().ok());
    (void)undone.goToCell(plain.currentTrack(), plain.currentFrame());
    EXPECT_EQ(saved(undone.content()), saved(plain.content())) << "undone: the same file to the byte";
    const auto made = deleted.makeComposite(cellsOf(0, {1, 2}));
    ASSERT_TRUE(made.ok());
    ASSERT_TRUE(deleted.breakApart(0, 1).ok());
    ASSERT_TRUE(deleted.deleteComposites({made.value()}).ok());
    const QByteArray file = saved(deleted.content());
    EXPECT_LT(quint8(file[kVersionAt]), DoodleFormat::kCompositesVersion);
    const QJsonObject animation = manifestOf(file)["animation"].toObject();
    EXPECT_FALSE(animation.contains("composites"));
    EXPECT_FALSE(animation.contains("nextCompositeId"));
}

// The playhead on a block, over a frame whose current layer isn't its top one: that frame's is the file's current layer, and stays
// what the frame remembers. Taking the top one had the read-back check refuse the save.
TEST(CompositeFiles, FramesKeepTheirCurrentLayer) {
    Document doc(kCompositeCanvas, Qt::white);
    drawFrames(doc, 2, 1);
    ASSERT_TRUE(doc.makeComposite(cellsOf(0, {0, 1})).ok());
    ASSERT_TRUE(doc.addTrack().ok());
    const LayerId lower = doc.currentLayerId();
    ASSERT_TRUE(doc.addLayer().ok());
    doc.setCurrentLayer(lower);
    ASSERT_TRUE(doc.goToCell(0, 0).ok());
    ASSERT_TRUE(doc.animation().track()->onBlock());
    expectSavesSafely(doc.content());
    const auto back = parse(saved(doc.content()));
    ASSERT_TRUE(back.ok());
    Document opened(back.value().content);
    ASSERT_TRUE(opened.goToCell(1, 0).ok());
    EXPECT_EQ(opened.currentLayerId(), lower);
}

// The same with a hidden track chosen after the block: the current layer is still the block's copy, and no track says which to take.
TEST(CompositeFiles, HiddenTrackKeepsTheLayers) {
    for (const int beat : {0, 1}) {  // the hidden track's only frame at the playhead, and ended before it
        SCOPED_TRACE(beat);
        Document doc(kCompositeCanvas, Qt::white);
        stroke(doc, 1);
        const LayerId lower = doc.currentLayerId();
        ASSERT_TRUE(doc.addLayer().ok());
        doc.setCurrentLayer(lower);
        ASSERT_TRUE(doc.newFrame().ok());
        ASSERT_TRUE(doc.deleteFrames({1}).ok());  // an animation of one frame
        ASSERT_TRUE(doc.setFramesHold({0}, 2).ok());
        ASSERT_EQ(doc.currentLayerId(), lower);
        ASSERT_TRUE(doc.addTrack().ok());
        drawFrames(doc, 2, 10);
        ASSERT_TRUE(doc.makeComposite(cellsOf(1, {0, 1})).ok());
        ASSERT_TRUE(doc.addTrack().ok());
        (void)doc.goToCell(1, 0);
        ASSERT_TRUE(doc.setTrackHidden(2, true).ok());
        ASSERT_GE(doc.currentLayerId().value(), animation_ops::kFirstCopyId);
        ASSERT_TRUE(doc.goToCell(2, 0).ok());
        (void)doc.goToBeat(beat);
        ASSERT_EQ(doc.beat(), beat);
        ASSERT_TRUE(doc.animation().track()->hidden);
        expectSavesSafely(doc.content());
        const auto back = parse(saved(doc.content()));
        ASSERT_TRUE(back.ok()) << qPrintable(back.error().describe());
        Document opened(back.value().content);
        ASSERT_TRUE(opened.goToCell(0, 0).ok());
        EXPECT_EQ(opened.currentLayerId(), lower);
    }
}

// A block's copy current while the chosen track shows a frame of its own, under a track ended before the playhead: the file's current
// layer is the chosen track's. The ended track's, on top, had the read-back check refuse the save.
TEST(CompositeFiles, EndedTracksGiveNoCurrentLayer) {
    Document doc(kCompositeCanvas, Qt::white);
    drawFrames(doc, 2, 1);
    ASSERT_TRUE(doc.makeComposite(cellsOf(0, {0, 1})).ok());
    ASSERT_TRUE(doc.addTrack().ok());
    ASSERT_TRUE(doc.newFrame().ok());
    ASSERT_TRUE(doc.addTrack().ok());  // on top, one frame long
    ASSERT_TRUE(doc.goToCell(1, 1).ok());
    const LayerId own = doc.currentLayerId();
    DocumentContent content = doc.content();
    content.state.current = content.state.animation.tracks[0].layers.back();
    ASSERT_GE(content.state.current.value(), animation_ops::kFirstCopyId);
    expectSavesSafely(content);
    const auto back = parse(saved(content));
    ASSERT_TRUE(back.ok()) << qPrintable(back.error().describe());
    EXPECT_EQ(back.value().content.state.current, own);
}

// ---- Damage ----

TEST(CompositeFiles, EveryTruncationIsAnError) {
    const QByteArray file = saved(canvasOf(kinds()[0])->content());
    constexpr qsizetype kEveryByteTo = 3000, kStep = 97;
    int number = 0;
    for (qsizetype n = 0; n < file.size(); n += n < kEveryByteTo ? 1 : kStep) {
        if (thread_check::leftOut(number++))
            continue;
        ASSERT_FALSE(parse(file.left(n)).ok()) << "cut at " << n;
    }
    ASSERT_FALSE(parse(file.left(file.size() - 1)).ok());
    ASSERT_FALSE(parse(file + QByteArray("x")).ok());
    // Whole chunks missing, one at a time: each frame's own among them.
    const std::vector<Chunk> chunks = chunksOf(file);
    for (std::size_t i = 0; i < chunks.size(); ++i) {
        std::vector<Chunk> fewer = chunks;
        fewer.erase(fewer.begin() + std::ptrdiff_t(i));
        ASSERT_FALSE(parse(build(file, fewer)).ok()) << "without chunk " << i;
    }
}

TEST(CompositeFiles, EveryByteChangeIsDetected) {
    const QByteArray file = saved(canvasOf(kinds()[0])->content());
    constexpr qsizetype kChanges = 2500;
    const qsizetype step = std::max<qsizetype>(1, file.size() / kChanges);
    int number = 0;
    for (qsizetype i = 0; i < file.size(); i += step) {
        if (thread_check::leftOut(number++))
            continue;
        QByteArray damaged = file;
        damaged[i] = static_cast<char>(damaged[i] ^ 0x5A);
        ASSERT_FALSE(parse(damaged).ok()) << "byte " << i;
    }
}

// ---- Hostile files ----

TEST(CompositeFiles, ImpossibleBlocksRefused) {
    const QByteArray file = saved(canvasOf(kinds()[0])->content());
    const Path block = {"animation", "tracks", 0, "frames", 1};
    const auto at = [](Path p, const char* key) {
        p.push_back(QString::fromLatin1(key));
        return p;
    };
    ASSERT_TRUE(parse(with(file, at(block, "beats"), 3)).ok());
    ASSERT_TRUE(parse(with(file, at(block, "beats"), AnimationFrame::kMaxBlockBeats)).ok());
    expectCorrupt(with(file, at(block, "composite"), 99), "(composite block)", "a composite that isn't there");
    expectCorrupt(with(file, at(block, "composite"), 0), "composite)", "composite 0");
    expectCorrupt(with(file, at(block, "composite"), -1), "composite)", "a negative one");
    expectCorrupt(with(file, at(block, "composite"), 1.5), "composite)", "half a one");
    expectCorrupt(with(file, at(block, "composite"), QStringLiteral("1")), "composite)", "a word");
    expectCorrupt(with(file, at(block, "beats"), 0), "beats)", "no beats");
    expectCorrupt(with(file, at(block, "beats"), AnimationFrame::kMaxBlockBeats + 1), "beats)", "past the longest");
    expectCorrupt(with(file, at(block, "beats"), 1e18), "beats)", "far past it");
    expectCorrupt(with(file, at(block, "beats"), QJsonValue::Undefined), "beats)", "no length");
    expectCorrupt(with(file, at(block, "id"), 1), "(animation frames)", "a frame's id again");
    expectCorrupt(with(file, at(block, "layers"), QJsonArray()), "(composite block)", "layers of its own");
    expectCorrupt(edited(file, {"animation", "tracks", 0},
                         [](QJsonValue v) {
                             QJsonObject t = v.toObject();
                             t["current"] = 1;  // the block, with the first frame's layers for its own
                             return QJsonValue(t);
                         }),
                  "(animation track", "layers in the stack for a block");
}

TEST(CompositeFiles, ImpossibleCompositesRefused) {
    const QByteArray file = saved(canvasOf(kinds()[0])->content());
    const Path list = {"animation", "composites"}, first = {"animation", "composites", 0};
    const Path track = {"animation", "composites", 0, "tracks", 0}, frame = {"animation", "composites", 0, "tracks", 0, "frames", 0};
    const auto at = [](Path p, const char* key) {
        p.push_back(QString::fromLatin1(key));
        return p;
    };
    expectCorrupt(with(file, list, QJsonValue::Undefined), "(composites)", "no list");
    expectCorrupt(with(file, list, QJsonArray()), "(composites)", "an empty list");
    expectCorrupt(with(file, list, 5), "(composites)", "a number for the list");
    expectCorrupt(edited(file, list, [](QJsonValue v) { return QJsonArray{v.toArray()[0], v.toArray()[0]}; }), "(composite ids)",
                  "one twice");
    expectCorrupt(edited(file, list,
                         [](QJsonValue v) {
                             QJsonArray many;
                             for (int i = 0; i <= file_limits::kMaxComposites; ++i) {
                                 QJsonObject c = v.toArray()[0].toObject();
                                 c["id"] = i + 1;
                                 many.append(c);
                             }
                             return QJsonValue(many);
                         }),
                  "(composites)", "more than a file holds");
    expectCorrupt(with(file, at(first, "id"), 0), ": id)", "id 0");
    expectCorrupt(with(file, {"animation", "nextCompositeId"}, 1), ": id)", "the id counter below an id used");
    expectCorrupt(with(file, {"animation", "nextCompositeId"}, QJsonValue::Undefined), "nextCompositeId)", "no id counter");
    expectCorrupt(with(file, at(first, "label"), 0), "label)", "no colour");
    expectCorrupt(with(file, at(first, "label"), 99), "label)", "a colour past the last");
    expectCorrupt(with(file, at(first, "name"), 7), "(composite)", "a number for a name");
    expectCorrupt(with(file, at(first, "tracks"), QJsonArray()), "(composite)", "no tracks");
    expectCorrupt(with(file, at(first, "tracks"), 3), "(composite)", "a number for its tracks");
    expectCorrupt(with(file, at(track, "frames"), QJsonArray()), "(animation frames)", "a track with no frames");
    expectCorrupt(with(file, at(track, "kind"), QStringLiteral("sound")), "(composite track)", "a sound track inside");
    expectCorrupt(with(file, at(track, "kind"), QStringLiteral("video")), "(composite track)", "a video track inside");
    expectCorrupt(with(file, at(track, "current"), 0), "current)", "a frame of it in the stack");
    expectCorrupt(with(file, at(track, "layers"), QJsonArray{1}), "(composite track)", "layers of the stack inside");
    expectCorrupt(with(file, at(track, "id"), 1), "(animation tracks)", "a track's id again");
    expectCorrupt(with(file, at(track, "id"), 1 << 30), "(animation tracks)", "past the track id counter");
    expectCorrupt(with(file, at(frame, "id"), 1), "(animation frames)", "a frame's id again");
    expectCorrupt(with(file, at(frame, "hold"), AnimationFrame::kMaxHold + 1), "hold)", "a hold past the longest");
    expectCorrupt(with(file, at(frame, "layers"), QJsonValue::Undefined), "(animation frames)", "a frame with no layers");
    expectCorrupt(edited(file, first,
                         [](QJsonValue v) {
                             QJsonObject c = v.toObject();
                             QJsonArray tracks = c["tracks"].toArray();
                             for (int i = 0; i < tracks.size(); ++i) {
                                 QJsonObject t = tracks[i].toObject();
                                 t["hidden"] = true;
                                 tracks[i] = t;
                             }
                             c["tracks"] = tracks;
                             return QJsonValue(c);
                         }),
                  "(composite)", "every track of it hidden");
    // Layer ids: one of the canvas's own again, and the counter among the copies' ids.
    const QJsonValue own = manifestOf(file)["layers"].toArray()[0].toObject()["id"];
    expectCorrupt(edited(file, at(frame, "layers"),
                         [&](QJsonValue v) {
                             QJsonArray layers = v.toArray();
                             QJsonObject n = layers[0].toObject();
                             n["id"] = own;
                             layers[0] = n;
                             return QJsonValue(layers);
                         }),
                  "(duplicate layer id)", "a layer's id again");
    expectCorrupt(with(file, {"nextLayerId"}, double(animation_ops::kFirstCopyId) + 1), "(layer ids)", "an id counter among the copies'");
}

// What a file may have where a colour, "#4b1f6f", belongs.
std::vector<QJsonValue> damagedColours() {
    return {QJsonValue(),
            true,
            5,
            -1,
            QStringLiteral(""),
            QStringLiteral("4b1f6f"),
            QStringLiteral("#4b1f6"),
            QStringLiteral("#4b1f6g"),
            QStringLiteral("#4b1f6f\n"),
            QStringLiteral("#804b1f6f"),
            QStringLiteral("red"),
            QStringLiteral("transparent"),
            QStringLiteral("#").repeated(100000),
            QJsonArray{1},
            QJsonObject{{"r", 1}}};
}

// A colour of its own is one value more, which the reader from before it passes over (checked with it, 2026-12-22): the version stays,
// and without one the file is what it was, to the byte. Damaged, it is left out: the label's colour shows, and the file opens.
TEST(CompositeFiles, ACustomColourIsOneValueMore) {
    const FirstLabels first;
    Document doc(kCompositeCanvas, Qt::white);
    const int id = drawWithComposite(doc);
    const QByteArray plain = saved(doc.content());
    const Path composite = {"animation", "composites", 0}, colour = {"animation", "composites", 0, "colour"};
    EXPECT_EQ(manifestOf(plain)["animation"].toObject()["composites"].toArray()[0].toObject().keys(),
              QStringList({"id", "label", "name", "tracks"}));
    ASSERT_TRUE(doc.colourComposites({id}, qRgb(0x4b, 0x1f, 0x6f)).ok());
    const QByteArray custom = saved(doc.content());
    EXPECT_EQ(quint8(custom[kVersionAt]), 29);
    EXPECT_EQ(with(plain, colour, QStringLiteral("#4b1f6f")), custom) << "nothing else changes";
    EXPECT_EQ(with(custom, colour, QJsonValue::Undefined), plain);
    ASSERT_TRUE(doc.labelComposites({id}, 1).ok());
    EXPECT_EQ(saved(doc.content()), plain);

    for (const QJsonValue& value : damagedColours()) {
        const QByteArray file = with(custom, colour, value);
        const auto back = parse(file);
        ASSERT_TRUE(back.ok()) << qPrintable(back.error().describe());
        EXPECT_FALSE(back.value().content.state.animation.composite(id)->colour) << value.toVariant().toString().left(20).toStdString();
        EXPECT_EQ(saved(back.value().content), plain);
    }
    for (int label = 1; label <= AnimationTrack::kLabels; ++label) {
        const auto back = parse(with(plain, {"animation", "composites", 0, "label"}, label));
        ASSERT_TRUE(back.ok());
        EXPECT_EQ(back.value().content.state.animation.composite(id)->label, label) << "Peach too";
    }
}

// The same for a track, the canvas's own or a composite's, with a label or without one.
TEST(CompositeFiles, ATracksColourIsOneMore) {
    const FirstLabels first;
    Document doc(kCompositeCanvas, Qt::white);
    const int id = drawWithComposite(doc);
    ASSERT_TRUE(doc.openComposite(id).ok());
    ASSERT_TRUE(doc.setTrackLabel(0, 3).ok());
    ASSERT_TRUE(doc.closeComposite().ok());
    const QByteArray plain = saved(doc.content());
    ASSERT_TRUE(doc.setTrackColour(0, qRgb(0x4b, 0x1f, 0x6f)).ok());
    const QByteArray outer = saved(doc.content());
    ASSERT_TRUE(doc.setTrackLabel(0, 0).ok());
    EXPECT_EQ(saved(doc.content()), plain);
    ASSERT_TRUE(doc.openComposite(id).ok());
    ASSERT_TRUE(doc.setTrackColour(0, qRgb(0x4b, 0x1f, 0x6f)).ok());
    ASSERT_TRUE(doc.closeComposite().ok());
    const QByteArray inner = saved(doc.content());

    const Path own = {"animation", "tracks", 0, "colour"}, inside = {"animation", "composites", 0, "tracks", 0, "colour"};
    for (const auto& [path, custom] : {std::pair(own, outer), std::pair(inside, inner)}) {
        EXPECT_EQ(quint8(custom[kVersionAt]), 29);
        EXPECT_EQ(with(plain, path, QStringLiteral("#4b1f6f")), custom) << "nothing else changes";
        EXPECT_EQ(with(custom, path, QJsonValue::Undefined), plain);
        const auto back = parse(custom);
        ASSERT_TRUE(back.ok());
        EXPECT_EQ(saved(back.value().content), custom);
        for (const QJsonValue& value : damagedColours()) {
            const auto opened = parse(with(custom, path, value));
            ASSERT_TRUE(opened.ok()) << qPrintable(opened.error().describe());
            EXPECT_EQ(saved(opened.value().content), plain) << value.toVariant().toString().left(20).toStdString();
        }
    }
}

// Nested composites: no file holds a block inside one, so none can be a loop either.
TEST(CompositeFiles, NestingIsRefused) {
    const QByteArray file = with(saved(canvasOf(kinds()[7])->content()), {"animation", "nextFrameId"}, 1000);  // two composites
    const QJsonArray list = manifestOf(file)["animation"].toObject()["composites"].toArray();
    ASSERT_EQ(list.size(), 2);
    // A frame added after a composite's own, whose pixels all stay: nothing else about the file is wrong.
    const auto added = [](const QByteArray& to, int in, const QJsonObject& frame) {
        return edited(to, {"animation", "composites", in, "tracks", 0, "frames"}, [&](QJsonValue v) {
            QJsonArray frames = v.toArray();
            frames.append(frame);
            return QJsonValue(frames);
        });
    };
    constexpr int kFree = 900, kAlsoFree = 901;  // frame ids the canvas doesn't use
    ASSERT_TRUE(parse(added(file, 0, {{"id", kFree}, {"hold", 1}, {"currentLayer", 0}, {"layers", QJsonArray()}})).ok())
        << "an ordinary frame there is read";
    const auto block = [&](int id, int of) { return QJsonObject{{"id", id}, {"composite", list[of].toObject()["id"]}, {"beats", 1}}; };
    for (int in = 0; in < 2; ++in)
        for (int of = 0; of < 2; ++of)
            expectCorrupt(added(file, in, block(kFree, of)), "(composite block)",
                          in == of ? "a composite inside itself" : "one inside the other");
    expectCorrupt(added(added(file, 0, block(kFree, 1)), 1, block(kAlsoFree, 0)), "(composite block)", "a loop of two");
}

// Lengths and counts past what a file holds, each within the limits of its own field; and exactly at them, which opens.
TEST(CompositeFiles, HugeOnesRefused) {
    const QByteArray file = with(saved(canvasOf(kinds()[3])->content()), {"animation", "nextFrameId"}, 5000000);
    int id = 1000;  // past the canvas's own frames
    const auto more = [&id](const QByteArray& to, const Path& frames, int count, int hold) {
        return edited(to, frames, [&](QJsonValue v) {
            QJsonArray out = v.toArray();
            for (int i = 0; i < count; ++i)
                out.append(QJsonObject{{"id", id++}, {"hold", hold}, {"currentLayer", 0}, {"layers", QJsonArray()}});
            return QJsonValue(out);
        });
    };
    const Path inside = {"animation", "composites", 0, "tracks", 0, "frames"}, timeline = {"animation", "tracks", 0, "frames"};
    constexpr int kOwnBeats = 3, kOwnFrames = 3, kBlocks = 1;  // the canvas's composite and timeline
    constexpr int kLongest = (AnimationFrame::kMaxBlockBeats - kOwnBeats) / AnimationFrame::kMaxHold;
    constexpr int kRest = AnimationFrame::kMaxBlockBeats - kOwnBeats - kLongest * AnimationFrame::kMaxHold;
    const QByteArray nearly = more(file, inside, kLongest, AnimationFrame::kMaxHold);
    const auto longest = parse(more(nearly, inside, 1, kRest));
    ASSERT_TRUE(longest.ok()) << qPrintable(longest.error().describe());
    EXPECT_EQ(longest.value().content.state.animation.composites[0]->beats(), AnimationFrame::kMaxBlockBeats);
    expectCorrupt(more(nearly, inside, 1, kRest + 1), "(composites)", "a composite one beat longer than a block");

    constexpr int kRoom = file_limits::kMaxFrames - kOwnFrames - kBlocks;
    EXPECT_TRUE(parse(more(file, timeline, kRoom, 1)).ok()) << "as many frames as a file holds";
    expectCorrupt(more(file, timeline, kRoom + 1, 1), "(animation frames)", "one more");

    const auto composites = [&](int count) {
        return edited(with(with(file, {"animation", "nextCompositeId"}, 5000), {"animation", "nextTrackId"}, 5000),
                      {"animation", "composites"}, [&](QJsonValue v) {
                          QJsonArray out = v.toArray();
                          for (int i = 1; i < count; ++i) {
                              const QJsonObject frame{{"id", id++}, {"hold", 1}, {"currentLayer", 0}, {"layers", QJsonArray()}};
                              QJsonObject c = out[0].toObject(), t = c["tracks"].toArray()[0].toObject();
                              t["id"] = 1000 + i;
                              t["frames"] = QJsonArray{frame};
                              c["id"] = 1000 + i;
                              c["tracks"] = QJsonArray{t};
                              out.append(c);
                          }
                          return QJsonValue(out);
                      });
    };
    EXPECT_TRUE(parse(composites(file_limits::kMaxComposites)).ok()) << "as many composites as a file holds";
    expectCorrupt(composites(file_limits::kMaxComposites + 1), "(composites)", "one composite more");
}

// The ids a file has used up: past the limit it is refused, and at it the canvas opens, refuses what needs another id, and still saves.
TEST(CompositeFiles, UsedUpIdsAreRefused) {
    constexpr int kMost = file_limits::kMaxNextId;
    const Path composites = {"animation", "nextCompositeId"}, tracks = {"animation", "nextTrackId"};
    Document plain(kCompositeCanvas, Qt::white);
    ASSERT_TRUE(plain.newFrame().ok());
    ASSERT_TRUE(plain.addTrack().ok());
    const QByteArray without = saved(plain.content()), file = saved(canvasOf(kinds()[0])->content());
    for (const int next : {kMost + 1, std::numeric_limits<int>::max()}) {
        expectCorrupt(with(file, composites, next), "nextCompositeId)", "composite ids used up");
        expectCorrupt(with(file, tracks, next), "nextTrackId)", "track ids used up");
        expectCorrupt(with(without, tracks, next), "nextTrackId)", "track ids used up, with no composites");
    }

    const auto expectStillWhole = [](Document& doc, const DocumentState& was) {
        EXPECT_EQ(doc.animation().nextCompositeId, was.animation.nextCompositeId);
        EXPECT_EQ(doc.animation().nextTrackId, was.animation.nextTrackId);
        EXPECT_EQ(doc.undoStack()->count(), 0);
        ASSERT_TRUE(doc.goToCell(0, 0).ok() || doc.animation().currentFrame() == 0);
        stroke(doc, 300);  // what needs no id goes on
        const auto back = parse(saved(doc.content()));
        ASSERT_TRUE(back.ok()) << qPrintable(back.error().describe());
        expectKept(doc.state(), back.value().content.state);
    };
    const auto refusedAt = [&](const QByteArray& at, const char* what, const auto& edit) {
        auto opened = parse(at);
        ASSERT_TRUE(opened.ok()) << what << ": " << qPrintable(opened.error().describe());
        Document doc(opened.value().content);
        const DocumentState was = doc.state();
        const auto r = edit(doc);
        ASSERT_FALSE(r.ok()) << what;
        EXPECT_EQ(r.error(), EditError::MoreThanAFileHolds) << what << ": " << qPrintable(describe(r.error()));
        expectStillWhole(doc, was);
    };
    const QByteArray lastComposite = with(file, composites, kMost), lastTrack = with(file, tracks, kMost);
    refusedAt(lastComposite, "making one", [](Document& doc) { return doc.makeComposite({{0, 0}}); });
    refusedAt(lastComposite, "duplicating one", [](Document& doc) { return doc.duplicateComposites({doc.animation().composites[0]->id}); });
    refusedAt(lastTrack, "duplicating its tracks",
              [](Document& doc) { return doc.duplicateComposites({doc.animation().composites[0]->id}); });
    refusedAt(lastTrack, "a new track", [](Document& doc) { return doc.addTrack(); });
    refusedAt(with(without, tracks, kMost), "a new track, with no composites", [](Document& doc) { return doc.addTrack(); });
    refusedAt(with(without, tracks, kMost), "pasting the first one", [&](Document& doc) {
        const auto from = parse(file);
        Document other(from.value().content);
        return doc.pasteComposites(other.copyComposites({other.animation().composites[0]->id}));
    });
}

// The version says whether there are composites: neither without the other, and no other version has them.
TEST(CompositeFiles, OtherVersionsHaveNone) {
    const QByteArray file = saved(canvasOf(kinds()[0])->content());
    for (int version = DoodleFormat::kOneTrackVersion; version < int(DoodleFormat::kCompositesVersion); ++version) {
        QByteArray older = file;
        older[kVersionAt] = static_cast<char>(version);
        ASSERT_FALSE(parse(older).ok()) << version;
        // Nor the list alone, with no block to give it away.
        QByteArray unused = saved(canvasOf(kinds()[2])->content());
        unused[kVersionAt] = static_cast<char>(version);
        ASSERT_FALSE(parse(unused).ok()) << version << ", unused";
    }
    Document plain(kCompositeCanvas, Qt::white);
    drawTwoTracks(plain);
    QByteArray none = saved(plain.content());
    none[kVersionAt] = static_cast<char>(DoodleFormat::kCompositesVersion);
    expectCorrupt(none, "(composites)", "the version with no composites");
    QByteArray picture = saved(Document(kCompositeCanvas, Qt::white).content());
    picture[kVersionAt] = static_cast<char>(DoodleFormat::kCompositesVersion);
    expectCorrupt(picture, "(composites)", "a picture's");
}

// Any one value of the manifest replaced by another kind of value or an extreme: refused, or read as a canvas that is whole.
TEST(CompositeFiles, OddValuesNeverHarm) {
    const QByteArray file = saved(canvasOf(kinds()[0])->content());
    std::vector<Path> paths;
    const std::function<void(const QJsonValue&, Path)> collect = [&](const QJsonValue& v, Path at) {
        paths.push_back(at);
        if (v.isObject())
            for (const QString& key : v.toObject().keys()) {
                Path next = at;
                next.push_back(key);
                collect(v.toObject()[key], next);
            }
        for (int i = 0; v.isArray() && i < v.toArray().size(); ++i) {
            Path next = at;
            next.push_back(i);
            collect(v.toArray()[i], next);
        }
    };
    collect(manifestOf(file)["animation"], {"animation"});
    ASSERT_GT(paths.size(), 100u);
    const QJsonValue odd[] = {QJsonValue::Undefined, QJsonValue::Null, true,         -1, 0, 1, 2, 7, 2147483647, 1e300,
                              QStringLiteral(""),    QJsonArray(),     QJsonObject()};
    int opened = 0, number = 0;
    for (const Path& path : paths)
        for (const QJsonValue& value : odd) {
            if (value.isUndefined() && path.back().typeId() == QMetaType::Int)
                continue;  // a list has no missing entries
            if (thread_check::leftOut(number++))
                continue;
            const auto r = parse(with(file, path, value));
            if (!r.ok())
                continue;
            ++opened;
            QStringList where;
            for (const QVariant& p : path)
                where.append(p.toString());
            SCOPED_TRACE(qPrintable(where.join('/') + QStringLiteral(" = ") +
                                    QString::fromUtf8(QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact))));
            expectWhole(r.value().content.state);
            (void)saved(r.value().content);
            ASSERT_FALSE(::testing::Test::HasFailure());
        }
    EXPECT_GT(opened, 0);
}

// A track names its layers by id. A number no id can hold is no layer's: turned into an id all the same, one past the range came
// round to another layer's.
TEST(CompositeFiles, TrackLayerIdsMustBeIds) {
    const QByteArray file = saved(canvasOf(kinds()[0])->content());
    const QJsonArray tracks = manifestOf(file)["animation"].toObject()["tracks"].toArray();
    const auto shown = std::ranges::find_if(tracks, [](const QJsonValue& t) { return !t.toObject()["layers"].toArray().isEmpty(); });
    ASSERT_NE(shown, tracks.end());
    const Path at = {"animation", "tracks", static_cast<int>(shown - tracks.begin()), "layers", 0};
    const double id = shown->toObject()["layers"].toArray()[0].toDouble();
    ASSERT_TRUE(parse(with(file, at, id)).ok());
    constexpr double kIdsRange = 4294967296.0;  // 2^32: ids are 32-bit
    for (const double none : {id + kIdsRange, id - kIdsRange, id + 0.5, -1.0, 0.0, 1e300})
        expectCorrupt(with(file, at, none), "(track layers)", qPrintable(QString::number(none)));
}

// ---- Saving ----

TEST(CompositeFiles, AFaultKeepsTheOldFile) {
    const Kind& kind = kinds()[0];
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("canvas.doodle"));
    const auto doc = canvasOf(kind);
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(doc->content(), path));
    const QByteArray before = bytesOf(path);
    stroke(*doc, 4321);

    const auto changeComposite = [](DocumentContent& back, const std::function<void(Composite&)>& change) {
        Composite c = *back.state.animation.composites[0];
        change(c);
        back.state.animation.composites[0] = std::make_shared<const Composite>(std::move(c));
    };
    const std::pair<const char*, DoodleFormat::SaveFaults> faults[] = {
        {"a pixel of a composite's frame", onReadBack([&](DocumentContent& back) {
             changeComposite(back, [](Composite& c) {
                 AnimationFrame& f = c.tracks[0].frames[1];
                 FrameNodes nodes = *f.layers->read();
                 nodes.front().pixels.writableTile(0, 0)->px[0] ^= 1;
                 f.layers = FrameLayers::make(std::move(nodes));
             });
         })},
        {"a composite's name",
         onReadBack([&](DocumentContent& back) { changeComposite(back, [](Composite& c) { c.name += QLatin1Char('x'); }); })},
        {"a composite gone", onReadBack([](DocumentContent& back) { back.state.animation.composites.clear(); })},
        {"a block's length", onReadBack([](DocumentContent& back) { ++back.state.animation.tracks[0].frames[1].hold; })},
        {"the file cut short", onWritten([](const QString& temporary) {
             QFile f(temporary);
             ASSERT_TRUE(f.resize(f.size() / 2));
         })},
        {"the file's last bytes", onWritten([](const QString& temporary) {
             QFile f(temporary);
             ASSERT_TRUE(f.resize(f.size() - 1));
         })},
    };
    for (const auto& [name, fault] : faults)
        for (const bool recovery : {false, true}) {
            DoodleFormat::setSaveFaultsForTests(fault);
            const auto done =
                recovery ? DoodleFormat::writeRecoveryCopy(doc->content(), path) : DoodleFormat::saveKeepingFrames(doc->content(), path);
            DoodleFormat::setSaveFaultsForTests({});
            EXPECT_FALSE(done.ok()) << name;
            EXPECT_EQ(bytesOf(path), before) << name;
            EXPECT_EQ(QDir(dir.path()).entryList(QDir::Files | QDir::Hidden), QStringList{QStringLiteral("canvas.doodle")}) << name;
        }
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(doc->content(), path)) << "and then it saves";
    const auto back = io::loadFile(path);
    ASSERT_TRUE(back.ok());
    expectKept(doc->state(), back.value().content.state);
}

// Saved over the file its frames are read from, again and again, with a composite open and changed in between.
TEST(CompositeFiles, SavedOverTheOpenFile) {
    const Store frames(true);
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("canvas.doodle"));
    int id = 0;
    {
        Document made(kCompositeCanvas, Qt::white);
        id = drawWithComposite(made);
        ASSERT_TRUE(DoodleFormat::saveKeepingFrames(made.content(), path));
    }
    auto loaded = io::loadFile(path);
    ASSERT_TRUE(loaded.ok());
    Document doc(loaded.value().content);
    constexpr int kSaves = 4;
    for (int i = 0; i < kSaves; ++i) {
        ASSERT_TRUE(doc.openComposite(id, i).ok());
        stroke(doc, 600 + unsigned(i));
        if (i % 2) {
            ASSERT_TRUE(doc.closeComposite().ok());
        }
        const auto done = DoodleFormat::saveKeepingFrames(doc.content(), path);
        ASSERT_TRUE(done.ok()) << qPrintable(done.error().describe());
        const auto back = io::loadFile(path);
        ASSERT_TRUE(back.ok()) << qPrintable(back.error().describe());
        expectKept(doc.state(), back.value().content.state);
        (void)doc.closeComposite();
    }
    const std::vector<QImage> last = pictures(doc.state());
    while (doc.undoStack()->canUndo())
        ASSERT_TRUE(doc.undo().ok());
    expectWhole(doc.state());
    while (doc.undoStack()->canRedo())
        ASSERT_TRUE(doc.redo().ok());
    (void)doc.closeComposite();
    expectSamePictures(last, pictures(doc.state()), "undone past every save and done again");
}

// ---- Recovery ----

TEST(CompositeFiles, RecoveryPointsIntoTheSave) {
    const Store frames(true);
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("canvas.doodle")), copy = dir.filePath(QStringLiteral("copy.doodle"));
    Document doc(kCompositeCanvas, Qt::white);
    const int id = drawWithComposite(doc);
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(doc.content(), path));
    ASSERT_TRUE(doc.openComposite(id, 0).ok());
    stroke(doc, 88);  // changed since, while open
    ASSERT_TRUE(DoodleFormat::writeRecoveryCopy(doc.content(), copy).ok());
    const QByteArray pointers = QByteArrayLiteral("FREF");
    int pointed = 0;
    for (const Chunk& c : chunksOf(bytesOf(copy)))
        pointed += c.type == pointers;
    EXPECT_GT(pointed, 0) << "frames unchanged since the save are pointed at";
    EXPECT_FALSE(io::loadFile(copy).ok()) << "and only a recovery copy may point";
    const auto back = DoodleFormat::loadRecoveryCopy(copy);
    ASSERT_TRUE(back.ok()) << qPrintable(back.error().describe());
    EXPECT_TRUE(back.value().notes.isEmpty());
    expectKept(doc.state(), back.value().content.state);

    // The saved file gone: what was only in it is blank and said so, the rest is there, and the canvas is whole and saves.
    ASSERT_TRUE(QFile::remove(path));
    const auto without = DoodleFormat::loadRecoveryCopy(copy);
    ASSERT_TRUE(without.ok()) << qPrintable(without.error().describe());
    EXPECT_EQ(without.value().notes.size(), 1);
    expectWhole(without.value().content.state);
    expectSavesSafely(without.value().content);
}

TEST(CompositeFiles, RecoveryStoreRestores) {
    QTemporaryDir root;
    const QString canvas = QStringLiteral("canvas-1");
    for (const Kind& kind : kinds()) {
        SCOPED_TRACE(kind.name);
        RecoveryStore store(root.path());
        ASSERT_TRUE(store.isOpen());
        const auto doc = canvasOf(kind);
        const RecoveryManifest manifest{QStringLiteral("Walk.doodle"), QString(), QDateTime::currentDateTimeUtc()};
        ASSERT_TRUE(store.writeCopy(canvas, doc->content(), manifest, 1));
        const std::vector<RecoveryCopy> copies = RecoveryStore::copiesIn(store.runFolder() + QLatin1Char('/') + canvas);
        ASSERT_EQ(copies.size(), 1u);
        const auto back = DoodleFormat::loadRecoveryCopy(copies[0].file);
        ASSERT_TRUE(back.ok()) << qPrintable(back.error().describe());
        expectKept(doc->state(), back.value().content.state);
    }
}

// Copies written on a thread of their own, as the program writes them, while the playhead goes over blocks and a composite opens,
// closes and is painted: each is the canvas as it was when the copy began.
TEST(CompositeFiles, CopiesWhileThePlayheadMoves) {
    const Store frames(true);
    QTemporaryDir dir;
    Document doc(kCompositeCanvas, Qt::white);
    const int id = drawWithComposite(doc);
    constexpr int kCopies = 8;
    for (int i = 0; i < kCopies; ++i) {
        const QString path = dir.filePath(QStringLiteral("copy %1.doodle").arg(i));
        const DocumentContent then = doc.content();
        bool written = false;
        std::thread copy([&] { written = DoodleFormat::writeRecoveryCopy(then, path).ok(); });
        for (int beat = 0; beat < doc.animation().totalBeats(); ++beat)
            (void)doc.goToBeat(beat);
        (void)(i % 2 ? doc.closeComposite() : doc.openComposite(id, i % 6));
        if (doc.openCompositeId() == id)
            stroke(doc, 200 + unsigned(i));
        copy.join();
        ASSERT_TRUE(written) << i;
        const auto back = DoodleFormat::loadRecoveryCopy(path);
        ASSERT_TRUE(back.ok()) << qPrintable(back.error().describe());
        expectKept(then.state, back.value().content.state);
    }
}

// ---- Limits ----

TEST(CompositeFiles, PastALimitNothingIsWritten) {
    Document doc(QSize(8, 8), Qt::white);
    drawFrames(doc, 2, 1);
    ASSERT_TRUE(doc.makeComposite(cellsOf(0, {0})).ok());
    DocumentContent content = doc.content();
    Animation& a = content.state.animation;
    while (a.composites.size() <= std::size_t(file_limits::kMaxComposites))
        a.composites.push_back(a.composites[0]);  // no edit can: the writer's own check
    QBuffer buf;
    buf.open(QIODevice::WriteOnly);
    const auto r = DoodleFormat().write(content, buf, {});
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().kind, FileError::Kind::TooLarge);
}
