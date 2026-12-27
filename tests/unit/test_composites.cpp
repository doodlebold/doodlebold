#include "ThreadCheck.h"
#include "CompositeTestSupport.h"

#include "core/document/LayerOps.h"
#include "core/document/TransformSession.h"
#include "core/selection/SelectionOps.h"
#include "core/transform/Resample.h"

#include <QRandomGenerator>
#include <QUndoStack>

#include <gtest/gtest.h>

#include <functional>
#include <limits>
#include <set>

// Composites and their blocks (core/animation/Composites.h): what making, playing, opening and breaking one apart leave on the
// canvas. The picture at every beat is compared wherever a command must not change it.

using namespace doodlebold;
using namespace doodlebold::testing;
using animation_ops::FrameCell;

namespace {

const AnimationTrack& trackAt(const Document& doc, int track) {
    return doc.animation().tracks[std::size_t(track)];
}

const AnimationFrame& frameAt(const Document& doc, int track, int frame) {
    return trackAt(doc, track).frames[std::size_t(frame)];
}

std::vector<int> holdsOf(const AnimationTrack& t) {
    std::vector<int> out;
    for (const AnimationFrame& f : t.frames)
        out.push_back(f.hold);
    return out;
}

template <typename T> void expectRefused(const EditResult<T>& r, EditError why, const char* what) {
    ASSERT_FALSE(r.ok()) << what;
    EXPECT_EQ(r.error(), why) << what << ": " << qPrintable(describe(r.error()));
}

}

TEST(Composites, MakingKeepsThePicture) {
    Document doc(kCompositeCanvas, Qt::white);
    drawFrames(doc, 6, 1);
    ASSERT_TRUE(doc.setFramesHold({2}, 3).ok());
    const std::vector<QImage> before = pictures(doc.state());
    const auto made = doc.makeComposite(cellsOf(0, {1, 2, 3}));
    ASSERT_TRUE(made.ok());
    expectWhole(doc.state());
    expectSamePictures(before, pictures(doc.state()), "one track");
    EXPECT_EQ(holdsOf(trackAt(doc, 0)), (std::vector<int>{1, 5, 1, 1}));
    EXPECT_EQ(frameAt(doc, 0, 1).composite, made.value());
    EXPECT_EQ(doc.beat(), 1) << "the playhead goes to the block";
    ASSERT_TRUE(doc.undo().ok());
    EXPECT_TRUE(doc.animation().composites.empty());
    expectSamePictures(before, pictures(doc.state()), "undone");
}

TEST(Composites, SeveralTracksBecomeOneBlock) {
    const FirstLabels first;
    Document doc(kCompositeCanvas, Qt::white);
    drawTwoTracks(doc);
    const std::vector<QImage> before = pictures(doc.state());
    // Both tracks' frames from beat 1 and beat 2: the upper's start is kept inside.
    std::vector<FrameCell> cells = cellsOf(0, {1, 2, 3});
    cells.push_back({1, 1});
    const auto made = doc.makeComposite(cells, QStringLiteral("  Walk "));
    ASSERT_TRUE(made.ok());
    expectWhole(doc.state());
    const CompositeHandle c = doc.animation().composite(made.value());
    EXPECT_EQ(c->name, QStringLiteral("Walk"));
    EXPECT_EQ(c->label, 1);
    ASSERT_EQ(c->tracks.size(), 2u);
    EXPECT_EQ(holdsOf(c->tracks[0]), (std::vector<int>{2, 1, 3}));
    EXPECT_EQ(holdsOf(c->tracks[1]), (std::vector<int>{1, 2})) << "an empty frame first";
    EXPECT_EQ(holdsOf(trackAt(doc, 0)), (std::vector<int>{1, 6, 1, 1}));
    EXPECT_EQ(holdsOf(trackAt(doc, 1)), (std::vector<int>{2, 2, 3})) << "an empty frame where frames follow";
    EXPECT_FALSE(animation_ops::frameHasDrawing(doc.state(), 1, 1));
    expectSamePictures(before, pictures(doc.state()), "two tracks");
}

TEST(Composites, ATrackLeftEmptyGoes) {
    Document doc(kCompositeCanvas, Qt::white);
    drawTwoTracks(doc);
    std::vector<FrameCell> cells = cellsOf(0, {0, 1});
    for (const FrameCell& c : cellsOf(1, {0, 1, 2}))
        cells.push_back(c);
    ASSERT_TRUE(doc.makeComposite(cells).ok());
    expectWhole(doc.state());
    ASSERT_EQ(doc.animation().trackCount(), 1);
    EXPECT_EQ(holdsOf(trackAt(doc, 0)), (std::vector<int>{7, 1, 3, 1, 1})) << "the block lasts as long as its longest track";
}

TEST(Composites, GapsCloseUp) {
    Document doc(kCompositeCanvas, Qt::white);
    drawFrames(doc, 6, 1);
    const std::vector<QImage> before = pictures(doc.state());
    ASSERT_TRUE(doc.makeComposite(cellsOf(0, {1, 3, 5})).ok());
    expectWhole(doc.state());
    const std::vector<QImage> after = pictures(doc.state());
    ASSERT_EQ(after.size(), 6u);
    const int order[] = {0, 1, 3, 5, 2, 4};  // the frames not selected follow the block
    for (int beat = 0; beat < 6; ++beat)
        EXPECT_EQ(after[std::size_t(beat)], before[std::size_t(order[beat])]) << beat;
}

TEST(Composites, HiddenTracksComeInHidden) {
    Document doc(kCompositeCanvas, Qt::white);
    drawTwoTracks(doc);
    ASSERT_TRUE(doc.setTrackHidden(0, true).ok());
    const std::vector<QImage> before = pictures(doc.state());
    std::vector<FrameCell> cells = cellsOf(0, {0, 1});
    cells.push_back({1, 0});
    const auto made = doc.makeComposite(cells);
    ASSERT_TRUE(made.ok());
    expectWhole(doc.state());
    EXPECT_FALSE(frameAt(doc, 0, 0).isBlock());
    EXPECT_TRUE(frameAt(doc, 1, 0).isBlock()) << "on the lowest shown track";
    const CompositeHandle c = doc.animation().composite(made.value());
    EXPECT_TRUE(c->tracks[0].hidden);
    EXPECT_FALSE(c->tracks[1].hidden);
    const std::vector<QImage> after = pictures(doc.state());
    EXPECT_EQ(after[0], before[0]);
    EXPECT_EQ(after[1], before[1]);
}

TEST(Composites, OnlyHiddenTracksStillShowInside) {
    Document doc(kCompositeCanvas, Qt::white);
    drawTwoTracks(doc);
    ASSERT_TRUE(doc.setTrackHidden(0, true).ok());
    const auto made = doc.makeComposite(cellsOf(0, {0, 1}));
    ASSERT_TRUE(made.ok());
    expectWhole(doc.state());
    EXPECT_TRUE(trackAt(doc, 0).hidden);
    EXPECT_FALSE(doc.animation().composite(made.value())->tracks[0].hidden);
}

TEST(Composites, AFadeIsKeptOnce) {
    for (const bool alone : {true, false}) {
        Document doc(kCompositeCanvas, Qt::white);
        drawFrames(doc, 4, 1);
        ASSERT_TRUE(doc.setTrackOpacity(0, 40).ok());
        const std::vector<QImage> before = pictures(doc.state());
        const auto made = doc.makeComposite(cellsOf(0, alone ? std::vector{0, 1, 2, 3} : std::vector{1, 2}));
        ASSERT_TRUE(made.ok());
        EXPECT_EQ(trackAt(doc, 0).opacity, alone ? 100 : 40);
        EXPECT_EQ(doc.animation().composite(made.value())->tracks[0].opacity, alone ? 40 : 100);
        expectSamePictures(before, pictures(doc.state()), alone ? "alone on its track" : "with other frames");
    }
}

TEST(Composites, HoldAlwaysEndsWithTheComposite) {
    Document doc(kCompositeCanvas, Qt::white);
    drawTwoTracks(doc);
    ASSERT_TRUE(doc.goToCell(0, 5).ok());
    ASSERT_TRUE(doc.setHoldAlways(5, true).ok());
    std::vector<FrameCell> cells = cellsOf(0, {5});
    cells.push_back({1, 2});
    const std::vector<QImage> before = pictures(doc.state());
    const auto made = doc.makeComposite(cells);
    ASSERT_TRUE(made.ok());
    const CompositeHandle c = doc.animation().composite(made.value());
    EXPECT_TRUE(c->tracks[0].frames.back().holdAlways);
    EXPECT_GE(c->beats(), 1);
    expectWhole(doc.state());

    Document only(kCompositeCanvas, Qt::white);
    drawTwoTracks(only);
    (void)only.goToCell(1, 2);
    ASSERT_TRUE(only.setHoldAlways(2, true).ok());
    const int shown = trackAt(only, 1).holdOf(2);
    ASSERT_GT(shown, 1);
    const auto plain = only.makeComposite(cellsOf(1, {2}));
    ASSERT_TRUE(plain.ok());
    const AnimationFrame& inside = only.animation().composite(plain.value())->tracks[0].frames[0];
    EXPECT_FALSE(inside.holdAlways);
    EXPECT_EQ(inside.hold, shown) << "a plain hold of the length shown";
}

TEST(Composites, LockedTracksRefuse) {
    Document doc(kCompositeCanvas, Qt::white);
    drawTwoTracks(doc);
    ASSERT_TRUE(doc.setTrackLocked(1, true).ok());
    std::vector<FrameCell> cells = cellsOf(0, {0});
    cells.push_back({1, 0});
    expectRefused(doc.makeComposite(cells), EditError::TrackLocked, "make");
    const auto made = doc.makeComposite(cellsOf(0, {0, 1}));
    ASSERT_TRUE(made.ok());
    expectRefused(doc.placeComposite(made.value(), 1, 0), EditError::TrackLocked, "place");
    ASSERT_TRUE(doc.setTrackLocked(0, true).ok());
    expectRefused(doc.repeatComposite(0, 0, 3), EditError::TrackLocked, "repeat");
    expectRefused(doc.breakApart(0, 0), EditError::TrackLocked, "break apart");
}

// The plus icon's: in the list alone, and one step to undo; from a still picture, on a timeline and with another one open.
TEST(Composites, ANewOneIsBlank) {
    Document doc(kCompositeCanvas, Qt::white);
    stroke(doc, 1);
    const std::vector<QImage> before = pictures(doc.state());
    const int steps = doc.undoStack()->count();
    const auto made = doc.newComposite();
    ASSERT_TRUE(made.ok());
    EXPECT_EQ(doc.undoStack()->count(), steps + 1);
    const CompositeHandle c = doc.animation().composite(made.value());
    ASSERT_TRUE(c);
    EXPECT_EQ(c->name, QStringLiteral("Composite 1"));
    ASSERT_EQ(c->tracks.size(), 1u);
    EXPECT_EQ(holdsOf(c->tracks[0]), std::vector<int>{1});
    EXPECT_EQ(animation_ops::blocksOf(doc.animation(), made.value()), 0);
    expectSamePictures(before, pictures(doc.state()), "the canvas");
    expectWhole(doc.state());
    ASSERT_TRUE(doc.undo().ok());
    EXPECT_TRUE(doc.animation().composites.empty());
    ASSERT_TRUE(doc.redo().ok());

    ASSERT_TRUE(doc.openComposite(made.value()).ok());
    EXPECT_FALSE(animation_ops::frameHasDrawing(doc.state(), 0, 0));
    stroke(doc, 2);
    const auto another = doc.newComposite();
    ASSERT_TRUE(another.ok());
    EXPECT_EQ(doc.openCompositeId(), made.value()) << "the open one stays open";
    expectWhole(doc.state());
    ASSERT_TRUE(doc.closeComposite().ok());
    ASSERT_TRUE(doc.placeComposite(another.value(), 0, 1).ok());
    EXPECT_EQ(holdsOf(trackAt(doc, 0)), (std::vector<int>{1, 1}));
    expectWhole(doc.state());
}

std::vector<int> labelsOf(const Document& doc) {
    std::vector<int> labels;
    for (const CompositeHandle& c : doc.animation().composites)
        labels.push_back(c->label);
    return labels;
}

// Seven different ones however they are picked, then each once more, and never Peach; made, blank, duplicated and pasted alike.
TEST(Composites, NewLabelsAreUnusedOnes) {
    const std::vector<int> once{1, 2, 3, 4, 5, 6, 7};
    for (int round = 0; round < 20; ++round) {
        Document doc(kCompositeCanvas, Qt::white);
        drawFrames(doc, 3, 1);
        const auto made = doc.makeComposite(cellsOf(0, {0}));
        ASSERT_TRUE(made.ok());
        ASSERT_TRUE(doc.newComposite().ok());
        ASSERT_TRUE(doc.duplicateComposites({made.value()}).ok());
        ASSERT_TRUE(doc.pasteComposites(doc.copyComposites({made.value(), made.value() + 1})).ok());
        ASSERT_TRUE(doc.newComposite().ok());
        ASSERT_TRUE(doc.newComposite().ok());
        std::vector<int> labels = labelsOf(doc);
        std::ranges::sort(labels);
        ASSERT_EQ(labels, once);
        for (int i = 0; i < 7; ++i)
            ASSERT_TRUE(doc.newComposite().ok());
        labels = labelsOf(doc);
        std::sort(labels.begin() + 7, labels.end());
        ASSERT_EQ(std::vector<int>(labels.begin() + 7, labels.end()), once);
    }
}

TEST(Composites, NewLabelsAreRandom) {
    std::set<int> firsts;
    for (int i = 0; i < 200; ++i) {
        Document doc(QSize(8, 8), Qt::white);
        firsts.insert(doc.animation().composite(doc.newComposite().value())->label);
    }
    EXPECT_EQ(firsts, (std::set<int>{1, 2, 3, 4, 5, 6, 7}));
}

// A colour of its own takes none of the seven, and a copy of it gets one of them.
TEST(Composites, CustomColoursTakeNoLabel) {
    const FirstLabels first;
    Document doc(kCompositeCanvas, Qt::white), other(kCompositeCanvas, Qt::white);
    drawFrames(doc, 3, 1);
    const int one = doc.makeComposite(cellsOf(0, {0, 1})).value();
    ASSERT_TRUE(doc.colourComposites({one}, qRgb(1, 2, 3)).ok());
    const int two = doc.newComposite().value();
    EXPECT_EQ(doc.animation().composite(two)->label, 1);
    const int copy = doc.duplicateComposites({one}).value().front();
    EXPECT_EQ(doc.animation().composite(copy)->label, 2);
    EXPECT_FALSE(doc.animation().composite(copy)->colour);
    ASSERT_TRUE(other.newComposite().ok());
    const int pasted = other.pasteComposites(doc.copyComposites({one})).value().front();
    EXPECT_EQ(other.animation().composite(pasted)->label, 2);
    EXPECT_FALSE(other.animation().composite(pasted)->colour);
    ASSERT_TRUE(other.pasteFrames(doc.copyFrames({0}), 0).ok());  // with a block
    EXPECT_EQ(other.animation().composites.back()->label, 3);
    EXPECT_FALSE(other.animation().composites.back()->colour);
    ASSERT_TRUE(doc.pasteFrames(doc.copyFrames({0}), 0).ok());
    EXPECT_TRUE(doc.animation().composite(one)->colour) << "a block of its own canvas's plays the same one";
}

// A track's own colour: over any label or none, one step each; its copy has it, a composite made of it, and the track broken out.
TEST(Composites, ATracksColourGoesWithIt) {
    const FirstLabels first;
    constexpr QRgb kDark = qRgb(75, 31, 111), kLight = qRgb(250, 250, 240);
    Document doc(kCompositeCanvas, Qt::white);
    drawTwoTracks(doc);
    const std::vector<QImage> before = pictures(doc.state());
    ASSERT_TRUE(doc.setTrackLabel(0, 8).ok()) << "Peach, as a file from before may have it";
    ASSERT_TRUE(doc.setTrackColour(0, qRgba(75, 31, 111, 40)).ok());
    EXPECT_EQ(trackAt(doc, 0).colour, kDark) << "opaque";
    EXPECT_EQ(trackAt(doc, 0).label, 8) << "for a build that doesn't know the colour";
    EXPECT_EQ(doc.undoStack()->undoText(), QStringLiteral("Track Colour"));
    expectRefused(doc.setTrackColour(0, kDark), EditError::NoChange, "the same again");
    expectRefused(doc.setTrackColour(9, kDark), EditError::NoSuchTrack, "none");
    ASSERT_TRUE(doc.setTrackLabel(0, 8).ok()) << "the label it has, in place of the colour";
    EXPECT_FALSE(trackAt(doc, 0).colour);
    ASSERT_TRUE(doc.undo().ok());
    EXPECT_EQ(trackAt(doc, 0).colour, kDark);
    ASSERT_TRUE(doc.setTrackColour(1, kLight).ok());
    EXPECT_EQ(trackAt(doc, 1).label, 0);
    expectSamePictures(before, pictures(doc.state()), "coloured");

    ASSERT_TRUE(doc.duplicateTrack(0).ok());
    EXPECT_EQ(trackAt(doc, 1).colour, kDark);
    EXPECT_EQ(trackAt(doc, 1).label, 8);
    ASSERT_TRUE(doc.undo().ok());

    std::vector<FrameCell> cells = cellsOf(0, {0, 1});
    cells.push_back({1, 0});
    const auto made = doc.makeComposite(cells);
    ASSERT_TRUE(made.ok());
    const CompositeHandle c = doc.animation().composite(made.value());
    ASSERT_EQ(c->tracks.size(), 2u);
    EXPECT_EQ(c->tracks[0].colour, kDark);
    EXPECT_EQ(c->tracks[1].colour, kLight);
    ASSERT_TRUE(doc.openComposite(made.value()).ok());
    ASSERT_TRUE(doc.setTrackColour(1, kDark).ok());
    ASSERT_TRUE(doc.closeComposite().ok());
    EXPECT_EQ(trackAt(doc, 1).colour, kLight) << "the canvas's own track";
    ASSERT_TRUE(doc.breakApart(0, 0).ok());
    EXPECT_EQ(trackAt(doc, 0).colour, kDark);
    EXPECT_EQ(trackAt(doc, 1).colour, kDark) << "the inner one, as it was coloured inside";
    expectWhole(doc.state());
}

// One undo step each, for one or several, also on the open one, which keeps it as it closes. No picture changes.
TEST(Composites, ColoursAreSetAndUndone) {
    const FirstLabels first;
    Document doc(kCompositeCanvas, Qt::white);
    const int walk = drawWithComposite(doc), blank = doc.newComposite().value();
    const std::vector<QImage> before = pictures(doc.state());
    const auto of = [&doc](int id) { return *doc.animation().composite(id); };
    ASSERT_TRUE(doc.openComposite(walk).ok());
    ASSERT_TRUE(doc.colourComposites({walk, blank}, qRgba(75, 31, 111, 40)).ok());
    for (const int id : {walk, blank})
        EXPECT_EQ(of(id).colour, qRgb(75, 31, 111)) << "opaque";
    EXPECT_EQ(of(blank).label, 2) << "for a build that doesn't know the colour";
    expectRefused(doc.colourComposites({walk, blank}, qRgb(75, 31, 111)), EditError::NoChange, "the same again");
    ASSERT_TRUE(doc.closeComposite().ok());
    EXPECT_EQ(of(walk).colour, qRgb(75, 31, 111));
    ASSERT_TRUE(doc.labelComposites({walk, blank}, 5).ok());
    EXPECT_EQ(of(walk).label, 5);
    EXPECT_FALSE(of(walk).colour);
    expectRefused(doc.labelComposites({walk}, 5), EditError::NoChange, "the same label");
    expectRefused(doc.labelComposites({99}, 5), EditError::NoSuchComposite, "none");
    expectWhole(doc.state());
    expectSamePictures(before, pictures(doc.state()), "coloured");
    ASSERT_TRUE(doc.undo().ok());
    EXPECT_EQ(of(blank).colour, qRgb(75, 31, 111));
    EXPECT_EQ(of(blank).label, 2);
    ASSERT_TRUE(doc.undo().ok());
    EXPECT_FALSE(of(walk).colour);
    EXPECT_FALSE(of(blank).colour);
    ASSERT_TRUE(doc.redo().ok());
    ASSERT_TRUE(doc.redo().ok());
    EXPECT_EQ(of(walk).label, 5);
}

// ---- Playing ----

TEST(Composites, ABlockStartsOverAndIsCut) {
    Document doc(kCompositeCanvas, Qt::white);
    drawFrames(doc, 4, 1);
    const std::vector<QImage> before = pictures(doc.state());
    ASSERT_TRUE(doc.makeComposite(cellsOf(0, {1, 2})).ok());
    ASSERT_TRUE(doc.setFramesHold({1}, 5).ok());
    const std::vector<QImage> after = pictures(doc.state());
    ASSERT_EQ(after.size(), 7u);
    const int shows[] = {0, 1, 2, 1, 2, 1, 3};
    for (int beat = 0; beat < 7; ++beat)
        EXPECT_EQ(after[std::size_t(beat)], before[std::size_t(shows[beat])]) << beat;
    // The same from the copies in the stack, the playhead walked over the block and back.
    for (const int beat : {0, 1, 2, 3, 4, 5, 6, 3, 1, 4, 0}) {
        (void)doc.goToBeat(beat);
        expectWhole(doc.state());
        EXPECT_EQ(animation_ops::exportedBeat(doc.state(), beat), after[std::size_t(beat)]) << beat;  // from the stack
    }
}

TEST(Composites, TwoTracksPlayOneAtOnce) {
    Document doc(kCompositeCanvas, Qt::white);
    drawFrames(doc, 3, 1);
    const auto made = doc.makeComposite(cellsOf(0, {0, 1, 2}));
    ASSERT_TRUE(made.ok());
    ASSERT_TRUE(doc.placeComposite(made.value(), -1, 0).ok());
    ASSERT_EQ(doc.animation().trackCount(), 2);
    const std::uint32_t next = doc.layers().nextIdValue();
    for (const int beat : {2, 1, 0, 2}) {
        (void)doc.goToBeat(beat);
        expectWhole(doc.state());  // the copies' ids differ
        EXPECT_EQ(doc.layers().root().children.size(), 2u);
    }
    EXPECT_EQ(doc.layers().nextIdValue(), next) << "looking uses up no layer ids";
}

TEST(Composites, HoldAlwaysRepeatsToTheEnd) {
    Document doc(kCompositeCanvas, Qt::white);
    drawFrames(doc, 2, 1);
    ASSERT_TRUE(doc.makeComposite(cellsOf(0, {0, 1})).ok());
    ASSERT_TRUE(doc.setHoldAlways(0, true).ok());
    ASSERT_TRUE(doc.addTrack().ok());
    ASSERT_TRUE(doc.setFramesHold({0}, 9).ok());
    EXPECT_EQ(trackAt(doc, 0).holdOf(0), 9);
    expectWhole(doc.state());
    ASSERT_TRUE(doc.goToCell(0, 0).ok());
    ASSERT_TRUE(doc.repeatComposite(0, 0, 3).ok());
    EXPECT_EQ(trackAt(doc, 0).holdOf(0), 6);
    EXPECT_FALSE(frameAt(doc, 0, 0).holdAlways);
}

TEST(Composites, RepeatStopsAtTheLimit) {
    Document doc(kCompositeCanvas, Qt::white);
    drawFrames(doc, 2, 1);
    ASSERT_TRUE(doc.makeComposite(cellsOf(0, {0, 1})).ok());
    ASSERT_TRUE(doc.repeatComposite(0, 0, AnimationFrame::kMaxBlockBeats / 2).ok());
    EXPECT_EQ(trackAt(doc, 0).holdOf(0), AnimationFrame::kMaxBlockBeats);
    expectRefused(doc.repeatComposite(0, 0, AnimationFrame::kMaxBlockBeats / 2 + 1), EditError::MoreThanAFileHolds, "past the limit");
    expectRefused(doc.repeatComposite(0, 0, std::numeric_limits<int>::max()), EditError::MoreThanAFileHolds, "far past it");
    ASSERT_TRUE(doc.setFramesHold({0}, 2).ok());
    ASSERT_TRUE(doc.setFramesHold({0}, std::numeric_limits<int>::max()).ok());
    EXPECT_EQ(trackAt(doc, 0).holdOf(0), AnimationFrame::kMaxBlockBeats) << "a hold is kept within it";
}

// ---- What a block refuses ----

TEST(Composites, ABlocksPictureCannotChange) {
    Document doc(kCompositeCanvas, Qt::white);
    drawWithComposite(doc);
    ASSERT_TRUE(doc.goToBeat(3).ok());  // where every track of the composite has a drawing
    const LayerId id = doc.currentLayerId();
    ASSERT_GE(id.value(), animation_ops::kFirstCopyId);
    const std::vector<QImage> before = pictures(doc.state());
    const int steps = doc.undoStack()->count();
    expectRefused(doc.paintTarget(id), EditError::InComposite, "painting");
    expectRefused(doc.maskPaintTarget(id), EditError::InComposite, "painting a mask");
    expectRefused(doc.addLayer(), EditError::InComposite, "a new layer");
    expectRefused(doc.addFolder(), EditError::InComposite, "a new folder");
    expectRefused(doc.addFolderHolding(doc.frameLayers()), EditError::InComposite, "a folder of its layers");
    expectRefused(doc.duplicateLayer(id), EditError::InComposite, "a duplicate");
    expectRefused(doc.fillLayer(id, Qt::red), EditError::InComposite, "a fill");
    expectRefused(doc.clearLayer(id), EditError::InComposite, "clearing");
    expectRefused(doc.addLayerMask(id), EditError::InComposite, "a mask");
    LayerProps props = doc.layers().find(id)->props;
    props.opacity = 10;
    expectRefused(doc.setLayerProps(id, props), EditError::InComposite, "settings");
    expectRefused(doc.moveLayersExactly({id}, QPoint(3, 3)), EditError::InComposite, "a move");
    TiledImage picture(doc.size());
    picture.fill(Qt::green);
    expectRefused(doc.addImageLayer(picture, QStringLiteral("Picture")), EditError::InComposite, "a picture");
    EXPECT_EQ(doc.undoStack()->count(), steps) << "no step for what was refused";
    expectWhole(doc.state());
    expectSamePictures(before, pictures(doc.state()), "after the refusals");
    EXPECT_TRUE(doc.copy(id).ok()) << "copying from it works";
}

// Refused at the start, before anything floats: what it moved could only be thrown away at the end.
TEST(Composites, AMoveOnABlockIsRefused) {
    Document doc(kCompositeCanvas, Qt::white);
    drawFrames(doc, 3, 1);
    ASSERT_TRUE(doc.makeComposite(cellsOf(0, {0, 1, 2})).ok());
    const QImage before = doc.projection().copy();
    const LayerId id = doc.currentLayerId();
    expectRefused(TransformSession::beginMove(doc, id, MarqueeOptions{}), EditError::InComposite, "Move");
    expectRefused(TransformSession::beginTransform(doc, id, TransformMode::Freeform, MarqueeOptions{}), EditError::InComposite,
                  "Transform");
    expectRefused(TransformSession::beginMoveLayers(doc, {id}, MarqueeOptions{}), EditError::InComposite, "Move layers");
    EXPECT_EQ(doc.projection(), before);
}

// Every command that adds a layer, with a hidden track chosen: one of an open composite's, or one of the timeline's on a block.
TEST(Composites, HiddenTrackTakesNoNewLayer) {
    ClipboardImage picture, copied;
    picture.image = QImage(4, 4, QImage::Format_RGBA8888_Premultiplied);
    picture.image.fill(Qt::red);
    copied.layers.push_back(LayerStack(kCompositeCanvas).makeRaster(QStringLiteral("copied")));
    copied.canvas = kCompositeCanvas;
    const auto refused = [](const auto& r, const char* what) { expectRefused(r, EditError::TrackHidden, what); };
    const auto refusesAll = [&](Document& doc) {
        ASSERT_TRUE(doc.animation().track()->hidden);
        const DocumentState was = doc.state();
        const int steps = doc.undoStack()->count();
        refused(doc.addLayer(), "New Layer");
        refused(doc.addFolder(), "New Layer Folder");
        refused(doc.addTextLayer({}), "New Text Layer");
        refused(doc.flattenImage(), "Flatten Image");
        refused(doc.paste(picture), "Paste");
        refused(doc.pasteLayers(copied), "Paste copied layers");
        refused(doc.addImageLayer(TiledImage(doc.size()), {}), "Import Layer");
        EXPECT_EQ(doc.undoStack()->count(), steps);
        EXPECT_EQ(doc.beat(), was.animation.beat);
        expectWhole(doc.state());
        expectSamePictures(pictures(was), pictures(doc.state()), "after the refusals");
        doodlebold::testing::expectSavesSafely(doc.content());
    };
    Document doc(kCompositeCanvas, Qt::white);
    const int id = drawWithComposite(doc);
    ASSERT_TRUE(doc.openComposite(id).ok());
    ASSERT_TRUE(doc.setTrackHidden(1, true).ok());
    ASSERT_TRUE(doc.goToCell(1, 0).ok());
    refusesAll(doc);
    ASSERT_TRUE(doc.goToBeat(doc.animation().totalBeats() + 1).ok());  // where no track of it has a frame
    refusesAll(doc);
    ASSERT_TRUE(doc.setTrackHidden(1, false).ok());
    ASSERT_TRUE(doc.goToCell(1, 0).ok());
    EXPECT_TRUE(doc.addLayer().ok()) << "shown again, it takes one";
    ASSERT_TRUE(doc.closeComposite().ok());

    ASSERT_TRUE(doc.setTrackHidden(0, true).ok());
    ASSERT_TRUE(doc.goToCell(0, 1).ok());
    ASSERT_TRUE(doc.animation().track()->frames[1].isBlock());
    refusesAll(doc);
}

TEST(Composites, AnEmptyBeatRefusesPainting) {
    Document doc(kCompositeCanvas, Qt::white);
    drawTwoTracks(doc);
    // The composite's only frame at its first beat is hidden with its track: the block shows nothing there.
    ASSERT_TRUE(doc.setTrackHidden(0, true).ok());
    std::vector<FrameCell> cells = cellsOf(0, {0});
    cells.push_back({1, 1});
    ASSERT_TRUE(doc.makeComposite(cells).ok());
    ASSERT_TRUE(doc.setTrackHidden(0, false).ok());
    (void)doc.goToCell(1, 1);
    ASSERT_TRUE(trackAt(doc, 1).onBlock());
    ASSERT_FALSE(trackAt(doc, 1).layers.empty());
    expectRefused(doc.paintTarget(doc.currentLayerId()), EditError::InComposite, "on what it shows");
    for (const LayerNode& n : doc.layers().root().children)
        expectRefused(doc.paintTarget(n.props.id), EditError::InComposite, "with the block's track current");
}

TEST(Composites, FrameEditsPassBlocksBy) {
    Document doc(kCompositeCanvas, Qt::white);
    drawFrames(doc, 4, 1);
    const auto made = doc.makeComposite(cellsOf(0, {1, 2}));
    ASSERT_TRUE(made.ok());
    const CompositeHandle before = doc.animation().composite(made.value());
    expectRefused(doc.clearFrames({1}), EditError::InComposite, "clear frame");
    expectRefused(doc.clearFramesToOneLayer({{0, 1}}), EditError::InComposite, "clear frames");
    ASSERT_TRUE(doc.clearFrames({0, 1, 2}).ok());
    EXPECT_FALSE(animation_ops::frameHasDrawing(doc.state(), 0, 0));
    EXPECT_TRUE(animation_ops::frameHasDrawing(doc.state(), 0, 1));
    EXPECT_FALSE(animation_ops::frameHasDrawing(doc.state(), 0, 2));
    EXPECT_EQ(doc.animation().composite(made.value()), before);
    EXPECT_TRUE(animation_ops::framesWithout(doc.state(), {{0, 1}}, QStringLiteral("no such layer")).empty());
    ASSERT_TRUE(doc.clearTrack(0).ok());
    EXPECT_EQ(trackAt(doc, 0).frameCount(), 1);
    EXPECT_FALSE(frameAt(doc, 0, 0).isBlock());
    EXPECT_EQ(doc.animation().composites.size(), 1u) << "the composite stays";
    expectWhole(doc.state());
}

TEST(Composites, FrameCommandsTakeBlocksWhole) {
    Document doc(kCompositeCanvas, Qt::white);
    drawFrames(doc, 4, 1);
    const auto made = doc.makeComposite(cellsOf(0, {1, 2}));
    ASSERT_TRUE(made.ok());
    const int layers = animation_ops::layersAndFolders(doc.state());
    ASSERT_TRUE(doc.duplicateFrames({1}).ok());
    EXPECT_EQ(frameAt(doc, 0, 2).composite, made.value());
    EXPECT_NE(frameAt(doc, 0, 2).id, frameAt(doc, 0, 1).id);
    ASSERT_TRUE(doc.repeatFrames(cellsOf(0, {1, 2}), 3).ok());
    EXPECT_EQ(animation_ops::blocksOf(doc.animation(), made.value()), 6);
    ASSERT_TRUE(doc.pasteFrames(doc.copyFrames({1}), 0).ok());
    EXPECT_EQ(frameAt(doc, 0, 1).composite, made.value());
    EXPECT_EQ(animation_ops::layersAndFolders(doc.state()), layers) << "a composite's layers count once";
    ASSERT_TRUE(doc.newFrame().ok());
    EXPECT_FALSE(frameAt(doc, 0, 2).isBlock()) << "after the whole block";
    ASSERT_TRUE(doc.moveFrames({1}, 0).ok());
    EXPECT_TRUE(frameAt(doc, 0, 0).isBlock());
    ASSERT_TRUE(doc.duplicateTrack(0).ok());
    EXPECT_EQ(animation_ops::blocksOf(doc.animation(), made.value()), 14);
    ASSERT_TRUE(doc.moveFramesToTrack({{1, {0}, 0}}, 0, 0).ok());
    ASSERT_TRUE(doc.changeHold({0}, 3).ok());
    EXPECT_EQ(trackAt(doc, 0).holdOf(0), 5);
    expectWhole(doc.state());
    ASSERT_TRUE(doc.deleteTrack(1).ok());
    while (doc.undoStack()->index() > 0)
        ASSERT_TRUE(doc.undo().ok());
    while (doc.undoStack()->canRedo()) {
        ASSERT_TRUE(doc.redo().ok());
        expectWhole(doc.state());
    }
}

// ---- Inside one ----

TEST(Composites, AnEditInsideShowsInEveryUse) {
    Document doc(kCompositeCanvas, Qt::white);
    const int id = drawWithComposite(doc);
    ASSERT_TRUE(doc.placeComposite(id, 1, 3).ok());
    const int beats = doc.animation().totalBeats();
    const int steps = doc.undoStack()->count();
    ASSERT_TRUE(doc.openComposite(id, 3).ok());
    expectWhole(doc.state());
    EXPECT_EQ(doc.openCompositeId(), id);
    EXPECT_EQ(doc.beat(), 3);
    EXPECT_EQ(doc.animation().totalBeats(), 6);
    EXPECT_EQ(doc.undoStack()->count(), steps) << "opening is no undo step";
    const QImage was = animation_ops::exportedBeat(doc.state(), 3);
    stroke(doc, 777);
    const QImage now = animation_ops::exportedBeat(doc.state(), 3);
    ASSERT_NE(was, now);
    ASSERT_TRUE(doc.closeComposite().ok());
    expectWhole(doc.state());
    EXPECT_EQ(doc.openCompositeId(), 0);
    EXPECT_EQ(doc.animation().totalBeats(), beats);
    int shown = 0;
    for (const auto& [track, frame] : {std::pair(0, 1), std::pair(1, 3)})
        for (int beat = trackAt(doc, track).startBeat(frame); beat < trackAt(doc, track).startBeat(frame) + frameAt(doc, track, frame).hold;
             ++beat)
            if (animation_ops::compositeBeat(doc.animation(), trackAt(doc, track), beat) == 3) {
                const std::vector<LayerNode> layers = animation_ops::blockLayers(doc.animation(), trackAt(doc, track), beat);
                DocumentState alone;
                alone.layers = LayerStack(doc.size());
                alone.layers.root().children = layers;
                alone.background = doc.state().background;
                EXPECT_EQ(animation_ops::exportedBeat(alone, 0), now) << "track " << track << ", beat " << beat;
                ++shown;
            }
    EXPECT_EQ(shown, 3) << "twice where it plays two and a half times, once where once";
}

TEST(Composites, WholeRepeatsFollowTheLength) {
    Document doc(kCompositeCanvas, Qt::white);
    drawFrames(doc, 3, 1);
    const auto made = doc.makeComposite(cellsOf(0, {0, 1}));
    ASSERT_TRUE(made.ok());
    ASSERT_TRUE(doc.repeatComposite(0, 0, 3).ok());  // whole
    ASSERT_TRUE(doc.placeComposite(made.value(), 0, 2).ok());
    ASSERT_TRUE(doc.setFramesHold({2}, 5).ok());  // part-way
    ASSERT_TRUE(doc.goToCell(0, 1).ok());
    const int frame = frameAt(doc, 0, 1).id;
    ASSERT_TRUE(doc.openComposite(made.value()).ok());
    ASSERT_TRUE(doc.newFrame().ok());
    ASSERT_TRUE(doc.newFrame().ok());
    ASSERT_TRUE(doc.closeComposite().ok());
    EXPECT_EQ(holdsOf(trackAt(doc, 0)), (std::vector<int>{12, 1, 5}));
    EXPECT_EQ(doc.animation().frameId(doc.animation().currentFrame()), frame) << "the playhead stays on its frame";
    EXPECT_EQ(doc.beat(), 12);
    ASSERT_TRUE(doc.undo().ok());
    EXPECT_EQ(doc.openCompositeId(), made.value()) << "back where the edit was made";
    ASSERT_TRUE(doc.undo().ok());
    ASSERT_TRUE(doc.closeComposite().ok());
    EXPECT_EQ(holdsOf(trackAt(doc, 0)), (std::vector<int>{6, 1, 5}));
    ASSERT_TRUE(doc.redo().ok());
    ASSERT_TRUE(doc.closeComposite().ok());
    EXPECT_EQ(holdsOf(trackAt(doc, 0)), (std::vector<int>{9, 1, 5}));
    expectWhole(doc.state());
}

TEST(Composites, HoldAlwaysFollowsTheLength) {
    Document doc(kCompositeCanvas, Qt::white);
    drawFrames(doc, 2, 1);
    ASSERT_TRUE(doc.setHoldAlways(1, true).ok());
    ASSERT_TRUE(doc.addTrack().ok());
    drawFrames(doc, 2, 20);
    const auto made = doc.makeComposite(cellsOf(1, {0, 1}));
    ASSERT_TRUE(made.ok());
    ASSERT_TRUE(doc.openComposite(made.value()).ok());
    ASSERT_TRUE(doc.addFrames(5).ok());
    ASSERT_TRUE(doc.closeComposite().ok());
    EXPECT_EQ(trackAt(doc, 1).holdOf(0), 7);
    EXPECT_EQ(trackAt(doc, 0).holdOf(1), 6) << "held to the longer timeline's end";
    ASSERT_TRUE(doc.goToBeat(6).ok());
    expectWhole(doc.state());
}

TEST(Composites, UndoGoesWhereTheStrokeWas) {
    Document doc(kCompositeCanvas, Qt::white);
    const int id = drawWithComposite(doc);
    ASSERT_TRUE(doc.goToCell(0, 2).ok());
    stroke(doc, 500);  // on the timeline
    const std::vector<QImage> timeline = pictures(doc.state());
    ASSERT_TRUE(doc.openComposite(id, 0).ok());
    const std::vector<QImage> inside = pictures(doc.state());
    stroke(doc, 501);  // inside
    const std::vector<QImage> painted = pictures(doc.state());
    ASSERT_NE(inside, painted);
    ASSERT_TRUE(doc.closeComposite().ok());
    ASSERT_TRUE(doc.goToBeat(0).ok());

    ASSERT_TRUE(doc.undo().ok());
    EXPECT_EQ(doc.openCompositeId(), id) << "the composite opens where the stroke was";
    expectSamePictures(inside, pictures(doc.state()), "the stroke undone");
    ASSERT_TRUE(doc.undo().ok());
    EXPECT_EQ(doc.openCompositeId(), 0) << "and closes for one on the timeline";
    EXPECT_EQ(doc.currentFrame(), 2);
    ASSERT_NE(timeline, pictures(doc.state()));
    ASSERT_TRUE(doc.redo().ok());
    expectSamePictures(timeline, pictures(doc.state()), "the timeline's stroke done again");
    ASSERT_TRUE(doc.redo().ok());
    EXPECT_EQ(doc.openCompositeId(), id);
    expectSamePictures(painted, pictures(doc.state()), "and the composite's");
    expectWhole(doc.state());
}

TEST(Composites, UndoReachesAHiddenInnerTrack) {
    Document doc(kCompositeCanvas, Qt::white);
    const int id = drawWithComposite(doc);
    ASSERT_TRUE(doc.openComposite(id).ok());
    ASSERT_TRUE(doc.goToCell(1, 1).ok());
    const auto shown = [&] { return pictures(doc.state()); };
    const std::vector<QImage> before = shown();
    stroke(doc, 900);
    // Hidden without an undo step between: as a file saved so and opened with the step still there can't be, the state is made here.
    ASSERT_TRUE(doc.setTrackHidden(1, true).ok());
    ASSERT_TRUE(doc.closeComposite().ok());
    ASSERT_TRUE(doc.undo().ok());
    ASSERT_TRUE(doc.undo().ok());
    expectSamePictures(before, shown(), "undone");
    expectWhole(doc.state());
}

TEST(Composites, TheTimelineIsSetAsideWhole) {
    Document doc(kCompositeCanvas, Qt::white);
    const int id = drawWithComposite(doc);
    SoundClip clip;
    clip.name = QStringLiteral("a.wav");
    clip.seconds = 1.0;
    clip.data = std::make_shared<const QByteArray>("sound");
    ASSERT_TRUE(doc.addSound(clip).ok());
    ASSERT_TRUE(doc.addSound(clip).ok());
    ASSERT_TRUE(doc.setPlayRange(2, 5).ok());
    ASSERT_TRUE(doc.goToBeat(4).ok());
    const Animation before = doc.animation();
    ASSERT_TRUE(doc.openComposite(id).ok());
    EXPECT_TRUE(doc.animation().sounds.empty());
    EXPECT_EQ(doc.animation().playStart, 0);
    EXPECT_EQ(doc.animation().playEnd, -1);
    EXPECT_TRUE(doc.animation().isAnimation());
    expectRefused(doc.addSound(clip), EditError::CompositeOpen, "a sound");
    expectRefused(doc.keepOnlyCurrentFrame(), EditError::CompositeOpen, "keep only this frame");
    animation_ops::PictureTrack video;
    video.pictures = 2;
    expectRefused(doc.addPictureTrack(video, [](int) { return QImage(); }), EditError::CompositeOpen, "a video");
    ASSERT_TRUE(doc.setPlayback(24.0, false).ok()) << "the frame rate is the canvas's";
    ASSERT_TRUE(doc.closeComposite().ok());
    EXPECT_EQ(doc.animation().sounds, before.sounds);
    EXPECT_EQ(doc.animation().playStart, 2);
    EXPECT_EQ(doc.animation().playEnd, 5);
    EXPECT_EQ(doc.beat(), 4);
    EXPECT_EQ(doc.animation().currentTrack, before.currentTrack);
    EXPECT_EQ(doc.animation().fps, 24.0);
    expectWhole(doc.state());
}

TEST(Composites, AFasterRateInsideMovesClips) {
    // Two clips one after the other on one track overlap at a faster rate: separated on the timeline set aside too.
    const auto clipped = [](Document& doc) {
        const int id = drawWithComposite(doc);
        SoundClip clip;
        clip.name = QStringLiteral("a.wav");
        clip.seconds = 0.5;
        const auto first = doc.addSound(clip);
        clip.startBeat = 6;
        const auto second = doc.addSound(clip);
        EXPECT_TRUE(first.ok() && second.ok());
        EXPECT_TRUE(doc.moveSound(second.value(), 6, doc.animation().sounds[0].track).ok());
        return id;
    };
    Document open(kCompositeCanvas, Qt::white), closed(kCompositeCanvas, Qt::white);
    ASSERT_TRUE(open.openComposite(clipped(open)).ok());
    clipped(closed);
    ASSERT_TRUE(open.setPlayback(40.0, true).ok());
    ASSERT_TRUE(closed.setPlayback(40.0, true).ok());
    ASSERT_TRUE(open.closeComposite().ok());
    EXPECT_EQ(open.animation().sounds.size(), closed.animation().sounds.size());
    EXPECT_EQ(open.animation().trackCount(), closed.animation().trackCount());
    for (std::size_t i = 0; i < closed.animation().sounds.size(); ++i)
        EXPECT_EQ(open.animation().sounds[i].track, closed.animation().sounds[i].track);
    expectWhole(open.state());
}

// ---- Nested composites: refused everywhere ----

TEST(Composites, NestingIsRefused) {
    Document doc(kCompositeCanvas, Qt::white);
    const int id = drawWithComposite(doc);
    std::vector<FrameCell> withBlock = cellsOf(0, {0, 1});
    expectRefused(doc.makeComposite(withBlock), EditError::NestedComposite, "a block selected");
    const animation_ops::CopiedFrames block = doc.copyFrames({0, 1});
    ASSERT_TRUE(doc.openComposite(id).ok());
    expectRefused(doc.makeComposite(cellsOf(0, {0})), EditError::NestedComposite, "made inside one");
    expectRefused(doc.placeComposite(id, 0, 0), EditError::NestedComposite, "placed in itself");
    expectRefused(doc.placeComposite(id, -1, 0), EditError::NestedComposite, "on a new track inside");
    expectRefused(doc.pasteFrames(block, 0), EditError::NestedComposite, "pasted inside");
    expectWhole(doc.state());
}

// ---- Break Apart ----

TEST(Composites, BreakingApartKeepsThePicture) {
    Document doc(kCompositeCanvas, Qt::white);
    const int id = drawWithComposite(doc);
    ASSERT_TRUE(doc.openComposite(id).ok());
    ASSERT_TRUE(doc.setTrackOpacity(0, 60).ok());  // the track that takes the block's place, fading in a folder there
    ASSERT_TRUE(doc.setTrackOpacity(1, 30).ok());
    ASSERT_TRUE(doc.closeComposite().ok());
    const std::vector<QImage> before = pictures(doc.state());
    ASSERT_TRUE(doc.breakApart(0, 1).ok());
    expectWhole(doc.state());
    expectSamePictures(before, pictures(doc.state()), "broken apart");
    EXPECT_EQ(animation_ops::blocksOf(doc.animation(), id), 0);
    EXPECT_NE(doc.animation().composite(id), nullptr) << "it stays in the canvas";
    ASSERT_EQ(doc.animation().trackCount(), 3);
    EXPECT_EQ(trackAt(doc, 1).opacity, 30);
    // Its frames are their own now: painting one changes no other. The playhead is on the first of them.
    ASSERT_EQ(doc.currentFrame(), 1);
    const CompositeHandle was = doc.animation().composite(id);
    ASSERT_TRUE(doc.addLayer().ok());
    stroke(doc, 3);
    EXPECT_EQ(doc.animation().composite(id), was);
    while (doc.undoStack()->index() > 0)
        ASSERT_TRUE(doc.undo().ok());
    expectWhole(doc.state());
}

TEST(Composites, BreakingApartUndoesMaking) {
    Document doc(kCompositeCanvas, Qt::white);
    drawFrames(doc, 3, 1);
    ASSERT_TRUE(doc.setTrackOpacity(0, 55).ok());
    const std::vector<QImage> before = pictures(doc.state());
    ASSERT_TRUE(doc.makeComposite(cellsOf(0, {0, 1, 2})).ok());
    ASSERT_TRUE(doc.breakApart(0, 0).ok());
    EXPECT_EQ(trackAt(doc, 0).opacity, 55) << "the fade back on the track, not in folders";
    EXPECT_EQ(trackAt(doc, 0).frameCount(), 3);
    EXPECT_EQ(doc.layers().root().children.size(), 1u);
    expectSamePictures(before, pictures(doc.state()), "made and broken apart");
}

TEST(Composites, BreakingApartKeepsHiddenTracks) {
    Document doc(kCompositeCanvas, Qt::white);
    const int id = drawWithComposite(doc);
    ASSERT_TRUE(doc.openComposite(id).ok());
    ASSERT_TRUE(doc.goToCell(1, 0).ok());
    ASSERT_TRUE(doc.setTrackHidden(0, true).ok());
    ASSERT_TRUE(doc.closeComposite().ok());
    const std::vector<QImage> before = pictures(doc.state());
    ASSERT_TRUE(doc.breakApart(0, 1).ok());
    expectWhole(doc.state());
    expectSamePictures(before, pictures(doc.state()), "the lowest inner track hidden");
    EXPECT_TRUE(trackAt(doc, 0).hidden) << "it goes below, hidden";
}

TEST(Composites, BreakingApartPastTheLimit) {
    Document doc(QSize(8, 8), Qt::white);
    drawFrames(doc, 2, 1);
    ASSERT_TRUE(doc.makeComposite(cellsOf(0, {0, 1})).ok());
    ASSERT_TRUE(doc.setFramesHold({0}, AnimationFrame::kMaxBlockBeats).ok());
    for (int i = 0; i < 3; ++i)
        ASSERT_TRUE(doc.duplicateTrack(0).ok());
    ASSERT_TRUE(doc.breakApart(0, 0).ok());
    ASSERT_TRUE(doc.breakApart(1, 0).ok());
    const int steps = doc.undoStack()->count();
    expectRefused(doc.breakApart(2, 0), EditError::MoreLayersThanAFile, "a third time 14400 layers");
    EXPECT_EQ(doc.undoStack()->count(), steps);
    EXPECT_EQ(describe(EditError::MoreLayersThanAFile), QStringLiteral("That would make more layers than a file holds (30000)."));
}

// ---- The list ----

TEST(Composites, CopiesAreNamedAndDeleted) {
    Document doc(kCompositeCanvas, Qt::white);
    drawFrames(doc, 4, 1);
    const auto used = doc.makeComposite(cellsOf(0, {0, 1}), QStringLiteral("Walk"));
    ASSERT_TRUE(used.ok());
    const auto copies = doc.duplicateComposites({used.value()});
    ASSERT_TRUE(copies.ok());
    const auto more = doc.duplicateComposites({used.value()});
    ASSERT_TRUE(more.ok());
    EXPECT_EQ(doc.animation().composite(copies.value()[0])->name, QStringLiteral("Walk copy"));
    EXPECT_EQ(doc.animation().composite(more.value()[0])->name, QStringLiteral("Walk copy 2"));
    expectWhole(doc.state());
    ASSERT_TRUE(doc.deleteComposites({copies.value()[0], more.value()[0]}).ok());
    EXPECT_EQ(doc.animation().composites.size(), 1u);
    ASSERT_TRUE(doc.renameComposite(used.value(), QStringLiteral(" Run ")).ok());
    EXPECT_EQ(doc.animation().composite(used.value())->name, QStringLiteral("Run"));
    ASSERT_TRUE(doc.openComposite(used.value()).ok());
    ASSERT_TRUE(doc.renameComposite(used.value(), QStringLiteral("Jump")).ok());
    expectRefused(doc.deleteComposites({used.value()}), EditError::CompositeOpen, "the open one");
    const auto ofOpen = doc.duplicateComposites({used.value()});
    ASSERT_TRUE(ofOpen.ok());
    EXPECT_EQ(doc.animation().composite(ofOpen.value()[0])->beats(), 2);
    ASSERT_TRUE(doc.closeComposite().ok());
    EXPECT_EQ(doc.animation().composite(used.value())->name, QStringLiteral("Jump"));
    expectWhole(doc.state());
}

// ---- Deleting ones in use ----

namespace {

// What an undo must bring back, and a redo again: the tracks' frames and the list.
struct Shape {
    std::vector<std::vector<std::pair<int, int>>> tracks;  // composite and beats of each frame
    std::vector<int> composites;
    int beat = 0;
    bool operator==(const Shape&) const = default;
};
Shape shapeOf(const Document& doc) {
    const Animation& a = doc.animation();
    Shape out;
    for (const AnimationTrack& t : a.tracks) {
        out.tracks.emplace_back();
        for (const AnimationFrame& f : t.frames)
            out.tracks.back().emplace_back(f.composite, f.hold);
    }
    for (const CompositeHandle& c : a.composites)
        out.composites.push_back(c->id);
    out.beat = a.beat;
    return out;
}

// "Track 1": a frame, Walk, two frames, Walk twice as long, Run; "Track 2": Run and nothing else; Idle is played nowhere.
struct Used {
    int walk = 0, run = 0, idle = 0;
};
Used drawUsed(Document& doc) {
    drawFrames(doc, 5, 1);
    Used ids;
    ids.walk = doc.makeComposite(cellsOf(0, {1, 2}), QStringLiteral("Walk")).value();
    ids.run = doc.duplicateComposites({ids.walk}).value()[0];
    ids.idle = doc.duplicateComposites({ids.walk}).value()[0];
    EXPECT_TRUE(doc.renameComposite(ids.run, QStringLiteral("Run")).ok());
    EXPECT_TRUE(doc.placeComposites({ids.walk, ids.run}, 0, 4).ok());
    EXPECT_TRUE(doc.setFramesHold({4}, 4).ok());
    EXPECT_TRUE(doc.addTrack().ok());
    EXPECT_TRUE(doc.placeComposite(ids.run, 1, 0).ok());
    EXPECT_TRUE(doc.deleteFrames({1}).ok());
    EXPECT_TRUE(doc.renameTrack(0, QStringLiteral("Low")).ok());
    EXPECT_TRUE(doc.renameTrack(1, QStringLiteral("High")).ok());
    return ids;
}

}

TEST(Composites, UsesAreTrackByTrack) {
    Document doc(kCompositeCanvas, Qt::white);
    const Used ids = drawUsed(doc);
    const auto uses = animation_ops::usesOf(doc.animation(), {ids.idle, ids.run, ids.walk});
    ASSERT_EQ(uses.size(), 3u);
    const auto expectUse = [&](std::size_t i, int composite, const char* track, int times, bool leftEmpty) {
        EXPECT_EQ(uses[i].composite, composite) << i;
        EXPECT_EQ(uses[i].track, QString::fromLatin1(track)) << i;
        EXPECT_EQ(uses[i].times, times) << i;
        EXPECT_EQ(uses[i].leftEmpty, leftEmpty) << i;
    };
    expectUse(0, ids.run, "High", 1, true);
    expectUse(1, ids.run, "Low", 1, false);
    expectUse(2, ids.walk, "Low", 2, false);
    EXPECT_EQ(animation_ops::blocksOf(doc.animation(), ids.run), 2);
    ASSERT_TRUE(doc.placeComposite(ids.walk, 1, 1).ok());
    EXPECT_FALSE(animation_ops::usesOf(doc.animation(), {ids.run})[0].leftEmpty) << "Walk stays on it";
    EXPECT_TRUE(animation_ops::usesOf(doc.animation(), {ids.run, ids.walk})[0].leftEmpty);
}

// The blocks go from every track, what follows moves up, an empty track gets an empty frame; one step, undone and done exactly.
TEST(Composites, DeletingTakesTheBlocksOut) {
    for (const bool store : {false, true}) {
        const Store frames(store);
        Document doc(kCompositeCanvas, Qt::white);
        const Used ids = drawUsed(doc);
        ASSERT_TRUE(doc.goToCell(0, 2).ok());
        const Shape before = shapeOf(doc);
        const std::vector<QImage> was = pictures(doc.state());
        const int third = frameAt(doc, 0, 2).id;
        ASSERT_TRUE(doc.deleteComposites({ids.walk, ids.run, ids.idle}).ok());
        EXPECT_TRUE(doc.animation().composites.empty());
        EXPECT_EQ(shapeOf(doc).tracks, (std::vector<std::vector<std::pair<int, int>>>{{{0, 1}, {0, 1}, {0, 1}}, {{0, 1}}}));
        EXPECT_FALSE(animation_ops::frameHasDrawing(doc.state(), 1, 0));
        EXPECT_EQ(doc.animation().frameId(doc.currentFrame()), third) << "the playhead stays on its frame";
        expectWhole(doc.state());
        const Shape after = shapeOf(doc);
        const std::vector<QImage> is = pictures(doc.state());
        ASSERT_TRUE(doc.undo().ok());
        EXPECT_EQ(shapeOf(doc), before);
        expectSamePictures(was, pictures(doc.state()), "undone");
        expectWhole(doc.state());
        ASSERT_TRUE(doc.redo().ok());
        EXPECT_EQ(shapeOf(doc), after);
        expectSamePictures(is, pictures(doc.state()), "done again");
    }
}

// From a block taken out the playhead goes to the frame after it, else to the last; in a frame that stays it keeps its beat.
TEST(Composites, DeletingMovesThePlayhead) {
    Document doc(kCompositeCanvas, Qt::white);
    const Used ids = drawUsed(doc);
    ASSERT_TRUE(doc.goToCell(0, 2).ok());
    ASSERT_TRUE(doc.setFramesHold({2}, 3).ok());
    const auto at = [&](int beat, std::vector<int> gone) {
        EXPECT_TRUE(doc.goToCell(0, 0).ok());
        EXPECT_TRUE(doc.goToBeat(beat).ok());
        EXPECT_TRUE(doc.deleteComposites(gone).ok());
        const int now = doc.beat();
        expectWhole(doc.state());
        EXPECT_TRUE(doc.undo().ok());
        return now;
    };
    EXPECT_EQ(holdsOf(trackAt(doc, 0)), (std::vector<int>{1, 2, 3, 1, 4, 2}));
    EXPECT_EQ(at(2, {ids.walk}), 1) << "on the first Walk";
    EXPECT_EQ(at(5, {ids.walk}), 3) << "in the held frame, its last beat";
    EXPECT_EQ(at(9, {ids.walk}), 5) << "on the second Walk: Run follows";
    EXPECT_EQ(at(9, {ids.walk, ids.run}), 4) << "nothing follows";
    EXPECT_EQ(at(5, {ids.idle}), 5) << "none on the timeline";
}

// A longer track above loses its blocks: the playhead, past the end of its own track, doesn't stay past the timeline's.
TEST(Composites, DeletingKeepsPlayheadInside) {
    for (const bool open : {false, true}) {
        Document doc(kCompositeCanvas, Qt::white);
        const Used ids = drawUsed(doc);
        ASSERT_TRUE(doc.addTrack().ok());
        const int top = doc.animation().currentTrack;
        ASSERT_TRUE(doc.goToCell(1, 0).ok());
        ASSERT_TRUE(doc.setFramesHold({0}, 40).ok());
        ASSERT_TRUE(doc.goToCell(top, 0).ok());
        ASSERT_TRUE(doc.goToBeat(35).ok());
        ASSERT_EQ(doc.beat(), 35);
        if (open) {
            ASSERT_TRUE(doc.openComposite(ids.idle).ok());
        }
        ASSERT_TRUE(doc.deleteComposites({ids.run}).ok());
        if (open) {
            ASSERT_TRUE(doc.closeComposite().ok());
        }
        EXPECT_EQ(doc.animation().currentTrack, top);
        EXPECT_LT(doc.beat(), doc.animation().totalBeats()) << (open ? "one open" : "none open");
        expectWhole(doc.state());
    }
}

// With one open the blocks are on the timeline set aside; closing it, or a file, shows them gone.
TEST(Composites, DeletingWhileOneIsOpen) {
    Document doc(kCompositeCanvas, Qt::white);
    const Used ids = drawUsed(doc);
    ASSERT_TRUE(doc.goToCell(0, 4).ok());  // on Walk
    const Shape before = shapeOf(doc);
    ASSERT_TRUE(doc.openComposite(ids.run).ok());
    const std::vector<QImage> inside = pictures(doc.state());
    expectRefused(doc.deleteComposites({ids.run}), EditError::CompositeOpen, "the open one");
    ASSERT_TRUE(doc.deleteComposites({ids.walk, ids.run}).ok());
    EXPECT_EQ(doc.openCompositeId(), ids.run);
    EXPECT_FALSE(doc.animation().composite(ids.walk));
    expectSamePictures(inside, pictures(doc.state()), "the open one");
    expectWhole(doc.state());
    stroke(doc, 77);
    ASSERT_TRUE(doc.closeComposite().ok());
    expectWhole(doc.state());
    EXPECT_EQ(shapeOf(doc).tracks[0], (std::vector<std::pair<int, int>>{{0, 1}, {0, 1}, {0, 1}, {ids.run, 2}}));
    EXPECT_EQ(doc.beat(), 3) << "where Walk was, Run is";
    ASSERT_TRUE(doc.undo().ok());
    ASSERT_TRUE(doc.undo().ok());
    (void)doc.closeComposite();
    EXPECT_EQ(shapeOf(doc), before);
    expectWhole(doc.state());
    ASSERT_TRUE(doc.redo().ok());
    ASSERT_TRUE(doc.redo().ok());
    expectWhole(doc.state());
}

// A frame held to the end is as long as the timeline is then.
TEST(Composites, DeletingEndsHoldAlways) {
    Document doc(kCompositeCanvas, Qt::white);
    const Used ids = drawUsed(doc);
    ASSERT_TRUE(doc.addTrack().ok());
    const int top = doc.animation().currentTrack;
    ASSERT_TRUE(doc.setHoldAlways(0, true).ok());
    ASSERT_EQ(frameAt(doc, top, 0).hold, doc.animation().totalBeats());
    ASSERT_TRUE(doc.deleteComposites({ids.walk, ids.run}).ok());
    EXPECT_EQ(doc.animation().totalBeats(), 3);
    EXPECT_TRUE(frameAt(doc, top, 0).holdAlways);
    EXPECT_EQ(frameAt(doc, top, 0).hold, 3);
    expectWhole(doc.state());
}

// One played on a locked track stays, on the unlocked ones too; the others go.
TEST(Composites, DeletingKeepsLockedTracks) {
    Document doc(kCompositeCanvas, Qt::white);
    const Used ids = drawUsed(doc);
    ASSERT_TRUE(doc.setTrackLocked(1, true).ok());
    const auto plan = animation_ops::deletionOf(doc.animation(), {ids.walk, ids.run, ids.idle});
    EXPECT_EQ(plan.gone, (std::vector<int>{ids.walk, ids.idle}));
    EXPECT_EQ(plan.locked, std::vector<int>{ids.run});
    ASSERT_EQ(plan.lockedUses.size(), 1u);
    EXPECT_EQ(plan.lockedUses[0].track, QStringLiteral("High"));
    ASSERT_EQ(plan.uses.size(), 1u);
    EXPECT_EQ(plan.uses[0].composite, ids.walk);
    expectRefused(doc.deleteComposites({ids.run}), EditError::TrackLocked, "only a locked one");
    expectRefused(doc.deleteComposites({99}), EditError::NoSuchComposite, "none");
    ASSERT_TRUE(doc.deleteComposites({ids.walk, ids.run, ids.idle}).ok());
    EXPECT_EQ(shapeOf(doc).composites, std::vector<int>{ids.run});
    EXPECT_EQ(animation_ops::blocksOf(doc.animation(), ids.run), 2);
    expectWhole(doc.state());
}

// All of a track, a block among it: one empty frame is left, and the composite in the list. Frames alone are refused as ever.
TEST(Composites, DeletingATracksLastBlock) {
    for (const bool store : {false, true}) {
        const Store frames(store);
        Document doc(kCompositeCanvas, Qt::white);
        const Used ids = drawUsed(doc);
        ASSERT_TRUE(doc.goToCell(0, 3).ok());
        const Shape before = shapeOf(doc);
        const std::vector<QImage> was = pictures(doc.state());
        ASSERT_TRUE(doc.setTrackLocked(0, true).ok());
        expectRefused(doc.deleteFrames({0, 1, 2, 3, 4, 5}), EditError::TrackLocked, "a locked one");
        ASSERT_TRUE(doc.undo().ok());
        ASSERT_TRUE(doc.deleteFrames({0, 1, 2, 3, 4, 5}).ok());
        Shape now = shapeOf(doc);
        EXPECT_EQ(now.tracks, (std::vector<std::vector<std::pair<int, int>>>{{{0, 1}}, {{ids.run, 2}}}));
        EXPECT_EQ(now.composites, before.composites);
        EXPECT_FALSE(animation_ops::frameHasDrawing(doc.state(), 0, 0));
        EXPECT_EQ(doc.currentFrame(), 0);
        EXPECT_TRUE(doc.paintTarget(doc.currentLayerId()).ok()) << "drawing goes on there";
        expectWhole(doc.state());
        expectRefused(doc.deleteFrames({0}), EditError::LastFrame, "the empty frame");
        ASSERT_TRUE(doc.undo().ok());
        EXPECT_EQ(shapeOf(doc), before);
        expectSamePictures(was, pictures(doc.state()), "undone");
        ASSERT_TRUE(doc.redo().ok());
        EXPECT_EQ(shapeOf(doc), now);
        expectWhole(doc.state());
    }
}

TEST(Composites, ACopyIsItsOwn) {
    Document doc(kCompositeCanvas, Qt::white);
    const int id = drawWithComposite(doc);
    const std::vector<QImage> before = pictures(doc.state());
    const auto copy = doc.duplicateComposites({id});
    ASSERT_TRUE(copy.ok());
    ASSERT_TRUE(doc.openComposite(copy.value()[0]).ok());
    stroke(doc, 321);
    ASSERT_TRUE(doc.closeComposite().ok());
    expectSamePictures(before, pictures(doc.state()), "the copy painted");
    expectWhole(doc.state());
}

TEST(Composites, PastingIntoAnotherCanvas) {
    Document from(kCompositeCanvas, Qt::white);
    const int id = drawWithComposite(from);
    for (const QSize size : {kCompositeCanvas, QSize(140, 120), QSize(50, 40)}) {
        Document to(size, Qt::white);
        const auto pasted = to.pasteComposites(from.copyComposites({id}));
        ASSERT_TRUE(pasted.ok());
        expectWhole(to.state());
        const CompositeHandle c = to.animation().composite(pasted.value()[0]);
        EXPECT_EQ(c->name, QStringLiteral("Walk"));
        ASSERT_TRUE(to.openComposite(c->id, 3).ok());
        ASSERT_TRUE(from.openComposite(id, 3).ok());
        // As the canvas the composite is from looks after Canvas Size to this one.
        DocumentState resized = from.state();
        const QPoint offset = layer_ops::canvasOffset(kCompositeCanvas, size, Qt::AlignCenter);
        (void)animation_ops::onEveryFrame(resized, [&](DocumentState& t) { return layer_ops::resizeCanvas(t, size, offset); });
        expectSamePictures(pictures(resized), pictures(to.state()), "pasted");
        ASSERT_TRUE(from.closeComposite().ok());
    }
}

// Several placed at once stand one after another in the order given, in one undo step, on a track or on one new track.
TEST(Composites, SeveralArePlacedInARow) {
    Document doc(kCompositeCanvas, Qt::white);
    drawFrames(doc, 4, 1);
    const int first = doc.makeComposite(cellsOf(0, {0, 1})).value();
    const int second = doc.duplicateComposites({first}).value().front();
    const int steps = doc.undoStack()->count();
    ASSERT_TRUE(doc.placeComposites({second, first}, 0, 1).ok());
    expectWhole(doc.state());
    EXPECT_EQ(doc.undoStack()->count(), steps + 1);
    ASSERT_EQ(trackAt(doc, 0).frameCount(), 5);
    EXPECT_EQ(frameAt(doc, 0, 1).composite, second);
    EXPECT_EQ(frameAt(doc, 0, 2).composite, first);
    EXPECT_EQ(doc.beat(), 2) << "the playhead goes to the first placed";
    ASSERT_TRUE(doc.placeComposites({second, first}, -1, 0).ok());
    expectWhole(doc.state());
    ASSERT_EQ(doc.animation().trackCount(), 2);
    ASSERT_EQ(trackAt(doc, 0).frameCount(), 2);
    EXPECT_EQ(frameAt(doc, 0, 0).composite, second);
    expectRefused(doc.placeComposites({first, 999}, 0, 0), EditError::NoSuchComposite, "one that isn't there");
    EXPECT_EQ(trackAt(doc, 0).frameCount(), 2) << "all or none";
}

// A picture lasts from the beat a frame of any track starts at to the next such beat: a held frame has one.
TEST(Composites, AHeldFrameIsOnePicture) {
    Document doc(kCompositeCanvas, Qt::white);
    drawFrames(doc, 3, 1);
    ASSERT_TRUE(doc.setFramesHold({1}, 3).ok());
    const int id = doc.makeComposite(cellsOf(0, {0, 1, 2})).value();
    const CompositeHandle c = doc.animation().composite(id);
    ASSERT_EQ(c->beats(), 5);
    std::vector<int> starts;
    for (int beat = 0; beat < c->beats(); ++beat)
        starts.push_back(animation_ops::pictureStart(*c, beat));
    EXPECT_EQ(starts, (std::vector<int>{0, 1, 1, 1, 4}));
}

// Copied composites pasted on a track: the canvas's own are placed; another canvas is given them first, a picture too.
TEST(Composites, PastingOnATrackPlacesThem) {
    Document doc(kCompositeCanvas, Qt::white);
    drawFrames(doc, 3, 1);
    const int id = doc.makeComposite(cellsOf(0, {0, 1})).value();
    const animation_ops::CopiedComposites copied = doc.copyComposites({id});
    ASSERT_TRUE(doc.pasteCompositesAt(copied, 0, 2).ok());
    EXPECT_EQ(doc.animation().composites.size(), 1u);
    EXPECT_EQ(frameAt(doc, 0, 2).composite, id);
    Document other(kCompositeCanvas, Qt::white);
    ASSERT_TRUE(other.pasteCompositesAt(copied, 0, 1).ok());
    expectWhole(other.state());
    ASSERT_EQ(other.animation().composites.size(), 1u);
    ASSERT_EQ(trackAt(other, 0).frameCount(), 2);
    EXPECT_EQ(frameAt(other, 0, 1).composite, other.animation().composites.front()->id);
    EXPECT_EQ(other.projection(), pictures(doc.state()).front());
}

TEST(Composites, PastedBlocksBringTheirComposite) {
    Document from(kCompositeCanvas, Qt::white);
    const int id = drawWithComposite(from);
    const animation_ops::CopiedFrames block = from.copyFrames({1});
    const animation_ops::CopiedFrames both = from.copyFrames({0, 1});
    ASSERT_TRUE(from.pasteFrames(block, 0).ok());
    EXPECT_EQ(from.animation().composites.size(), 1u) << "in its own canvas it plays the same one";

    Document to(kCompositeCanvas, Qt::white);
    drawFrames(to, 2, 60);
    const auto other = to.makeComposite(cellsOf(0, {0}));  // with the id of the one the block plays there
    ASSERT_TRUE(other.ok());
    ASSERT_EQ(other.value(), id);
    ASSERT_TRUE(to.pasteFrames(both, 0).ok());
    expectWhole(to.state());
    EXPECT_EQ(to.animation().composites.size(), 2u);
    EXPECT_NE(frameAt(to, 0, 2).composite, id);
    EXPECT_EQ(frameAt(to, 0, 2).hold, block.frames[0].hold);

    Document larger(QSize(200, 160), Qt::white);
    ASSERT_TRUE(larger.pasteFrames(block, 0).ok()) << "a block alone fits a canvas of another size";
    expectRefused(larger.pasteFrames(both, 0), EditError::SizeMismatch, "a frame with it doesn't");
    expectWhole(larger.state());

    // Copied, then its composite undone and another made: the block never comes to play that one.
    Document again(kCompositeCanvas, Qt::white);
    drawFrames(again, 3, 80);
    ASSERT_TRUE(again.makeComposite(cellsOf(0, {0, 1}), QStringLiteral("First")).ok());
    const animation_ops::CopiedFrames first = again.copyFrames({0});
    ASSERT_TRUE(again.undo().ok());
    ASSERT_TRUE(again.makeComposite(cellsOf(0, {2}), QStringLiteral("Second")).ok());
    ASSERT_TRUE(again.pasteFrames(first, 0).ok());
    EXPECT_EQ(again.animation().composite(frameAt(again, 0, 1).composite)->name, QStringLiteral("First"));
}

// ---- The whole canvas ----

TEST(Composites, CanvasEditsReachEveryFrameOnce) {
    using Edit = std::function<EditResult<>(Document&)>;
    const std::pair<const char*, Edit> edits[] = {
        {"flip", [](Document& d) { return d.reverseCanvas(true); }},
        {"rotate", [](Document& d) { return d.rotateCanvas(true); }},
        {"canvas size", [](Document& d) { return d.resizeCanvas(QSize(120, 60), Qt::AlignCenter); }},
        {"image size", [](Document& d) { return d.scaleImage(QSize(50, 40), transform::ScaleFilter::Bilinear); }},
        {"trim",
         [](Document& d) {
             (void)d.setSelection(selection::marquee(d.size(), QPoint(10, 10), QPoint(59, 49)), selection::CombineMode::Replace,
                                  QStringLiteral("Select"));
             return d.trimCanvas();
         }},
    };
    for (const auto& [name, edit] : edits)
        for (const bool open : {false, true})
            for (const int beat : {0, 3}) {  // off the block, and on it
                Document doc(kCompositeCanvas, Qt::white), plain(kCompositeCanvas, Qt::white);
                const int id = drawWithComposite(doc);
                drawWithComposite(plain);
                ASSERT_TRUE(plain.breakApart(0, 1).ok());  // the same pictures, in frames alone
                (void)doc.goToBeat(beat);
                if (open) {
                    ASSERT_TRUE(doc.openComposite(id).ok());
                }
                const std::vector<QImage> before = pictures(doc.state());
                ASSERT_TRUE(edit(doc).ok()) << name;
                ASSERT_TRUE(edit(plain).ok()) << name;
                expectWhole(doc.state());
                if (open) {
                    ASSERT_TRUE(doc.closeComposite().ok());
                }
                expectSamePictures(pictures(plain.state()), pictures(doc.state()), name);
                ASSERT_TRUE(doc.undo().ok());
                EXPECT_EQ(doc.openCompositeId(), open ? id : 0);
                expectSamePictures(before, pictures(doc.state()), name);
            }
}

namespace {

// The pixels a canvas holds, by the tiles themselves, not what is in them: equal only while every one is the very same tile.
struct HeldTiles {
    std::vector<FrameHandle> frames;  // of every track and composite; null for the ones whose layers are in the stack
    std::vector<TileMap> stack;

    explicit HeldTiles(const DocumentState& s) {
        for (const animation_ops::FramePlace& p : animation_ops::everyFrame(s.animation))
            frames.push_back(p.frame().layers);
        for (const LayerNode* n : s.layers.displayOrder())
            stack.push_back(n->pixels.tiles());
    }
    bool operator==(const HeldTiles&) const = default;
};

}

// Image Size's resolution, alone and with a resample, on a block and off it, with the composite open and not.
TEST(Composites, ResolutionIsOneStepWithTheSize) {
    constexpr double kOld = 72.0, kNew = 350.0;
    for (const QSize& size : {kCompositeCanvas, kCompositeCanvas * 2})
        for (const bool open : {false, true})
            for (const int beat : {0, 3}) {
                SCOPED_TRACE(::testing::Message() << size.width() << " wide, open " << open << ", beat " << beat);
                Document doc(kCompositeCanvas, CanvasBackground{}, kOld);
                const int id = drawWithComposite(doc);
                (void)doc.goToBeat(beat);
                if (open) {
                    ASSERT_TRUE(doc.openComposite(id).ok());
                    ASSERT_TRUE(doc.goToCell(0, 1).ok());
                }
                const HeldTiles before(doc.state());
                const int steps = doc.undoStack()->count(), frame = doc.animation().currentFrame();
                ASSERT_TRUE(doc.scaleImage(size, transform::ScaleFilter::Nearest, kNew).ok());
                EXPECT_EQ(doc.undoStack()->count(), steps + 1);
                EXPECT_EQ(doc.resolution(), kNew);
                EXPECT_EQ(doc.size(), size);
                EXPECT_EQ(HeldTiles(doc.state()) == before, size == kCompositeCanvas) << "the resolution alone copies no tile";
                expectWhole(doc.state());
                ASSERT_TRUE(doc.undo().ok());
                EXPECT_EQ(doc.resolution(), kOld);
                EXPECT_EQ(doc.size(), kCompositeCanvas);
                EXPECT_TRUE(HeldTiles(doc.state()) == before);
                EXPECT_EQ(doc.openCompositeId(), open ? id : 0);
                EXPECT_EQ(doc.animation().currentFrame(), frame);
                ASSERT_TRUE(doc.redo().ok());
                EXPECT_EQ(doc.resolution(), kNew);
                EXPECT_EQ(doc.size(), size);
                expectWhole(doc.state());
            }
}

TEST(Composites, KeepOnlyThisFrameKeepsABlock) {
    Document doc(kCompositeCanvas, Qt::white);
    drawWithComposite(doc);
    ASSERT_TRUE(doc.goToCell(0, 1).ok());
    ASSERT_TRUE(doc.goToBeat(3).ok());
    const QImage before = animation_ops::exportedBeat(doc.state(), 3);
    ASSERT_TRUE(doc.keepOnlyCurrentFrame().ok());
    expectWhole(doc.state());
    EXPECT_FALSE(doc.animation().isAnimation());
    EXPECT_TRUE(doc.animation().composites.empty());
    EXPECT_EQ(animation_ops::exportedBeat(doc.state(), 0), before);
    stroke(doc, 5);  // ordinary layers now
    ASSERT_TRUE(doc.undo().ok());
    ASSERT_TRUE(doc.undo().ok());
    EXPECT_EQ(doc.animation().composites.size(), 1u);
    expectWhole(doc.state());
}

// A faded track inside, on a faded track: a folder in a folder, each at its track's opacity.
TEST(Composites, KeepOnlyKeepsABlocksFades) {
    constexpr int kInner = 30, kOuter = 60;  // percent
    Document doc(kCompositeCanvas, Qt::white);
    const int id = drawWithComposite(doc);
    ASSERT_TRUE(doc.openComposite(id).ok());
    ASSERT_TRUE(doc.setTrackOpacity(1, kInner).ok());
    ASSERT_TRUE(doc.closeComposite().ok());
    ASSERT_TRUE(doc.setTrackOpacity(0, kOuter).ok());
    ASSERT_TRUE(doc.goToCell(0, 1).ok());
    ASSERT_TRUE(doc.goToBeat(3).ok());
    const QImage before = animation_ops::exportedBeat(doc.state(), 3);
    ASSERT_TRUE(doc.keepOnlyCurrentFrame().ok());
    expectWhole(doc.state());
    EXPECT_EQ(animation_ops::exportedBeat(doc.state(), 0), before);
    const LayerNode& outer = doc.layers().root().children.front();
    EXPECT_EQ(outer.props.opacity, kOuter);
    ASSERT_FALSE(outer.children.empty());
    EXPECT_EQ(outer.children.back().props.opacity, kInner);
    doodlebold::testing::expectSavesSafely(doc.content());
    ASSERT_TRUE(doc.undo().ok());
    EXPECT_EQ(trackAt(doc, 0).opacity, kOuter);
    expectWhole(doc.state());
}

// The folder a faded track inside a block shows in is kept too, and counts as a level where the block's own track isn't faded.
TEST(Composites, KeepOnlyRefusesADeepBlock) {
    Document doc(kCompositeCanvas, Qt::white);
    drawFrames(doc, 2, 1);
    LayerId top = doc.currentLayerId();
    for (int i = 0; i < LayerStack::kMaxFolderLevels; ++i)
        top = doc.addFolderHolding({top}).value();
    const int frame = doc.currentFrame();
    ASSERT_TRUE(doc.setTrackOpacity(0, 40).ok());
    ASSERT_TRUE(doc.makeComposite(cellsOf(0, {0, 1})).ok());
    ASSERT_EQ(trackAt(doc, 0).opacity, 100) << "the fade went into the composite";
    ASSERT_TRUE(doc.goToBeat(frame).ok());
    expectRefused(doc.keepOnlyCurrentFrame(), EditError::FoldersTooDeep, "a level too many");
}

// ---- Anything, in any order ----

namespace {

// One command chosen by `random`, on random frames: most work, some are refused, and either leaves the canvas whole.
void doSomething(Document& doc, QRandomGenerator& random) {
    const Animation& a = doc.animation();
    const auto below = [&random](int n) { return int(random.bounded(quint32(std::max(1, n)))); };
    const int track = below(a.trackCount());
    const int frames = a.tracks.empty() ? 1 : a.tracks[std::size_t(track)].frameCount();
    const int frame = below(frames);
    const int id = a.composites.empty() ? 0 : a.composites[std::size_t(below(int(a.composites.size())))]->id;
    std::vector<FrameCell> cells;
    for (int i = 0; i < 1 + below(4); ++i) {
        const int t = below(std::max(1, a.trackCount()));
        cells.push_back({t, below(a.tracks.empty() ? 1 : a.tracks[std::size_t(t)].frameCount())});
    }
    switch (below(31)) {
    case 0:
    case 1: (void)doc.makeComposite(cells); break;
    case 2: (void)doc.openComposite(id, below(5)); break;
    case 3: (void)doc.closeComposite(); break;
    case 4: (void)doc.placeComposite(id, below(4) == 0 ? -1 : track, frame); break;
    case 5: (void)doc.repeatComposite(track, frame, 1 + below(4)); break;
    case 6: (void)doc.breakApart(track, frame); break;
    case 7: (void)doc.duplicateComposites({id}); break;
    case 8:
        (void)doc.deleteComposites(below(4) == 0 && !a.composites.empty() ? std::vector<int>{id, a.composites.back()->id}
                                                                          : std::vector<int>{id});
        break;
    case 9: (void)doc.goToCell(track, frame); break;
    case 10: (void)doc.goToBeat(below(a.totalBeats() + 3)); break;
    case 11: (void)doc.newFrame(); break;
    case 12: (void)doc.duplicateFrames({doc.currentFrame()}); break;
    case 13: (void)doc.deleteFrames({below(a.frameCount())}); break;
    case 14: (void)doc.setFramesHold({below(a.frameCount())}, 1 + below(6)); break;
    case 15: (void)doc.setHoldAlways(a.frameCount() - 1, below(2) == 0); break;
    case 16: (void)doc.pasteFrames(doc.copyFrames({below(a.frameCount())}), below(a.frameCount())); break;
    case 17: (void)doc.addTrack(); break;
    case 18: (void)(below(2) ? doc.setTrackHidden(track, below(2) == 0) : doc.setTrackOpacity(track, 20 + below(81))); break;
    case 19: (void)doc.moveFramesToTrack({{track, {frame}, 0}}, below(std::max(1, a.trackCount())), 0); break;
    case 20: (void)doc.duplicateTrack(track); break;
    case 21: (void)(below(3) == 0 ? doc.clearTrack(track) : doc.deleteTrack(track)); break;
    case 22:
        if (below(2))
            (void)doc.reverseCanvas(true);
        else
            (void)doc.addLayer();
        break;
    case 23: (void)doc.undo(); break;
    case 24: (void)doc.redo(); break;
    case 25:
        if (const std::vector<LayerNode>& all = doc.layers().root().children; !all.empty())
            doc.setCurrentLayer(all[std::size_t(below(int(all.size())))].props.id);
        break;
    case 26: (void)doc.newComposite(); break;
    case 27: (void)doc.labelComposites({id}, 1 + below(Composite::kLabels)); break;
    case 28: (void)doc.colourComposites({id}, random.generate()); break;
    case 29: (void)(below(2) ? doc.setTrackColour(track, random.generate()) : doc.setTrackLabel(track, below(9))); break;
    default:
        if (doc.paintTarget(doc.currentLayerId()).ok())
            stroke(doc, random.generate(), QRect(below(20), below(20), 1 + below(50), 1 + below(40)));
    }
}

}

TEST(Composites, AnyOrderLeavesTheCanvasWhole) {
    constexpr int kCanvases = thread_check::rounds(30, 3), kCommands = 120, kSavedEvery = 10;  // with a frame store and without
    for (int seed = 0; seed < kCanvases; ++seed) {
        QRandomGenerator random{quint32(seed)};
        const Store frames(seed % 2 == 1);
        Document doc(kCompositeCanvas, Qt::white);
        drawTwoTracks(doc);
        for (int i = 0; i < kCommands; ++i) {
            doSomething(doc, random);
            expectWhole(doc.state());
            if (i % kSavedEvery == 0) {
                expectSavesSafely(doc.content());
                // What a file keeps of it shows the same on the canvas's own timeline.
                DocumentState closed = doc.state();
                (void)animation_ops::closeComposite(closed);
                const DocumentState kept = animation_ops::withoutCopies(doc.state());
                if (doc.animation().totalBeats() < 200)
                    expectSamePictures(pictures(closed), pictures(kept), "as saved");
            }
            if (::testing::Test::HasFailure())
                FAIL() << "canvas " << seed << ", command " << i << ", composites " << doc.animation().composites.size() << ", stack "
                       << doc.layers().root().children.size() << ", beat " << doc.beat() << " of " << doc.animation().totalBeats();
        }
        // All of it undone and done again, with the same pictures at the end.
        const std::vector<QImage> last = pictures(doc.state());
        const int at = doc.undoStack()->index();
        const int open = doc.openCompositeId();
        while (doc.undoStack()->canUndo()) {
            ASSERT_TRUE(doc.undo().ok());
            expectWhole(doc.state());
        }
        while (doc.undoStack()->index() < at) {
            ASSERT_TRUE(doc.redo().ok());
            expectWhole(doc.state());
        }
        if (open != doc.openCompositeId())
            (void)(open ? doc.openComposite(open) : doc.closeComposite());
        expectSamePictures(last, pictures(doc.state()), "undone and done again");
        if (::testing::Test::HasFailure())
            FAIL() << "canvas " << seed;
    }
}
