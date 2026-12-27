#include "CompositeTestSupport.h"

#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <functional>
#include <memory>

// Files 0.1.5 to 0.1.52 wrote with a hidden track's layer left in the stack, or with no layer current past every track's end, which
// readers refused (DoodleFormat.cpp's repair). The ones in fixtures/older-doodle were written by those versions' own code, as saves
// and, byte for byte the same, as recovery copies.
using namespace doodlebold;
using namespace doodlebold::testing;

namespace {

const QSize kCanvas(32, 32);
constexpr int kPastEveryEnd = 9;  // a beat no track of these canvases reaches

QByteArray bytesOf(const QString& path) {
    QFile file(path);
    EXPECT_TRUE(file.open(QIODevice::ReadOnly)) << qPrintable(path);
    return file.readAll();
}

FileResult<LoadedDocument> parse(const QByteArray& bytes) {
    QBuffer buf;
    buf.setData(bytes);
    buf.open(QIODevice::ReadOnly);
    return DoodleFormat().read(buf);
}

std::vector<QString> fixtures(const QString& pattern) {
    std::vector<QString> out;
    for (const char* version : {"0.1.5", "0.1.52"}) {
        const QDir dir(QStringLiteral(DOODLEBOLD_FIXTURE_DIR "/older-doodle/%1").arg(QLatin1String(version)));
        for (const QString& name : dir.entryList({pattern}, QDir::Files, QDir::Name))
            out.push_back(dir.filePath(name));
    }
    EXPECT_FALSE(out.empty());
    return out;
}

// The file with its manifest changed and its version set. The chunks' checksums are made again.
QByteArray rewritten(const QByteArray& file, std::uint32_t version, const std::function<void(QJsonObject&)>& change = {}) {
    constexpr int kVersionAt = 8;  // after the magic
    constexpr int kHeaderBytes = 12;
    QBuffer in;
    in.setData(file);
    in.open(QIODevice::ReadOnly);
    QBuffer out;
    out.open(QIODevice::WriteOnly);
    QByteArray head = in.read(kHeaderBytes);
    head[kVersionAt] = static_cast<char>(version);
    out.write(head);
    for (auto chunk = doodle_file::readChunk(in); chunk; chunk = doodle_file::readChunk(in)) {
        QByteArray payload = chunk.value().payload;
        if (change && chunk.value().is("MNFT")) {
            QJsonObject root = QJsonDocument::fromJson(qUncompress(payload)).object();
            change(root);
            payload = qCompress(QJsonDocument(root).toJson(QJsonDocument::Compact));
        }
        EXPECT_TRUE(doodle_file::writeChunk(out, chunk.value().type.data(), payload));
        if (chunk.value().is("END "))
            break;
    }
    return out.data();
}

// Changes one track of a manifest.
std::function<void(QJsonObject&)> onTrack(int track, const std::function<void(QJsonObject&)>& change) {
    return [=](QJsonObject& root) {
        QJsonObject animation = root.value(QStringLiteral("animation")).toObject();
        QJsonArray tracks = animation.value(QStringLiteral("tracks")).toArray();
        QJsonObject t = tracks[track].toObject();
        change(t);
        tracks[track] = t;
        animation[QStringLiteral("tracks")] = tracks;
        root[QStringLiteral("animation")] = animation;
    };
}

QByteArray saved(const DocumentContent& c) {
    const EarlierTileCodecs earlier;  // tiles as every version the repair is for can hold them
    QBuffer buf;
    buf.open(QIODevice::WriteOnly);
    EXPECT_TRUE(DoodleFormat().write(c, buf, {}).ok());
    return rewritten(buf.data(), DoodleFormat::kAnimationVersion);
}

// Track 1 with two layers, the lower one in use there, held four beats; Track 2 hidden and chosen, with one painted layer.
std::unique_ptr<Document> hiddenTrackChosen() {
    auto held = std::make_unique<Document>(kCanvas, Qt::white);
    Document& doc = *held;
    const LayerId low = doc.currentLayerId();
    EXPECT_TRUE(doc.addLayer());
    doc.setCurrentLayer(low);
    EXPECT_TRUE(doc.addTrack());
    stroke(doc, 1, QRect(2, 2, 12, 12));
    EXPECT_TRUE(doc.goToCell(0, 0));
    EXPECT_TRUE(doc.setFrameHold(0, 4));
    EXPECT_TRUE(doc.setTrackHidden(1, true));
    EXPECT_TRUE(doc.goToCell(1, 0));
    return held;
}

LayerNode painted(LayerStack& stack, const QString& name, unsigned seed) {
    LayerNode n = stack.makeRaster(name);
    n.pixels = TiledImage(stack.size());
    scribble(n.pixels, QRect(10, 10, 16, 16), seed);
    return n;
}

// `n` in the stack as a hidden track's (Track 2's, if not told otherwise), and current: what New Layer did there.
void addStray(DocumentContent& c, LayerNode n, std::size_t track = 1) {
    c.state.current = n.props.id;
    c.state.animation.tracks[track].layers.push_back(n.props.id);
    c.state.layers.root().children.push_back(std::move(n));
}

DocumentContent withStray() {
    DocumentContent c = hiddenTrackChosen()->content();
    addStray(c, painted(c.state.layers, QStringLiteral("stray"), 2));
    return c;
}

// These canvases are one tile.
bool sameTile(const TiledImage& a, const TiledImage& b) {
    const auto x = a.tileShared(0, 0), y = b.tileShared(0, 0);
    return x && y && x->px == y->px;
}

std::vector<LayerId> idsOf(const std::vector<LayerNode>& nodes) {
    std::vector<LayerId> out;
    for (const LayerNode& n : nodes) {
        out.push_back(n.props.id);
        const std::vector<LayerId> inside = idsOf(n.children);
        out.insert(out.end(), inside.begin(), inside.end());
    }
    return out;
}

// Every layer of the canvas and its frames, in the order of their ids.
std::vector<LayerId> allLayers(const DocumentState& s) {
    std::vector<LayerId> out = idsOf(s.layers.root().children);
    for (const AnimationTrack& t : s.animation.tracks)
        for (const AnimationFrame& f : t.frames)
            if (f.layers) {
                const std::vector<LayerId> held = idsOf(*f.layers->read());
                out.insert(out.end(), held.begin(), held.end());
            }
    std::ranges::sort(out);
    return out;
}

std::vector<LayerId> layerIds(std::initializer_list<std::uint32_t> values) {
    std::vector<LayerId> out;
    for (const std::uint32_t v : values)
        out.emplace_back(v);
    return out;
}

// Saves, reads back and opens again as it is, with nothing left to repair.
void expectSettled(const LoadedDocument& opened) {
    expectSavesSafely(opened.content);
    const auto again = parse(saved(opened.content));
    ASSERT_TRUE(again) << qPrintable(again.error().describe());
    EXPECT_TRUE(again.value().notes.isEmpty());
    EXPECT_EQ(allLayers(again.value().content.state), allLayers(opened.content.state));
}

void expectRefused(const QByteArray& bytes, const char* problem) {
    const auto opened = parse(bytes);
    ASSERT_FALSE(opened);
    EXPECT_EQ(opened.error().kind, FileError::Kind::Corrupt);
    EXPECT_TRUE(opened.error().describe().contains(QLatin1String(problem))) << qPrintable(opened.error().describe());
}

const char* const kStrayProblem = "(animation track Track 2)";
const char* const kNoLayerProblem = "(layer ids)";

}

// A layer, folder, text layer and flattened picture made on a hidden track: it is in that track, over the layer the frame had, and
// every layer is still there. As a save and as a recovery copy.
TEST(OlderFiles, StrayLayerJoinsItsTrack) {
    for (const QString& path : fixtures(QStringLiteral("hidden-*.doodle"))) {
        SCOPED_TRACE(qPrintable(path));
        const QByteArray before = bytesOf(path);
        for (const auto& opened : {parse(before), DoodleFormat::loadRecoveryCopy(path)}) {
            ASSERT_TRUE(opened) << qPrintable(opened.error().describe());
            const LoadedDocument& file = opened.value();
            EXPECT_EQ(file.notes, QStringList{QStringLiteral("A layer made while the track “Track 2” was hidden is now in that track. "
                                                             "Show the track to see it.")});
            const DocumentState& s = file.content.state;
            EXPECT_EQ(allLayers(s), layerIds({1, 2, 3, 4}));
            const AnimationTrack& track = s.animation.tracks[1];
            EXPECT_TRUE(track.hidden && track.layers.empty());
            ASSERT_TRUE(track.frames.front().layers);
            EXPECT_EQ(idsOf(*track.frames.front().layers->read()), layerIds({3, 4}));
            EXPECT_EQ(track.frames.front().current, LayerId(4));
            const bool pastEnd = path.contains(QLatin1String("-past"));
            EXPECT_EQ(s.current, pastEnd ? kNoLayer : LayerId(1));
            expectSettled(file);
        }
        EXPECT_EQ(bytesOf(path), before) << "opening it leaves the file alone";
    }
}

// The stray layer's own square, magenta at 16,16, shows once its track does.
TEST(OlderFiles, StrayLayerShowsWithTrack) {
    for (const QString& path : fixtures(QStringLiteral("hidden-layer.doodle"))) {
        auto opened = parse(bytesOf(path));
        ASSERT_TRUE(opened) << qPrintable(opened.error().describe());
        Document doc(opened.value().content);
        ASSERT_TRUE(doc.setTrackHidden(1, false));
        EXPECT_EQ(doc.projection().pixel(20, 20), QColor(Qt::magenta).rgba());
        expectSavesSafely(doc.content());
    }
}

TEST(OlderFiles, PastEveryEndOpens) {
    for (const QString& path : fixtures(QStringLiteral("past-end*.doodle"))) {
        SCOPED_TRACE(qPrintable(path));
        for (const auto& opened : {parse(bytesOf(path)), DoodleFormat::loadRecoveryCopy(path)}) {
            ASSERT_TRUE(opened) << qPrintable(opened.error().describe());
            const LoadedDocument& file = opened.value();
            EXPECT_TRUE(file.notes.isEmpty()) << "nothing moved";
            EXPECT_TRUE(file.content.state.layers.root().children.empty()) << "past its end a track shows nothing";
            EXPECT_EQ(file.content.state.current, kNoLayer);
            EXPECT_EQ(allLayers(file.content.state), layerIds({1, 2, 3}));
            expectSettled(file);
        }
    }
}

// Opened by its path, a frame's pixels wait in the file: the stray layer joins them there, and none are lost.
TEST(OlderFiles, StrayLayerJoinsWaitingFrame) {
    const Store store(true);
    const DocumentContent c = withStray();
    const TiledImage stray = c.state.layers.root().children.back().pixels;
    const TiledImage own = c.state.animation.tracks[1].frames.front().layers->read()->front().pixels;
    const QString path = store.root.filePath(QStringLiteral("older.doodle"));
    const QByteArray bytes = saved(c);
    QFile file(path);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size());
    file.close();
    QFile in(path);
    ASSERT_TRUE(in.open(QIODevice::ReadOnly));
    const auto opened = DoodleFormat().read(in);
    ASSERT_TRUE(opened) << qPrintable(opened.error().describe());
    in.close();  // as the program closes it once read: Windows replaces no file that is open
    const auto expectWhole = [&](const DocumentContent& read) {
        const FrameLease frame = read.state.animation.tracks[1].frames.front().layers->read();
        ASSERT_EQ(frame->size(), 2u);
        EXPECT_TRUE(sameTile((*frame)[0].pixels, own));
        EXPECT_TRUE(sameTile((*frame)[1].pixels, stray));
    };
    expectWhole(opened.value().content);
    const QString copy = store.root.filePath(QStringLiteral("copy.doodle"));
    ASSERT_TRUE(DoodleFormat::writeRecoveryCopy(opened.value().content, copy));
    const auto recovered = DoodleFormat::loadRecoveryCopy(copy);
    ASSERT_TRUE(recovered) << qPrintable(recovered.error().describe());
    expectWhole(recovered.value().content);
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(opened.value().content, path)) << "over the file it was opened from";
    QFile again(path);
    ASSERT_TRUE(again.open(QIODevice::ReadOnly));
    const auto reopened = DoodleFormat().read(again);
    ASSERT_TRUE(reopened) << qPrintable(reopened.error().describe());
    expectWhole(reopened.value().content);
}

// The versions' own files, as they are and with the resolution another canvas of theirs would have had: they open with it, and it
// can be changed and saved from there.
TEST(OlderFiles, TheirOwnResolutionIsKept) {
    constexpr int kVersionAt = 8;  // after the magic
    constexpr double kAsWritten = 72.0, kTheirs = 350.5, kOurs = 300.0;
    for (const QString& path : fixtures(QStringLiteral("*.doodle"))) {
        SCOPED_TRACE(qPrintable(path));
        const QByteArray bytes = bytesOf(path);
        const auto asWritten = parse(bytes);
        ASSERT_TRUE(asWritten.ok());
        EXPECT_EQ(Document(asWritten.value().content).resolution(), kAsWritten);
        const auto back =
            parse(rewritten(bytes, std::uint8_t(bytes[kVersionAt]), [&](QJsonObject& m) { m[QStringLiteral("resolution")] = kTheirs; }));
        ASSERT_TRUE(back.ok());
        Document doc(back.value().content);
        EXPECT_EQ(doc.resolution(), kTheirs);
        ASSERT_TRUE(doc.scaleImage(doc.size(), transform::ScaleFilter::Nearest, kOurs).ok());
        QBuffer again;
        again.open(QIODevice::WriteOnly);
        ASSERT_TRUE(DoodleFormat().write(doc.content(), again, {}).ok());
        const auto reopened = parse(again.data());
        ASSERT_TRUE(reopened.ok());
        EXPECT_EQ(reopened.value().content.resolution, kOurs);
    }
}

// The hidden track's frame can't be read: refused as damaged, not given the stray layer over a blank.
TEST(OlderFiles, UnreadableFrameStaysRefused) {
    const Store store(true);
    QBuffer in;
    const QByteArray whole = saved(withStray());
    in.setData(whole);
    in.open(QIODevice::ReadOnly);
    const QString path = store.root.filePath(QStringLiteral("damaged.doodle"));
    QFile file(path);
    ASSERT_TRUE(file.open(QIODevice::ReadWrite));
    constexpr int kHeaderBytes = 12;
    file.write(in.read(kHeaderBytes));
    int last = 0, at = 0;  // the frame's layer is the last of the layers
    for (const bool counting : {true, false}) {
        in.seek(kHeaderBytes);
        for (auto chunk = doodle_file::readChunk(in); chunk; chunk = doodle_file::readChunk(in)) {
            QByteArray payload = chunk.value().payload;
            const bool layer = chunk.value().is("LAYR");
            if (counting)
                last += layer;
            else {
                if (layer && ++at == last)
                    payload.replace(payload.size() / 2, 8, QByteArray(8, '\xFF'));
                ASSERT_TRUE(doodle_file::writeChunk(file, chunk.value().type.data(), payload));
            }
            if (chunk.value().is("END "))
                break;
        }
    }
    file.seek(0);
    const auto opened = DoodleFormat().read(file);
    ASSERT_FALSE(opened);
    // Said of the track, so by the repair: the damage itself is found only when the frame is read.
    EXPECT_TRUE(opened.error().describe().contains(QLatin1String(kStrayProblem))) << qPrintable(opened.error().describe());
}

// Several, the current one inside a folder: in their order over the frame's own, and the frame remembers the one in use.
TEST(OlderFiles, StrayLayersKeepTheirOrder) {
    DocumentContent c = withStray();
    LayerNode folder = c.state.layers.makeFolder(QStringLiteral("folder"));
    folder.children.push_back(painted(c.state.layers, QStringLiteral("inside"), 3));
    const LayerId inside = folder.children.front().props.id;
    addStray(c, std::move(folder));
    c.state.current = inside;
    std::ranges::reverse(c.state.animation.tracks[1].layers);  // the stack's order counts, not the list's
    const std::vector<LayerNode>& kids = c.state.layers.root().children;
    std::vector<LayerId> wanted = idsOf(*c.state.animation.tracks[1].frames.front().layers->read());
    for (const LayerId id : idsOf({kids.end() - 2, kids.end()}))
        wanted.push_back(id);
    const auto opened = parse(saved(c));
    ASSERT_TRUE(opened) << qPrintable(opened.error().describe());
    const AnimationFrame& frame = opened.value().content.state.animation.tracks[1].frames.front();
    EXPECT_EQ(idsOf(*frame.layers->read()), wanted);
    EXPECT_EQ(frame.current, inside);
    expectSettled(opened.value());
}

// What was made there is counted: a folder once, whatever is inside it. Each track has a line of its own.
TEST(OlderFiles, StrayLayersAreCounted) {
    const auto notesOf = [](const DocumentContent& c) {
        const auto opened = parse(saved(c));
        EXPECT_TRUE(opened) << qPrintable(opened.error().describe());
        return opened ? opened.value().notes : QStringList();
    };
    const QString one = QStringLiteral("A layer made while the track “%1” was hidden is now in that track. Show the track to see it.");
    const QString two = QStringLiteral("2 layers made while the track “%1” was hidden are now in that track. Show the track to see them.");
    const QString track2 = QStringLiteral("Track 2"), track3 = QStringLiteral("Track 3");

    const std::unique_ptr<Document> doc = hiddenTrackChosen();
    ASSERT_TRUE(doc->addTrack());
    ASSERT_TRUE(doc->setTrackHidden(2, true));
    ASSERT_EQ(doc->animation().tracks[2].name, track3);
    DocumentContent c = doc->content();
    LayerNode folder = c.state.layers.makeFolder(QStringLiteral("folder"));
    folder.children.push_back(painted(c.state.layers, QStringLiteral("inside"), 2));
    folder.children.push_back(painted(c.state.layers, QStringLiteral("inside too"), 3));
    addStray(c, std::move(folder));
    EXPECT_EQ(notesOf(c), QStringList{one.arg(track2)}) << "a folder with two layers inside";
    addStray(c, painted(c.state.layers, QStringLiteral("stray"), 4));
    EXPECT_EQ(notesOf(c), QStringList{two.arg(track2)});
    addStray(c, painted(c.state.layers, QStringLiteral("other"), 5), 2);
    EXPECT_EQ(notesOf(c), (QStringList{two.arg(track2), one.arg(track3)}));
}

// The layer chosen in its place is the one in use on the shown track, not that track's top one.
TEST(OlderFiles, RepairChoosesLayerInUse) {
    const auto opened = parse(saved(withStray()));
    ASSERT_TRUE(opened) << qPrintable(opened.error().describe());
    const DocumentState& s = opened.value().content.state;
    ASSERT_EQ(s.layers.root().children.size(), 2u);
    EXPECT_EQ(s.current, s.layers.root().children.front().props.id);
    EXPECT_EQ(s.animation.currentTrack, 1);
    expectSettled(opened.value());
}

TEST(OlderFiles, NearlyStrayStaysRefused) {
    const std::unique_ptr<Document> doc = hiddenTrackChosen();
    ASSERT_TRUE(doc->goToCell(0, 0));
    ASSERT_TRUE(doc->newFrame());  // away from the playhead, held by its frame
    const LayerId away = doc->currentLayerId();
    ASSERT_TRUE(doc->goToCell(0, 0));
    DocumentContent c = doc->content();
    addStray(c, painted(c.state.layers, QStringLiteral("stray"), 2));
    const QByteArray file = saved(c);
    ASSERT_TRUE(parse(file));
    const auto listing = [&](const QJsonArray& layers) {
        return rewritten(file, DoodleFormat::kAnimationVersion, onTrack(1, [&](QJsonObject& t) { t[QStringLiteral("layers")] = layers; }));
    };
    const auto number = [](LayerId id) { return QJsonValue(double(id.value())); };
    const QJsonValue stray = number(c.state.current);
    const QJsonValue track1s = number(c.state.layers.root().children.front().props.id);
    expectRefused(listing({stray, track1s}), kStrayProblem);
    expectRefused(listing({stray, stray}), kStrayProblem);
    expectRefused(listing({stray, number(away)}), kStrayProblem);
    expectRefused(rewritten(file, DoodleFormat::kAnimationVersion, onTrack(1, [](QJsonObject& t) { t[QStringLiteral("current")] = 0; })),
                  kStrayProblem);

    DocumentContent inFolder = c;  // the stray layer inside a folder of the shown track
    LayerNode folder = inFolder.state.layers.makeFolder(QStringLiteral("folder"));
    std::vector<LayerNode>& kids = inFolder.state.layers.root().children;
    folder.children.push_back(std::move(kids.back()));
    kids.pop_back();
    inFolder.state.animation.tracks[0].layers.push_back(folder.props.id);
    kids.push_back(std::move(folder));
    expectRefused(saved(inFolder), kStrayProblem);

    DocumentContent alone = c;  // nothing else in the stack
    std::vector<LayerNode>& left = alone.state.layers.root().children;
    left.erase(left.begin(), left.end() - 1);
    alone.state.animation.tracks[0].layers.clear();
    expectRefused(saved(alone), kStrayProblem);
}

TEST(OlderFiles, NoLayerWhileShownIsRefused) {
    const auto unnamed = [](QJsonObject& root) { root[QStringLiteral("currentLayer")] = 0; };
    const auto naming = [&](const DocumentContent& c, int layer) {
        return rewritten(saved(c), DoodleFormat::kAnimationVersion,
                         [=](QJsonObject& root) { root[QStringLiteral("currentLayer")] = layer; });
    };
    const std::unique_ptr<Document> shown = hiddenTrackChosen();
    Document& doc = *shown;
    expectRefused(naming(doc.content(), 0), kNoLayerProblem);  // Track 1 still shows
    ASSERT_TRUE(doc.goToBeat(kPastEveryEnd));
    ASSERT_TRUE(parse(naming(doc.content(), 0)));
    constexpr int kNoSuchLayer = 77;
    expectRefused(naming(doc.content(), kNoSuchLayer), kNoLayerProblem);
    expectRefused(rewritten(saved(Document(kCanvas, Qt::white).content()), DoodleFormat::kVersion, unnamed), kNoLayerProblem);  // a picture

    // A Hold Always frame plays past the length written for it, to the end of the longest track, a hidden one too.
    const std::unique_ptr<Document> always = hiddenTrackChosen();
    Document& held = *always;
    ASSERT_TRUE(held.setFrameHold(0, AnimationFrame::kMaxHold));
    ASSERT_TRUE(held.setTrackHidden(1, false));
    ASSERT_TRUE(held.newFrame());
    ASSERT_TRUE(held.setFrameHold(1, AnimationFrame::kMaxHold));
    ASSERT_TRUE(held.setTrackHidden(1, true));
    ASSERT_TRUE(held.goToCell(0, 0));
    ASSERT_TRUE(held.setHoldAlways(0, true));
    ASSERT_TRUE(held.goToBeat(AnimationFrame::kMaxHold + 1));
    expectRefused(naming(held.content(), 0), kNoLayerProblem);
}

// Only the versions these files were written as are repaired.
TEST(OlderFiles, OtherVersionsStayRefused) {
    const std::unique_ptr<Document> past = hiddenTrackChosen();
    ASSERT_TRUE(past->goToBeat(kPastEveryEnd));
    const QByteArray stray = saved(withStray());
    const QByteArray noLayer = rewritten(saved(past->content()), DoodleFormat::kAnimationVersion,
                                         [](QJsonObject& root) { root[QStringLiteral("currentLayer")] = 0; });
    for (const std::uint32_t version : {DoodleFormat::kAnimationVersion, DoodleFormat::kEightBitVersion, DoodleFormat::kSharedTilesVersion,
                                        DoodleFormat::kOffCanvasMaskVersion}) {
        EXPECT_TRUE(parse(rewritten(stray, version))) << version;
        EXPECT_TRUE(parse(rewritten(noLayer, version))) << version;
    }
    for (const std::uint32_t version : {DoodleFormat::kVersion, DoodleFormat::kFramesTracksVersion, DoodleFormat::kTrackSharedVersion,
                                        DoodleFormat::kSplitTilesVersion, DoodleFormat::kModelledTilesVersion}) {
        SCOPED_TRACE(version);
        EXPECT_TRUE(parse(rewritten(saved(hiddenTrackChosen()->content()), version))) << "but for the mark it opens";
        expectRefused(rewritten(stray, version), kStrayProblem);
        expectRefused(rewritten(noLayer, version), kNoLayerProblem);
    }
    EXPECT_FALSE(parse(rewritten(stray, DoodleFormat::kCompositesVersion)));
    EXPECT_FALSE(parse(rewritten(noLayer, DoodleFormat::kCompositesVersion)));
}

// A save's read-back doesn't repair: a canvas that came to have such a layer is refused, not saved.
TEST(OlderFiles, ReadBackRepairsNothing) {
    const EarlierTileCodecs earlier;  // a version that opening repairs
    QTemporaryDir dir;
    const DocumentContent c = withStray();
    const QString path = dir.filePath(QStringLiteral("stray.doodle"));
    // Refused by the reading itself, with a file's own words, not only by the comparison after it.
    const auto save = DoodleFormat::saveKeepingFrames(c, path);
    ASSERT_FALSE(save);
    EXPECT_TRUE(save.error().describe().contains(QLatin1String(kStrayProblem))) << qPrintable(save.error().describe());
    const auto copy = DoodleFormat::writeRecoveryCopy(c, path);
    ASSERT_FALSE(copy);
    EXPECT_TRUE(copy.error().describe().contains(QLatin1String(kStrayProblem))) << qPrintable(copy.error().describe());
    EXPECT_FALSE(QFile::exists(path));
}
