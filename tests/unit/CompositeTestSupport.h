#pragma once

#include "IoTestSupport.h"

#include "core/animation/AnimationOps.h"
#include "core/animation/Composites.h"
#include "core/animation/FrameStore.h"
#include "core/document/Document.h"

#include <QImage>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include <functional>
#include <memory>
#include <set>
#include <vector>

// Canvases with composites for the tests of the operations (test_composites.cpp) and of the file (test_composite_files.cpp), and what
// must hold for any of them.
namespace doodlebold::testing {

// Runs the test's frames through a frame store, as the program does, or without one.
struct Store {
    explicit Store(bool used) {
        if (used)
            FrameStore::setShared(std::make_shared<FrameStore>(root.path()));
    }
    ~Store() { FrameStore::setShared(nullptr); }
    QTemporaryDir root;
};

// New composites have the first of the label colours that can be theirs, not one at random.
struct FirstLabels {
    FirstLabels() {
        animation_ops::pickNewLabelsWith([](int) { return 0; });
    }
    ~FirstLabels() { animation_ops::pickNewLabelsWith(nullptr); }
};

inline const QSize kCompositeCanvas(96, 80);  // two tiles by two, the second ones cut by the canvas's edges

// Noise over `area` of the current layer, as one undo step, as a brush stroke is recorded.
inline void stroke(Document& doc, unsigned seed, const QRect& area = QRect(4, 4, 70, 50)) {
    const LayerId id = doc.currentLayerId();
    const auto target = doc.paintTarget(id);
    ASSERT_TRUE(target.ok()) << qPrintable(describe(target.error()));
    TileMap before;
    const QRect tiles = target.value()->tileRange(area);
    for (int ty = tiles.top(); ty <= tiles.bottom(); ++ty)
        for (int tx = tiles.left(); tx <= tiles.right(); ++tx)
            before[TileCoord{tx, ty}] = target.value()->tileShared(tx, ty);
    scribble(*target.value(), area, seed);
    doc.notifyPixelsChanged(id, area);
    doc.commitPixelEdit(id, before, QStringLiteral("Paint"));
}

// `frames` drawn frames on the current track, after the first: `frames` in all on a new canvas's.
inline void drawFrames(Document& doc, int frames, unsigned seed) {
    stroke(doc, seed);
    for (int i = 1; i < frames; ++i) {
        ASSERT_TRUE(doc.newFrame().ok());
        stroke(doc, seed + unsigned(i), QRect(2 * i, 3 * i, 60, 40));
    }
}

inline std::vector<animation_ops::FrameCell> cellsOf(int track, std::vector<int> frames) {
    std::vector<animation_ops::FrameCell> cells;
    for (const int f : frames)
        cells.push_back({track, f});
    return cells;
}

// The picture at each beat, as a video shows it.
inline std::vector<QImage> pictures(const DocumentState& s, int beats = 0) {
    std::vector<QImage> out;
    for (int beat = 0; beat < (beats > 0 ? beats : s.animation.totalBeats()); ++beat)
        out.push_back(animation_ops::exportedBeat(s, beat));
    return out;
}

inline void expectSamePictures(const std::vector<QImage>& a, const std::vector<QImage>& b, const char* what) {
    ASSERT_EQ(a.size(), b.size()) << what;
    for (std::size_t beat = 0; beat < a.size(); ++beat)
        EXPECT_EQ(a[beat], b[beat]) << what << ", beat " << beat;
}

// The canvas is whole: every id used once, every block's composite there and none inside one, every frame's layers in exactly one
// place, and in the stack nothing but the tracks' own layers and untouched copies.
inline void expectWhole(const DocumentState& s) {
    const Animation& a = s.animation;
    std::set<int> frames, tracks, composites;
    std::set<LayerId> layers;
    const auto once = [&](const auto& self, const LayerNode& n) -> void {
        EXPECT_TRUE(layers.insert(n.props.id).second) << "layer " << n.props.id.value() << " twice";
        for (const LayerNode& c : n.children)
            self(self, c);
    };
    for (const CompositeHandle& c : a.composites) {
        EXPECT_TRUE(composites.insert(c->id).second);
        EXPECT_LT(c->id, a.nextCompositeId);
        EXPECT_GE(c->label, 1);
        EXPECT_LE(c->label, AnimationTrack::kLabels);
        EXPECT_EQ(c->tracks.empty(), c->id == a.openComposite());
        for (const AnimationTrack& t : c->tracks) {
            EXPECT_TRUE(t.isDrawn());
            EXPECT_EQ(t.current, -1);
            EXPECT_TRUE(tracks.insert(t.id).second);
        }
    }
    for (const AnimationTrack& t : a.tracks)
        EXPECT_TRUE(tracks.insert(t.id).second);
    for (const animation_ops::FramePlace& p : animation_ops::everyFrame(a)) {
        const AnimationFrame& f = p.frame();
        EXPECT_TRUE(frames.insert(f.id).second) << "frame " << f.id << " twice";
        EXPECT_LT(f.id, a.nextFrameId);
        EXPECT_GE(f.hold, 1);
        const bool openOnes = a.parked && std::ranges::any_of(a.tracks, [&](const AnimationTrack& t) { return &t == p.track; });
        if (f.isBlock()) {
            EXPECT_FALSE(p.composite || openOnes) << "a block in a composite";
            EXPECT_TRUE(composites.contains(f.composite));
            EXPECT_EQ(f.layers, nullptr);
        } else if (f.layers) {
            for (const LayerNode& n : *f.layers->outline())
                once(once, n);
        } else {
            EXPECT_EQ(p.track->current, int(p.index)) << "a frame lost its layers";
        }
    }
    for (const LayerNode& n : s.layers.root().children) {
        once(once, n);
        const int t = a.trackOfLayer(n.props.id);
        ASSERT_TRUE(t >= 0 || a.tracks.empty());
        const bool copy = t >= 0 && a.tracks[std::size_t(t)].onBlock();
        EXPECT_EQ(copy, n.props.id.value() >= animation_ops::kFirstCopyId);
    }
    EXPECT_LT(s.layers.nextIdValue(), animation_ops::kFirstCopyId);
    EXPECT_TRUE(animation_ops::blocksUntouched(s));
    EXPECT_FALSE(animation_ops::pastFileLimits(a));
}

// Tracks, the lowest first: "Track 1" of six frames of 1, 2, 1, 3, 1, 1 beats, and "Track 2" of three of 2, 2, 3.
inline void drawTwoTracks(Document& doc) {
    drawFrames(doc, 6, 10);
    ASSERT_TRUE(doc.setFramesHold({1}, 2).ok());
    ASSERT_TRUE(doc.setFramesHold({3}, 3).ok());
    ASSERT_TRUE(doc.addTrack().ok());
    drawFrames(doc, 3, 40);
    ASSERT_TRUE(doc.setFramesHold({0, 1}, 2).ok());
    ASSERT_TRUE(doc.setFramesHold({2}, 3).ok());
}

// Two tracks with a composite of both, played two and a half times after the first frame of the lower, where the playhead is.
inline int drawWithComposite(Document& doc) {
    drawTwoTracks(doc);
    std::vector<animation_ops::FrameCell> cells = cellsOf(0, {1, 2, 3});
    cells.push_back({1, 1});
    const auto made = doc.makeComposite(cells, QStringLiteral("Walk"));
    EXPECT_TRUE(made.ok());
    const int id = made.ok() ? made.value() : 0;
    const int block = 1;  // after the first frame
    EXPECT_EQ(doc.animation().tracks[0].frames[block].composite, id);
    EXPECT_TRUE(doc.setFramesHold({block}, doc.animation().composite(id)->beats() * 5 / 2).ok());
    EXPECT_TRUE(doc.goToCell(0, 0).ok());
    return id;
}

}
