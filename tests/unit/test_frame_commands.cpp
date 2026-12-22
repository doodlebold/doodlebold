// Frames commands: an edit on several selected frames, of one track or several, each frame's layers changed alone, in one undo step
// (Document::clearFramesToOneLayer, changeFrames, changeNamedLayers; animation_ops::onFrames).

#include "core/animation/AnimationOps.h"
#include "core/document/Document.h"
#include "core/document/LayerOps.h"
#include "core/effects/EffectJob.h"
#include "core/effects/EffectSession.h"
#include "core/io/DoodleFormat.h"
#include "core/io/FileIo.h"
#include "core/io/FileLimits.h"

#include <QTemporaryDir>
#include <QUndoStack>

#include <chrono>
#include <set>

#include <gtest/gtest.h>

using namespace doodlebold;

namespace {

constexpr QSize kCanvas(32, 32);
const QString kLines = QStringLiteral("Lines");

// The names of frame `frame`'s own layers, top-level ones, bottom first.
QStringList namesIn(const Document& doc, int frame) {
    QStringList out;
    for (const LayerNode* n : animation_ops::ownLayers(doc.state(), frame).nodes)
        out << n->props.name;
    return out;
}

// The colour at the canvas's middle of frame `frame`'s layer named `name` (the first of them), or none.
QColor colourOf(const Document& doc, int frame, const QString& name) {
    for (const LayerNode* n : animation_ops::ownLayers(doc.state(), frame).nodes)
        if (n->props.name == name)
            return n->pixels.isEmpty() ? QColor() : QColor::fromRgba(n->pixels.toImage(QRect(QPoint(), kCanvas)).pixel(16, 16));
    return {};
}

// Frames of the one track these tests draw on.
std::vector<animation_ops::FrameCell> cells(std::initializer_list<int> frames) {
    std::vector<animation_ops::FrameCell> out;
    for (const int f : frames)
        out.push_back({0, f});
    return out;
}

void rename(Document& doc, const QString& name) {
    LayerProps props = doc.currentLayer()->props;
    props.name = name;
    ASSERT_TRUE(doc.setLayerProps(doc.currentLayerId(), props));
}

// Four frames. Frames 1, 2 and 3 have a layer "Lines" over the first, filled red, green and blue; frame 0 has none. The
// playhead on frame 2, "Lines" current.
void fourFrames(Document& doc) {
    for (int f = 1; f < 4; ++f) {
        ASSERT_TRUE(doc.newFrame());
        ASSERT_TRUE(doc.addLayer());
        rename(doc, kLines);
        ASSERT_TRUE(doc.fillLayer(doc.currentLayerId(), f == 1 ? Qt::red : f == 2 ? Qt::green : Qt::blue));
    }
    ASSERT_TRUE(doc.goToFrame(2));
    ASSERT_EQ(doc.currentLayer()->props.name, kLines);
}

}

TEST(FrameCommands, MissingLayerIsSkipped) {
    Document doc(kCanvas, Qt::white);
    fourFrames(doc);
    EXPECT_EQ(animation_ops::framesWithout(doc.state(), cells({0, 1, 3}), kLines), cells({0}));
    EXPECT_TRUE(animation_ops::framesWithout(doc.state(), cells({1, 2}), kLines).empty());
}

// The layer of the current layer's name changed in each selected frame, the frame at the playhead too; a frame without one and a
// frame not selected left as they were; one undo step puts it all back.
TEST(FrameCommands, NamedLayerInOneStep) {
    Document doc(kCanvas, Qt::white);
    fourFrames(doc);
    const int steps = doc.undoStack()->count();
    const auto fillYellow = [](DocumentState& t, LayerId id) { return layer_ops::fill(t, id, Qt::yellow); };
    ASSERT_TRUE(doc.changeNamedLayers(QStringLiteral("Fill"), cells({0, 2, 3}), kLines, fillYellow));
    EXPECT_EQ(doc.undoStack()->count(), steps + 1);
    EXPECT_EQ(colourOf(doc, 1, kLines), QColor(Qt::red)) << "not selected";
    EXPECT_EQ(colourOf(doc, 2, kLines), QColor(Qt::yellow)) << "at the playhead";
    EXPECT_EQ(colourOf(doc, 3, kLines), QColor(Qt::yellow));
    EXPECT_EQ(namesIn(doc, 0), QStringList{QStringLiteral("Layer1")}) << "no Lines: passed by";
    EXPECT_TRUE(animation_ops::ownLayers(doc.state(), 0).nodes.front()->pixels.isEmpty());
    EXPECT_EQ(doc.currentFrame(), 2);
    EXPECT_EQ(doc.currentLayer()->props.name, kLines);
    EXPECT_EQ(QColor::fromRgba(doc.projection().pixel(16, 16)), QColor(Qt::yellow));
    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(colourOf(doc, 2, kLines), QColor(Qt::green));
    EXPECT_EQ(colourOf(doc, 3, kLines), QColor(Qt::blue));
}

// Several layers of the name in a frame are all changed.
TEST(FrameCommands, EveryNamedLayerChanges) {
    Document doc(kCanvas, Qt::white);
    fourFrames(doc);
    ASSERT_TRUE(doc.goToFrame(3));
    ASSERT_TRUE(doc.duplicateLayer(doc.currentLayerId()));
    rename(doc, kLines);
    ASSERT_EQ(namesIn(doc, 3), (QStringList{QStringLiteral("Layer1"), kLines, kLines}));
    int changed = 0;
    const auto count = [&changed](DocumentState& t, LayerId id) {
        ++changed;
        return layer_ops::fill(t, id, Qt::yellow);
    };
    ASSERT_TRUE(doc.changeNamedLayers(QStringLiteral("Fill"), cells({3}), kLines, count));
    EXPECT_EQ(changed, 2);
}

// A frame the command leaves as it was doesn't stop the others; a refusal in any frame stops it all, the canvas as it was.
TEST(FrameCommands, RefusalStopsItAll) {
    Document doc(kCanvas, Qt::white);
    fourFrames(doc);
    const int steps = doc.undoStack()->count();
    const auto onlyFrame3 = [](DocumentState& t, LayerId id) {
        const bool blue = t.layers.find(id)->pixels.toImage(QRect(QPoint(), kCanvas)).pixel(16, 16) == QColor(Qt::blue).rgba();
        return blue ? layer_ops::fill(t, id, Qt::yellow) : EditResult<>::failure(EditError::NoChange);
    };
    ASSERT_TRUE(doc.changeNamedLayers(QStringLiteral("Fill"), cells({1, 2, 3}), kLines, onlyFrame3));
    EXPECT_EQ(colourOf(doc, 3, kLines), QColor(Qt::yellow));
    const auto refuseFrame2 = [](DocumentState& t, LayerId id) {
        const bool green = t.layers.find(id)->pixels.toImage(QRect(QPoint(), kCanvas)).pixel(16, 16) == QColor(Qt::green).rgba();
        return green ? EditResult<>::failure(EditError::LayerLocked) : layer_ops::fill(t, id, Qt::black);
    };
    const EditResult<> refused = doc.changeNamedLayers(QStringLiteral("Fill"), cells({1, 2, 3}), kLines, refuseFrame2);
    ASSERT_FALSE(refused);
    EXPECT_EQ(refused.error(), EditError::LayerLocked);
    EXPECT_EQ(colourOf(doc, 1, kLines), QColor(Qt::red));
    EXPECT_EQ(doc.undoStack()->count(), steps + 1);
    EXPECT_EQ(doc.changeNamedLayers(QStringLiteral("Fill"), cells({0}), kLines, onlyFrame3).error(), EditError::NoChange);
}

// Clear: every layer of each selected frame goes, one empty layer left, not by name; one undo step.
TEST(FrameCommands, ClearLeavesOneEmptyLayer) {
    Document doc(kCanvas, Qt::white);
    fourFrames(doc);
    const int steps = doc.undoStack()->count();
    ASSERT_TRUE(doc.clearFramesToOneLayer(cells({1, 2})));
    EXPECT_EQ(doc.undoStack()->count(), steps + 1);
    for (const int f : {1, 2}) {
        const auto own = animation_ops::ownLayers(doc.state(), f);
        ASSERT_EQ(own.nodes.size(), 1u) << f;
        EXPECT_EQ(own.nodes.front()->props.name, QStringLiteral("Layer1"));
        EXPECT_TRUE(own.nodes.front()->pixels.isEmpty());
    }
    EXPECT_EQ(namesIn(doc, 3), (QStringList{QStringLiteral("Layer1"), kLines}));
    EXPECT_EQ(colourOf(doc, 3, kLines), QColor(Qt::blue));
    EXPECT_EQ(QColor::fromRgba(doc.projection().pixel(16, 16)), QColor(Qt::white)) << "the frame at the playhead, cleared";
    ASSERT_NE(doc.currentLayer(), nullptr);
    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(namesIn(doc, 1), (QStringList{QStringLiteral("Layer1"), kLines}));
    EXPECT_EQ(colourOf(doc, 2, kLines), QColor(Qt::green));
    EXPECT_EQ(QColor::fromRgba(doc.projection().pixel(16, 16)), QColor(Qt::green));
}

// A Frames command can be stopped partway, the canvas left as it was.
TEST(FrameCommands, CancellingLeavesTheCanvasAsItWas) {
    Document doc(kCanvas, Qt::white);
    fourFrames(doc);
    const int steps = doc.undoStack()->count();
    const EditResult<> stopped = doc.clearFramesToOneLayer(cells({1, 2, 3}), [](int done, int) { return done < 2; });
    ASSERT_FALSE(stopped);
    EXPECT_EQ(stopped.error(), EditError::Cancelled);
    EXPECT_EQ(doc.undoStack()->count(), steps);
    EXPECT_EQ(namesIn(doc, 1), (QStringList{QStringLiteral("Layer1"), kLines}));
}

// An effect on each frame's named layer at once gives what the session gives the current layer, and is refused where a session
// is.
TEST(FrameCommands, EffectMatchesSession) {
    Document doc(kCanvas, Qt::white);
    fourFrames(doc);
    const EffectSettings invert = EffectSettings::start(EffectKind::Invert, kCanvas);
    ASSERT_TRUE(doc.changeNamedLayers(QStringLiteral("Invert"), cells({1, 3}), kLines,
                                      [&](DocumentState& t, LayerId id) { return applyEffectAtOnce(t, id, invert); }));
    EXPECT_EQ(colourOf(doc, 1, kLines), QColor(Qt::cyan));
    EXPECT_EQ(colourOf(doc, 2, kLines), QColor(Qt::green));
    EXPECT_EQ(colourOf(doc, 3, kLines), QColor(Qt::yellow));
    // The same through a session, on the current layer.
    auto session = EffectSession::begin(doc, invert);
    ASSERT_TRUE(session);
    session.value()->compute();
    ASSERT_TRUE(session.value()->waitForResult(std::chrono::seconds(10)));
    ASSERT_TRUE(session.value()->commit());
    EXPECT_EQ(colourOf(doc, 2, kLines), QColor(Qt::magenta));

    DocumentState folder = doc.state();
    const auto made = layer_ops::addFolder(folder);
    ASSERT_TRUE(made);
    EXPECT_EQ(applyEffectAtOnce(folder, made.value(), invert).error(), EditError::NotARasterLayer);
}

// Frames of two tracks selected: each track's frames changed in the same undo step, the frames at both playheads too; a locked
// track among them stops it all (decided 2026-12-15: every selected frame of every track counts).
TEST(FrameCommands, TracksChangeInOneStep) {
    Document doc(kCanvas, Qt::white);
    fourFrames(doc);
    const EditResult<int> added = doc.addTrack();
    ASSERT_TRUE(added);
    const int upper = added.value();
    ASSERT_TRUE(doc.newFrame());
    for (const int f : {0, 1}) {
        (void)doc.goToCell(upper, f);
        ASSERT_TRUE(doc.addLayer());
        rename(doc, kLines);
        ASSERT_TRUE(doc.fillLayer(doc.currentLayerId(), Qt::red));
    }
    const auto lines = [&](int track, int frame) {
        for (const LayerNode* n : animation_ops::ownLayers(doc.state(), track, frame).nodes)
            if (n->props.name == kLines)
                return QColor::fromRgba(n->pixels.toImage(QRect(QPoint(), kCanvas)).pixel(16, 16));
        return QColor();
    };
    const std::vector<animation_ops::FrameCell> chosen = {{0, 1}, {0, 3}, {upper, 0}, {upper, 1}};
    const int steps = doc.undoStack()->count();
    const auto fillYellow = [](DocumentState& t, LayerId id) { return layer_ops::fill(t, id, Qt::yellow); };
    ASSERT_TRUE(doc.changeNamedLayers(QStringLiteral("Fill"), chosen, kLines, fillYellow));
    EXPECT_EQ(doc.undoStack()->count(), steps + 1);
    for (const animation_ops::FrameCell& c : chosen)
        EXPECT_EQ(lines(c.track, c.frame), QColor(Qt::yellow)) << c.track << " " << c.frame;
    EXPECT_EQ(lines(0, 2), QColor(Qt::green)) << "not selected";
    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(lines(upper, 1), QColor(Qt::red));
    EXPECT_EQ(lines(0, 3), QColor(Qt::blue));

    ASSERT_TRUE(doc.setTrackLocked(0, true));
    EXPECT_EQ(doc.changeNamedLayers(QStringLiteral("Fill"), chosen, kLines, fillYellow).error(), EditError::TrackLocked);
    EXPECT_EQ(lines(upper, 0), QColor(Qt::red)) << "nothing changed";
}

// A timeline frame command on two tracks: each track's frames as if it were current, in one step; the current track, the
// playhead and the current layer as they were before the current track's own part (decided 2026-12-15).
TEST(FrameCommands, OnEachTrackCoversAll) {
    Document doc(kCanvas, Qt::white);
    fourFrames(doc);
    const EditResult<int> added = doc.addTrack();
    ASSERT_TRUE(added);
    const int upper = added.value();
    ASSERT_TRUE(doc.newFrame());
    ASSERT_TRUE(doc.goToCell(0, 2));
    const LayerId layer = doc.currentLayerId();
    const int steps = doc.undoStack()->count();
    const auto hold = [](DocumentState& s, std::vector<int> frames) { return animation_ops::setHolds(s, std::move(frames), 4); };
    ASSERT_TRUE(doc.changeEachTrack(QStringLiteral("Hold"), {{0, 1}, {upper, 0}, {upper, 1}}, hold));
    EXPECT_EQ(doc.undoStack()->count(), steps + 1);
    const Animation& a = doc.animation();
    EXPECT_EQ(a.tracks[0].holdOf(1), 4);
    EXPECT_EQ(a.tracks[static_cast<std::size_t>(upper)].holdOf(0), 4);
    EXPECT_EQ(a.tracks[static_cast<std::size_t>(upper)].holdOf(1), 4);
    EXPECT_EQ(a.currentTrack, 0);
    EXPECT_EQ(doc.currentFrame(), 2);
    EXPECT_EQ(doc.currentLayerId(), layer);
    // Only another track's frames: the current track and playhead stay all the same.
    const auto duplicate = [](DocumentState& s, std::vector<int> frames) -> EditResult<> {
        const EditResult<int> copied = animation_ops::duplicateFrames(s, std::move(frames));
        return copied ? EditResult<>{} : EditResult<>::failure(copied.error());
    };
    ASSERT_TRUE(doc.changeEachTrack(QStringLiteral("Duplicate"), {{upper, 0}}, duplicate));
    EXPECT_EQ(a.tracks[static_cast<std::size_t>(upper)].frameCount(), 3);
    EXPECT_EQ(a.currentTrack, 0);
    EXPECT_EQ(doc.currentFrame(), 2);
    EXPECT_EQ(doc.currentLayerId(), layer);
    ASSERT_TRUE(doc.setTrackLocked(upper, true));
    EXPECT_EQ(doc.changeEachTrack(QStringLiteral("Hold"), {{0, 0}, {upper, 0}}, hold).error(), EditError::TrackLocked);
    EXPECT_EQ(a.tracks[0].holdOf(0), 1) << "nothing changed";
}

namespace {

// The colours of the layers "Lines" on the one track's frames, in order (none: no colour).
std::vector<QColor> lineColours(const Document& doc) {
    std::vector<QColor> out;
    for (int f = 0; f < doc.frameCount(); ++f)
        out.push_back(colourOf(doc, f, kLines));
    return out;
}

std::vector<int> holdsOf(const AnimationTrack& t) {
    std::vector<int> out;
    for (int f = 0; f < t.frameCount(); ++f)
        out.push_back(t.holdOf(f));
    return out;
}

const QColor kRed(Qt::red);
const QColor kGreen(Qt::green);
const QColor kBlue(Qt::blue);
const QColor kNone;

}

// Repeat …: three times plays the frames, then all their copies in order, twice; the copies keep the holds, and the playhead
// goes to the first copy of the frame it was on.
TEST(FrameCommands, RepeatKeepsOrderAndHolds) {
    Document doc(kCanvas, Qt::white);
    fourFrames(doc);
    ASSERT_TRUE(doc.setFrameHold(1, 3));
    ASSERT_TRUE(doc.repeatFrames(cells({1, 2}), 3));
    EXPECT_EQ(lineColours(doc), (std::vector<QColor>{kNone, kRed, kGreen, kRed, kGreen, kRed, kGreen, kBlue}));
    EXPECT_EQ(holdsOf(doc.animation().tracks[0]), (std::vector<int>{1, 3, 1, 3, 1, 3, 1, 1}));
    EXPECT_EQ(doc.currentFrame(), 4) << "it was on the green frame";
    EXPECT_EQ(doc.currentLayer()->props.name, kLines);
    EXPECT_EQ(QColor::fromRgba(doc.projection().pixel(16, 16)), kGreen);
}

// The copies' layers have ids of their own, and painting one leaves the original and the other copy as they were.
TEST(FrameCommands, RepeatedLayersAreTheirOwn) {
    Document doc(kCanvas, Qt::white);
    fourFrames(doc);
    ASSERT_TRUE(doc.repeatFrames(cells({2}), 3));
    std::set<LayerId> ids;
    std::size_t layers = 0;
    for (int f = 0; f < doc.frameCount(); ++f)
        for (const LayerNode* n : animation_ops::ownLayers(doc.state(), f).nodes) {
            ids.insert(n->props.id);
            ++layers;
        }
    EXPECT_EQ(ids.size(), layers);
    ASSERT_EQ(doc.currentFrame(), 3);
    ASSERT_TRUE(doc.fillLayer(doc.currentLayerId(), Qt::yellow));
    EXPECT_EQ(lineColours(doc), (std::vector<QColor>{kNone, kRed, kGreen, QColor(Qt::yellow), kGreen, kBlue}));
}

// Frames selected with gaps: only they are repeated, after the last of them.
TEST(FrameCommands, RepeatSkipsTheGaps) {
    Document doc(kCanvas, Qt::white);
    fourFrames(doc);
    ASSERT_TRUE(doc.repeatFrames(cells({3, 1}), 3));
    EXPECT_EQ(lineColours(doc), (std::vector<QColor>{kNone, kRed, kGreen, kBlue, kRed, kBlue, kRed, kBlue}));
    EXPECT_EQ(doc.currentFrame(), 4) << "the frame it was on isn't repeated: the first copy";
}

// Each track's own frames repeat after its last selected one, in one undo step; undo and redo bring it all back and again.
TEST(FrameCommands, RepeatOnTwoTracksInOneStep) {
    Document doc(kCanvas, Qt::white);
    fourFrames(doc);
    const EditResult<int> added = doc.addTrack();
    ASSERT_TRUE(added);
    const int upper = added.value();
    ASSERT_TRUE(doc.newFrame());
    ASSERT_TRUE(doc.setFrameHold(1, 5));
    ASSERT_TRUE(doc.goToCell(0, 2));
    const int steps = doc.undoStack()->count();
    ASSERT_TRUE(doc.repeatFrames({{0, 1}, {0, 2}, {upper, 0}, {upper, 1}}, 3));
    EXPECT_EQ(doc.undoStack()->count(), steps + 1);
    const auto repeated = [&] {
        EXPECT_EQ(lineColours(doc), (std::vector<QColor>{kNone, kRed, kGreen, kRed, kGreen, kRed, kGreen, kBlue}));
        EXPECT_EQ(holdsOf(doc.animation().tracks[static_cast<std::size_t>(upper)]), (std::vector<int>{1, 5, 1, 5, 1, 5}));
        EXPECT_EQ(doc.animation().currentTrack, 0);
        EXPECT_EQ(doc.currentFrame(), 4);
    };
    repeated();
    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(lineColours(doc), (std::vector<QColor>{kNone, kRed, kGreen, kBlue}));
    EXPECT_EQ(holdsOf(doc.animation().tracks[static_cast<std::size_t>(upper)]), (std::vector<int>{1, 5}));
    EXPECT_EQ(doc.currentFrame(), 2);
    ASSERT_TRUE(doc.redo());
    repeated();
}

// A background held Always under a walk, both repeated: each copy holds as long as the background showed, a plain hold as
// Duplicate's copy is, so the two tracks still end together.
TEST(FrameCommands, RepeatOfHoldAlwaysInStep) {
    Document doc(kCanvas, Qt::white);
    fourFrames(doc);
    const EditResult<int> added = doc.addTrack();
    ASSERT_TRUE(added);
    const int upper = added.value();
    ASSERT_TRUE(doc.setHoldAlways(0, true));
    const auto background = [&] { return doc.animation().tracks[static_cast<std::size_t>(upper)]; };
    ASSERT_EQ(background().holdOf(0), 4);
    ASSERT_TRUE(doc.repeatFrames({{0, 0}, {0, 1}, {0, 2}, {0, 3}, {upper, 0}}, 3));
    EXPECT_EQ(doc.animation().tracks[0].totalBeats(), 12);
    EXPECT_EQ(holdsOf(background()), (std::vector<int>{4, 4, 4}));
    EXPECT_FALSE(background().frames.back().holdAlways);
}

// A locked track among the selected ones refuses the whole repeat, as it does Duplicate.
TEST(FrameCommands, RepeatOnLockedTrackFails) {
    Document doc(kCanvas, Qt::white);
    fourFrames(doc);
    const EditResult<int> added = doc.addTrack();
    ASSERT_TRUE(added);
    const int upper = added.value();
    ASSERT_TRUE(doc.setTrackLocked(upper, true));
    ASSERT_TRUE(doc.goToCell(0, 2));
    const int steps = doc.undoStack()->count();
    EXPECT_EQ(doc.repeatFrames({{0, 1}, {upper, 0}}, 3).error(), EditError::TrackLocked);
    EXPECT_EQ(doc.frameCount(), 4);
    EXPECT_EQ(doc.undoStack()->count(), steps);
}

// The most repeats a file's layer limit leaves room for are made; one more is refused with the canvas as it was. The layers
// counted are those of every selected track, inside folders too, at the playhead and away from it.
TEST(FrameCommands, RepeatStopsAtTheLayerLimit) {
    Document doc(kCanvas, Qt::white);
    fourFrames(doc);
    const EditResult<int> added = doc.addTrack();
    ASSERT_TRUE(added);
    const int upper = added.value();
    ASSERT_TRUE(doc.goToCell(0, 1));
    ASSERT_TRUE(doc.addFolder());
    ASSERT_TRUE(doc.addLayer());
    const std::vector<animation_ops::FrameCell> chosen = {{0, 1}, {0, 3}, {upper, 0}};
    constexpr int kChosenLayers = 4 + 2 + 1;  // the frame with a folder and a layer more, one of two layers, the new track's one
    const int before = animation_ops::layersAndFolders(doc.state());
    const int most = 1 + (file_limits::kMaxLayers - before) / kChosenLayers;
    const int steps = doc.undoStack()->count();
    const EditResult<> refused = doc.repeatFrames(chosen, most + 1);
    ASSERT_FALSE(refused);
    EXPECT_EQ(refused.error(), EditError::TooManyLayers);
    EXPECT_EQ(doc.frameCount(), 4);
    EXPECT_EQ(animation_ops::layersAndFolders(doc.state()), before);
    EXPECT_EQ(doc.undoStack()->count(), steps);
    ASSERT_TRUE(doc.repeatFrames(chosen, most));
    EXPECT_EQ(animation_ops::layersAndFolders(doc.state()), before + (most - 1) * kChosenLayers);
}

// A repeated animation saved and opened again has every copy, with its drawing and hold.
TEST(FrameCommands, RepeatSavesAndReopens) {
    Document doc(kCanvas, Qt::white);
    fourFrames(doc);
    ASSERT_TRUE(doc.setFrameHold(1, 3));
    ASSERT_TRUE(doc.repeatFrames(cells({1, 2}), 3));
    const QTemporaryDir folder;
    ASSERT_TRUE(folder.isValid());
    const QString path = folder.filePath(QStringLiteral("repeated.doodle"));
    ASSERT_TRUE(io::saveFile(doc.content(), path, DoodleFormat()));
    auto opened = io::loadFile(path);
    ASSERT_TRUE(opened);
    const Document again(std::move(opened.value().content));
    EXPECT_EQ(lineColours(again), lineColours(doc));
    EXPECT_EQ(holdsOf(again.animation().tracks[0]), holdsOf(doc.animation().tracks[0]));
}
