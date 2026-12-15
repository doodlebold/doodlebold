// Frames commands: an edit on several selected frames, of one track or several, each frame's layers changed alone, in one undo step
// (Document::clearFramesToOneLayer, changeFrames, changeNamedLayers; animation_ops::onFrames).

#include "core/animation/AnimationOps.h"
#include "core/document/Document.h"
#include "core/document/LayerOps.h"
#include "core/effects/EffectJob.h"
#include "core/effects/EffectSession.h"

#include <QUndoStack>

#include <chrono>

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

TEST(FrameCommands, AFrameWithoutTheLayerIsNamedAndPassedBy) {
    Document doc(kCanvas, Qt::white);
    fourFrames(doc);
    EXPECT_EQ(animation_ops::framesWithout(doc.state(), cells({0, 1, 3}), kLines), cells({0}));
    EXPECT_TRUE(animation_ops::framesWithout(doc.state(), cells({1, 2}), kLines).empty());
}

// The layer of the current layer's name changed in each selected frame, the frame at the playhead too; a frame without one and a
// frame not selected left as they were; one undo step puts it all back.
TEST(FrameCommands, ANamedLayerIsChangedInEachSelectedFrameInOneUndoStep) {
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
TEST(FrameCommands, EveryLayerOfTheNameInAFrameIsChanged) {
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
TEST(FrameCommands, NoChangeInAFramePassesAndARefusalStopsItAll) {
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
TEST(FrameCommands, ClearLeavesEachSelectedFrameOneEmptyLayer) {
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
TEST(FrameCommands, AnEffectAtOnceGivesTheSessionsPixels) {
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
TEST(FrameCommands, FramesOfSeveralTracksChangeInOneUndoStep) {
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
TEST(FrameCommands, OnEachTrackRunsATrackCommandOnEveryTrack) {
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
