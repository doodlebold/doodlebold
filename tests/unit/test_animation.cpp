#include "IoTestSupport.h"
#include "core/animation/AnimationOps.h"
#include "core/animation/AnimationVideo.h"
#include "core/document/Clipboard.h"
#include "core/document/Document.h"
#include "core/io/DoodleFormat.h"
#include "core/io/FileLimits.h"
#include "core/io/ImageConvert.h"

#include <QBuffer>
#include <QJsonObject>
#include <QJsonDocument>
#include <QJsonArray>

#include <algorithm>
#include <functional>
#include <optional>
#include <stdexcept>

#include <gtest/gtest.h>

using namespace doodlebold;

namespace {

// Paints `color` over `area` of the current layer and records it as one undo step, as a brush stroke would.
void paint(Document& doc, const QRect& area, const QColor& color) {
    const LayerId id = doc.currentLayerId();
    auto target = doc.paintTarget(id);
    ASSERT_TRUE(target);
    TiledImage* image = target.value();
    TileMap before;
    const QRect tiles = image->tileRange(area);
    for (int ty = tiles.top(); ty <= tiles.bottom(); ++ty)
        for (int tx = tiles.left(); tx <= tiles.right(); ++tx)
            before[TileCoord{tx, ty}] = image->tileShared(tx, ty);
    image->fill(area, color);
    doc.notifyPixelsChanged(id, area);
    doc.commitPixelEdit(id, before, QStringLiteral("Paint"));
}

QRgb shown(Document& doc, int x, int y) {
    return doc.projection().pixel(x, y);
}

QByteArray saved(const DocumentContent& c) {
    QBuffer buf;
    buf.open(QIODevice::WriteOnly);
    EXPECT_TRUE(DoodleFormat().write(c, buf, {}).ok());
    return buf.data();
}

FileResult<LoadedDocument> parse(const QByteArray& bytes) {
    QBuffer buf;
    buf.setData(bytes);
    buf.open(QIODevice::ReadOnly);
    return DoodleFormat().read(buf);
}

std::vector<int> holds(const Animation& a) {
    std::vector<int> out;
    for (const AnimationFrame& f : a.track()->frames)
        out.push_back(f.hold);
    return out;
}

}

TEST(Animation, APictureIsOneFrameOfOneBeat) {
    Document doc(QSize(64, 64), Qt::white);
    EXPECT_EQ(doc.frameCount(), 1);
    EXPECT_EQ(doc.currentFrame(), 0);
    EXPECT_FALSE(doc.animation().isAnimation());
    EXPECT_EQ(doc.animation().totalBeats(), 1);
}

TEST(Animation, NewFrameIsEmptyAndCurrent) {
    Document doc(QSize(64, 64), Qt::white);
    paint(doc, QRect(0, 0, 10, 10), Qt::red);
    const QString name = doc.currentLayer()->props.name;
    auto added = doc.newFrame();
    ASSERT_TRUE(added);
    EXPECT_EQ(added.value(), 1);
    EXPECT_EQ(doc.frameCount(), 2);
    EXPECT_EQ(doc.currentFrame(), 1);
    ASSERT_NE(doc.currentLayer(), nullptr);
    EXPECT_EQ(doc.currentLayer()->props.name, name);
    EXPECT_TRUE(doc.currentLayer()->pixels.isEmpty());
    EXPECT_EQ(shown(doc, 5, 5), 0xffffffffu);
    ASSERT_TRUE(doc.goToFrame(0));
    EXPECT_EQ(shown(doc, 5, 5), QColor(Qt::red).rgba());
}

TEST(Animation, FramesKeepTheirPainting) {
    Document doc(QSize(64, 64), Qt::white);
    ASSERT_TRUE(doc.newFrame());
    paint(doc, QRect(0, 0, 10, 10), Qt::blue);
    ASSERT_TRUE(doc.goToFrame(0));
    EXPECT_EQ(shown(doc, 5, 5), 0xffffffffu);
    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(doc.currentFrame(), 1);
    EXPECT_EQ(shown(doc, 5, 5), 0xffffffffu);
    ASSERT_TRUE(doc.redo());
    EXPECT_EQ(shown(doc, 5, 5), QColor(Qt::blue).rgba());
}

TEST(Animation, HoldsSetTheBeatsOfEachFrame) {
    Document doc(QSize(32, 32), Qt::white);
    ASSERT_TRUE(doc.newFrame());
    ASSERT_TRUE(doc.newFrame());
    ASSERT_TRUE(doc.changeHold({0, 2}, +1));
    ASSERT_TRUE(doc.changeHold({2}, +1));
    EXPECT_EQ(holds(doc.animation()), (std::vector<int>{2, 1, 3}));
    EXPECT_EQ(doc.animation().totalBeats(), 6);
    EXPECT_EQ(doc.animation().startBeat(2), 3);
    EXPECT_EQ(doc.animation().frameAtBeat(1), 0);
    EXPECT_EQ(doc.animation().frameAtBeat(2), 1);
    EXPECT_EQ(doc.animation().frameAtBeat(5), 2);
    EXPECT_EQ(doc.animation().frameAtBeat(99), 2);
    const auto less = doc.changeHold({1}, -1);
    ASSERT_FALSE(less);
    EXPECT_EQ(less.error(), EditError::NoChange);
    ASSERT_TRUE(doc.setFrameHold(1, 4, 77));
    ASSERT_TRUE(doc.setFrameHold(1, 5, 77));
    EXPECT_EQ(doc.animation().track()->frames[1].hold, 5);
    ASSERT_TRUE(doc.undo());  // the drag was one step
    EXPECT_EQ(doc.animation().track()->frames[1].hold, 1);
}

TEST(Animation, DuplicateCopiesPainting) {
    Document doc(QSize(64, 64), Qt::white);
    paint(doc, QRect(0, 0, 10, 10), Qt::red);
    ASSERT_TRUE(doc.changeHold({0}, +2));
    auto copy = doc.duplicateFrames({0});
    ASSERT_TRUE(copy);
    EXPECT_EQ(copy.value(), 1);
    EXPECT_EQ(doc.currentFrame(), 1);
    EXPECT_EQ(doc.animation().track()->frames[1].hold, 3);
    EXPECT_EQ(shown(doc, 5, 5), QColor(Qt::red).rgba());
    // The copy is a layer of its own: painting it leaves the first frame alone.
    paint(doc, QRect(0, 0, 10, 10), Qt::green);
    ASSERT_TRUE(doc.goToFrame(0));
    EXPECT_EQ(shown(doc, 5, 5), QColor(Qt::red).rgba());
}

// Ctrl+C and Ctrl+V in the timeline: the copied frames keep their drawings and holds as they were copied, go after the frame
// named, and are layers of their own. One undo step.
TEST(Animation, PastedFramesAreCopies) {
    Document doc(QSize(64, 64), Qt::white);
    paint(doc, QRect(0, 0, 10, 10), Qt::red);
    ASSERT_TRUE(doc.changeHold({0}, +2));
    ASSERT_TRUE(doc.newFrame());
    paint(doc, QRect(0, 0, 10, 10), Qt::blue);
    const animation_ops::CopiedFrames copied = doc.copyFrames({0});
    ASSERT_EQ(copied.frames.size(), 1u);
    ASSERT_TRUE(doc.goToFrame(0));
    paint(doc, QRect(0, 0, 10, 10), Qt::black);
    const int steps = doc.undoStack()->count();
    const auto pasted = doc.pasteFrames(copied, 1);
    ASSERT_TRUE(pasted);
    EXPECT_EQ(pasted.value(), 2);
    EXPECT_EQ(doc.undoStack()->count(), steps + 1);
    EXPECT_EQ(doc.frameCount(), 3);
    EXPECT_EQ(doc.currentFrame(), 2);
    EXPECT_EQ(doc.animation().track()->frames[2].hold, 3);
    EXPECT_EQ(shown(doc, 5, 5), QColor(Qt::red).rgba());
    // A layer of its own: painting it leaves the frame it came from alone.
    paint(doc, QRect(0, 0, 10, 10), Qt::green);
    ASSERT_TRUE(doc.goToFrame(0));
    EXPECT_EQ(shown(doc, 5, 5), QColor(Qt::black).rgba());
    ASSERT_TRUE(doc.undo());  // the green
    ASSERT_TRUE(doc.undo());  // the paste
    EXPECT_EQ(doc.frameCount(), 2);
}

TEST(Animation, FramesArePastedOnlyWhereTheyFit) {
    Document doc(QSize(64, 64), Qt::white);
    ASSERT_TRUE(doc.newFrame());
    const animation_ops::CopiedFrames copied = doc.copyFrames({0, 1});
    EXPECT_EQ(doc.pasteFrames({}, 0).error(), EditError::NoSuchFrame);
    Document other(QSize(32, 32), Qt::white);
    EXPECT_EQ(other.pasteFrames(copied, 0).error(), EditError::SizeMismatch);
    Document same(QSize(64, 64), Qt::white);
    ASSERT_TRUE(same.pasteFrames(copied, 0));  // another canvas of the size
    EXPECT_EQ(same.frameCount(), 3);
    ASSERT_TRUE(doc.setTrackLocked(doc.currentTrack(), true));
    EXPECT_EQ(doc.pasteFrames(copied, 0).error(), EditError::TrackLocked);
}

TEST(Animation, DeleteKeepsOneFrame) {
    Document doc(QSize(32, 32), Qt::white);
    ASSERT_TRUE(doc.newFrame());
    ASSERT_TRUE(doc.newFrame());
    const int third = doc.animation().track()->frames[2].id;
    ASSERT_TRUE(doc.goToFrame(1));
    ASSERT_TRUE(doc.deleteFrames({1}));
    EXPECT_EQ(doc.frameCount(), 2);
    EXPECT_EQ(doc.animation().track()->frames[size_t(doc.currentFrame())].id, third);
    const auto all = doc.deleteFrames({0, 1});
    ASSERT_FALSE(all);
    EXPECT_EQ(all.error(), EditError::LastFrame);
}

TEST(Animation, MovingKeepsOrder) {
    Document doc(QSize(32, 32), Qt::white);
    for (int i = 0; i < 4; ++i)
        ASSERT_TRUE(doc.newFrame());
    std::vector<int> ids;
    for (const AnimationFrame& f : doc.animation().track()->frames)
        ids.push_back(f.id);
    ASSERT_TRUE(doc.goToFrame(1));
    ASSERT_TRUE(doc.moveFrames({1, 2}, 3));  // among the three that stay, after the third
    std::vector<int> now;
    for (const AnimationFrame& f : doc.animation().track()->frames)
        now.push_back(f.id);
    EXPECT_EQ(now, (std::vector<int>{ids[0], ids[3], ids[4], ids[1], ids[2]}));
    EXPECT_EQ(doc.currentFrame(), 3);
    EXPECT_EQ(doc.moveFrames({3, 4}, 3).error(), EditError::NoChange);
}

TEST(Animation, KeepOnlyThisFrameMakesAPictureAgain) {
    Document doc(QSize(64, 64), Qt::white);
    paint(doc, QRect(0, 0, 10, 10), Qt::red);
    ASSERT_TRUE(doc.newFrame());
    paint(doc, QRect(20, 20, 10, 10), Qt::blue);
    ASSERT_TRUE(doc.keepOnlyCurrentFrame());
    EXPECT_EQ(doc.frameCount(), 1);
    EXPECT_TRUE(doc.animation().tracks.empty());
    EXPECT_EQ(shown(doc, 25, 25), QColor(Qt::blue).rgba());
    EXPECT_EQ(shown(doc, 5, 5), 0xffffffffu);
    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(doc.frameCount(), 2);
}

// Past every track's end nothing shows, so there is no layer to keep: a canvas without one could never be saved.
TEST(Animation, KeepOnlyNothingIsRefused) {
    constexpr int kPastEveryEnd = 5;
    Document doc(QSize(32, 32), Qt::white);
    ASSERT_TRUE(doc.newFrame());
    ASSERT_TRUE(doc.goToBeat(kPastEveryEnd));
    EXPECT_EQ(doc.keepOnlyCurrentFrame().error(), EditError::LastLayer);
    EXPECT_EQ(doc.frameCount(), 2);
    doodlebold::testing::expectSavesSafely(doc.content());
}

TEST(Animation, OnionSkinsAreDisplayOnly) {
    Document doc(QSize(64, 64), Qt::white);
    paint(doc, QRect(0, 0, 10, 10), Qt::black);
    ASSERT_TRUE(doc.newFrame());
    EXPECT_TRUE(doc.hasUnderlay());
    EXPECT_EQ(shown(doc, 5, 5), 0xffffffffu);  // the projection, which tools read, has no onion skin
    const QRgb onion = doc.displayImage().pixel(5, 5);
    EXPECT_NE(onion, 0xffffffffu);
    EXPECT_GT(qRed(onion), qBlue(onion));  // the frame before is tinted red
    TimelineView off = doc.animation().view;
    off.onionSkin = false;
    doc.setTimelineView(off);
    EXPECT_FALSE(doc.hasUnderlay());
    EXPECT_EQ(doc.displayImage().pixel(5, 5), 0xffffffffu);
}

TEST(Animation, FollowVideoGrowsFrames) {
    Document doc(QSize(32, 32), Qt::white);
    animation_ops::PictureTrack spec;
    spec.name = QStringLiteral("walk");
    spec.pictureName = QStringLiteral("walk.mp4");
    spec.pictures = 30;  // two seconds at 15 a second
    spec.follow = true;
    spec.fps = 15;
    ASSERT_TRUE(doc.addPictureTrack(spec, [](int) { return QImage(); }));
    EXPECT_EQ(doc.frameCount(), 30);  // the drawings' track, still current, grew to the video's end
    EXPECT_DOUBLE_EQ(doc.animation().fps, 15.0);
    EXPECT_EQ(doc.currentFrame(), 0);
    EXPECT_EQ(doc.animation().tracks.front().frameCount(), 30);  // the video's own
}

// Every 3rd picture of 25 beats: 9 frames held 3 beats each, the last 1, so the track covers the beats every picture would; the
// drawings grow to them, the rate stays, and the sound keeps its place and length.
TEST(Animation, ThirdsHoldThreeBeats) {
    Document doc(QSize(32, 32), Qt::white);
    animation_ops::PictureTrack spec;
    spec.name = QStringLiteral("walk");
    spec.pictureName = QStringLiteral("walk.mp4");
    spec.pictures = 9;
    spec.step = 3;
    spec.beats = 25;  // 2.1 s at 12 a second
    spec.follow = true;
    spec.fps = 12;
    SoundClip sound;
    sound.name = QStringLiteral("walk.wav");
    sound.data = std::make_shared<const QByteArray>("RIFF");
    sound.seconds = 2.1;
    spec.sound = sound;
    ASSERT_TRUE(doc.addPictureTrack(spec, [](int) { return QImage(); }));
    const auto& tracks = doc.animation().tracks;
    const auto walk = std::ranges::find_if(tracks, [](const AnimationTrack& t) { return t.name == QStringLiteral("walk"); });
    ASSERT_NE(walk, tracks.end());  // over the sound's own track, the lowest
    const AnimationTrack& video = *walk;
    ASSERT_EQ(video.frameCount(), 9);
    for (int i = 0; i < 8; ++i)
        EXPECT_EQ(video.holdOf(i), 3) << "frame " << i;
    EXPECT_EQ(video.holdOf(8), 1);
    EXPECT_EQ(video.totalBeats(), 25);
    EXPECT_EQ(doc.frameCount(), 25);  // the drawings' track grew to the same beats
    EXPECT_DOUBLE_EQ(doc.animation().fps, 12.0);
    ASSERT_EQ(doc.animation().sounds.size(), 1u);
    EXPECT_EQ(doc.animation().sounds.front().startBeat, 0);
    EXPECT_DOUBLE_EQ(doc.animation().sounds.front().seconds, 2.1);
}

// An imported sound goes on a track of its own, at the bottom, as a video does.
TEST(Animation, SoundGetsItsOwnTrack) {
    Document doc(QSize(32, 32), Qt::white);
    SoundClip a;
    a.name = QStringLiteral("a.wav");
    a.data = std::make_shared<const QByteArray>("RIFF");
    a.seconds = 1.0;
    auto first = doc.addSound(a);
    ASSERT_TRUE(first);
    SoundClip b = a;
    b.name = QStringLiteral("b.wav");
    b.startBeat = 6;
    auto second = doc.addSound(b);
    ASSERT_TRUE(second);
    const Animation& anim = doc.animation();
    ASSERT_EQ(anim.trackCount(), 3);  // the frames track and two sound tracks under it, the newer at the bottom
    EXPECT_EQ(anim.tracks[2].kind, TrackKind::Frames);
    EXPECT_EQ(anim.indexOfTrack(anim.sounds[0].track), 1);
    EXPECT_EQ(anim.indexOfTrack(anim.sounds[1].track), 0);
    EXPECT_EQ(anim.tracks[1].kind, TrackKind::Sound);
    EXPECT_EQ(anim.tracks[0].name, QStringLiteral("b.wav"));
    EXPECT_EQ(doc.currentTrack(), 2);  // the current track stays the frames one
    ASSERT_TRUE(doc.removeSound(first.value()));
    EXPECT_EQ(doc.animation().sounds.size(), 1u);
    EXPECT_EQ(doc.animation().trackCount(), 3);  // its track stays, empty, until deleted
}

namespace {

SoundClip oneSecond(const char* name) {
    SoundClip c;
    c.name = QString::fromLatin1(name);
    c.data = std::make_shared<const QByteArray>("RIFF");
    c.seconds = 1.0;
    return c;
}

const SoundClip& clipOf(const Document& doc, int id) {
    for (const SoundClip& c : doc.animation().sounds)
        if (c.id == id)
            return c;
    throw std::out_of_range("no such clip");
}

}

// The report: a clip could be dragged over another one, and down and down without end.
// The reports: a clip could be dragged over another one; dragged upwards its track vanished while it still played.
TEST(Animation, SoundClipsNeverOverlap) {
    Document doc(QSize(32, 32), Qt::white);
    const int a = doc.addSound(oneSecond("a.wav")).value();  // beats 0 … 12 at 12 fps
    SoundClip later = oneSecond("b.wav");
    later.startBeat = 30;
    const int b = doc.addSound(later).value();
    const int trackA = clipOf(doc, a).track;
    const int trackB = clipOf(doc, b).track;
    // Onto the other track where it doesn't fit as dropped (a report: it jumped out of sight): it stays on its own.
    ASSERT_TRUE(doc.moveSound(b, 4, trackA));
    EXPECT_EQ(clipOf(doc, b).track, trackB);
    EXPECT_EQ(clipOf(doc, b).startBeat, 4);
    // Where it fits, it goes onto it.
    ASSERT_TRUE(doc.moveSound(b, 20, trackA));
    EXPECT_EQ(clipOf(doc, b).track, trackA);
    // Along its track onto the middle of the first clip: it goes right after it, the nearer free place.
    ASSERT_TRUE(doc.moveSound(b, 6, trackA));
    EXPECT_EQ(clipOf(doc, b).startBeat, 12);
    // Just past the start of the first one: right before it has no room (it would start before 0), so after it again.
    EXPECT_FALSE(doc.moveSound(b, 1, trackA));
    // Over a frames track (upwards past the frames), it stays on its own sound track.
    const int framesTrack = doc.animation().tracks.back().id;
    ASSERT_TRUE(doc.moveSound(b, 40, framesTrack));
    EXPECT_EQ(clipOf(doc, b).track, trackA);
    EXPECT_EQ(clipOf(doc, b).startBeat, 40);
    EXPECT_EQ(doc.animation().tracks.back().kind, TrackKind::Frames);
}

// Several clips chosen at once move together, and never onto another clip.
TEST(Animation, ClipsMoveTogether) {
    Document doc(QSize(32, 32), Qt::white);
    const int a = doc.addSound(oneSecond("a.wav")).value();  // beats 0 … 12 at 12 fps
    SoundClip later = oneSecond("b.wav");
    later.startBeat = 30;
    const int b = doc.addSound(later).value();
    SoundClip last = oneSecond("c.wav");
    last.startBeat = 60;
    const int c = doc.addSound(last).value();
    const int trackA = clipOf(doc, a).track, trackB = clipOf(doc, b).track, trackC = clipOf(doc, c).track;
    const int steps = doc.undoStack()->count();
    // a and b on along their tracks, and b onto a's: one undo step.
    ASSERT_TRUE(doc.placeSounds({{a, 5, trackA}, {b, 35, trackA}}));
    EXPECT_EQ(clipOf(doc, a).startBeat, 5);
    EXPECT_EQ(clipOf(doc, b).startBeat, 35);
    EXPECT_EQ(clipOf(doc, b).track, trackA);
    EXPECT_EQ(doc.undoStack()->count(), steps + 1);
    // Where any would overlap a clip, none moves: c is at 60 on its own track.
    EXPECT_FALSE(doc.placeSounds({{a, 55, trackC}, {b, 80, trackA}}));
    // Nor onto each other, before the first beat, or off the sound tracks.
    EXPECT_FALSE(doc.placeSounds({{a, 30, trackA}, {b, 35, trackA}}));
    EXPECT_FALSE(doc.placeSounds({{a, -1, trackA}, {b, 35, trackA}}));
    EXPECT_FALSE(doc.placeSounds({{a, 5, doc.animation().tracks.back().id}}));
    EXPECT_EQ(clipOf(doc, a).startBeat, 5);
    EXPECT_EQ(clipOf(doc, a).track, trackA);
    // Into a free place on c's track, both of them.
    ASSERT_TRUE(doc.placeSounds({{a, 20, trackC}, {b, 40, trackC}}));
    EXPECT_EQ(clipOf(doc, a).track, trackC);
    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(clipOf(doc, a).track, trackA);
    EXPECT_EQ(clipOf(doc, b).startBeat, 35);
    // Not off or onto a locked track.
    ASSERT_TRUE(doc.setTrackLocked(doc.animation().indexOfTrack(trackB), true));
    EXPECT_FALSE(doc.placeSounds({{a, 5, trackB}}));
    // Removed together, one undo step; with one on a locked track, none goes.
    ASSERT_TRUE(doc.removeSounds({a, b}));
    EXPECT_EQ(doc.animation().sounds.size(), 1u);
    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(doc.animation().sounds.size(), 3u);
    ASSERT_TRUE(doc.setTrackLocked(doc.animation().indexOfTrack(trackA), true));
    EXPECT_FALSE(doc.removeSounds({a, c}));
    EXPECT_EQ(doc.animation().sounds.size(), 3u);
}

TEST(Animation, ASoundClipIsTrimmedAtEitherEnd) {
    Document doc(QSize(32, 32), Qt::white);
    SoundClip clip = oneSecond("a.wav");
    clip.seconds = 4.0;
    const int id = doc.addSound(clip).value();
    // Two beats off the start: the rest of the sound stays where it was under the frames.
    ASSERT_TRUE(doc.trimSound(id, 2, 2.0 / 12.0, 0.0));
    EXPECT_EQ(clipOf(doc, id).startBeat, 2);
    EXPECT_NEAR(clipOf(doc, id).playedSeconds(), 4.0 - 2.0 / 12.0, 1e-9);
    ASSERT_TRUE(doc.trimSound(id, 2, 2.0 / 12.0, 1.5));
    EXPECT_NEAR(clipOf(doc, id).endSeconds(12.0), 2.5, 1e-9);
    // Less than a beat left to play, or a trim that would overlap a neighbour, is refused.
    EXPECT_FALSE(doc.trimSound(id, 2, 2.0, 1.99));
    SoundClip next = oneSecond("b.wav");
    next.startBeat = 31;
    const int other = doc.addSound(next).value();
    ASSERT_TRUE(doc.moveSound(other, 31, clipOf(doc, id).track));  // ends at beat 30: it fits after it
    ASSERT_EQ(clipOf(doc, other).track, clipOf(doc, id).track);
    EXPECT_FALSE(doc.trimSound(id, 2, 2.0 / 12.0, 0.0));  // its end would reach beat 48, over the clip at 31
    // A changed frame rate keeps beats, so a clip that comes to overlap another moves to a new sound track.
    ASSERT_TRUE(doc.setPlayback(24, true));
    EXPECT_NE(clipOf(doc, id).track, clipOf(doc, other).track);
}

TEST(Animation, HoldForSetsExactBeats) {
    Document doc(QSize(32, 32), Qt::white);
    ASSERT_TRUE(doc.newFrame());
    ASSERT_TRUE(doc.newFrame());
    ASSERT_TRUE(doc.setFramesHold({0, 2}, 7));
    EXPECT_EQ(holds(doc.animation()), (std::vector<int>{7, 1, 7}));
    EXPECT_FALSE(doc.setFramesHold({0, 2}, 7));
    ASSERT_TRUE(doc.setFramesHold({1}, 5000));
    EXPECT_EQ(doc.animation().holdOf(1), AnimationFrame::kMaxHold);
    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(holds(doc.animation()), (std::vector<int>{7, 1, 7}));
}

TEST(Animation, CanvasEditsChangeEveryFrame) {
    Document doc(QSize(64, 32), Qt::white);
    paint(doc, QRect(0, 0, 8, 8), Qt::red);
    ASSERT_TRUE(doc.duplicateFrames({0}));
    ASSERT_TRUE(doc.rotateCanvas(true));
    EXPECT_EQ(doc.size(), QSize(32, 64));
    ASSERT_TRUE(doc.goToFrame(0));
    EXPECT_EQ(doc.framePicture(1).pixel(28, 4), QColor(Qt::red).rgba());
    EXPECT_EQ(shown(doc, 28, 4), QColor(Qt::red).rgba());
}

TEST(AnimationFile, FramesAndSoundsSurviveSaving) {
    const doodlebold::testing::EarlierTileCodecs earlier;  // an earlier version's files
    Document doc(QSize(64, 64), Qt::white);
    const LayerId sky = doc.currentLayerId();
    paint(doc, QRect(0, 0, 64, 64), Qt::cyan);
    ASSERT_TRUE(doc.addLayer());
    paint(doc, QRect(0, 0, 8, 8), Qt::red);
    ASSERT_TRUE(doc.newFrame());
    paint(doc, QRect(30, 30, 8, 8), Qt::blue);
    ASSERT_TRUE(doc.changeHold({1}, +2));
    ASSERT_TRUE(doc.setPlayback(24, false));
    SoundClip clip;
    clip.name = QStringLiteral("a.wav");
    clip.data = std::make_shared<const QByteArray>(QByteArray("RIFF\0\0\0\0WAVE", 12));
    clip.seconds = 0.5;
    clip.startBeat = 3;
    ASSERT_TRUE(doc.addSound(clip));
    ASSERT_TRUE(doc.goToFrame(0));

    const QByteArray bytes = saved(doc.content());
    EXPECT_EQ(quint8(bytes[8]), DoodleFormat::kAnimationVersion);
    auto loaded = parse(bytes);
    ASSERT_TRUE(loaded) << loaded.error().detail.toStdString();
    doodlebold::testing::expectSavesSafely(loaded.value().content);
    Document back(loaded.value().content);
    const Animation& a = back.animation();
    ASSERT_EQ(back.frameCount(), 2);
    EXPECT_EQ(back.currentFrame(), 0);
    EXPECT_EQ(holds(a), (std::vector<int>{1, 3}));
    EXPECT_EQ(a.trackOfLayer(sky), a.currentTrack);
    EXPECT_DOUBLE_EQ(a.fps, 24.0);
    EXPECT_FALSE(a.loop);
    ASSERT_EQ(a.sounds.size(), 1u);
    EXPECT_EQ(a.sounds[0].name, clip.name);
    EXPECT_EQ(*a.sounds[0].data, *clip.data);
    EXPECT_EQ(a.sounds[0].startBeat, 3);
    EXPECT_EQ(back.projection().pixel(4, 4), QColor(Qt::red).rgba());
    EXPECT_EQ(back.framePicture(1).pixel(34, 34), QColor(Qt::blue).rgba());
    EXPECT_EQ(back.framePicture(1).pixel(4, 4), QColor(Qt::white).rgba());  // the sky is the first frame's own
    ASSERT_TRUE(back.goToFrame(1));
    EXPECT_EQ(back.projection().pixel(34, 34), QColor(Qt::blue).rgba());
}

TEST(AnimationFile, PictureKeepsOldVersion) {
    const doodlebold::testing::EarlierTileCodecs earlier;  // an earlier version's files
    Document doc(QSize(32, 32), Qt::white);
    paint(doc, QRect(0, 0, 8, 8), Qt::red);
    const QByteArray bytes = saved(doc.content());
    EXPECT_EQ(quint8(bytes[8]), DoodleFormat::kVersion);
    auto loaded = parse(bytes);
    ASSERT_TRUE(loaded);
    EXPECT_TRUE(loaded.value().content.state.animation.tracks.empty());
}

TEST(AnimationFile, AFileThatLosesASoundIsRefused) {
    Document doc(QSize(32, 32), Qt::white);
    SoundClip clip;
    clip.name = QStringLiteral("a.wav");
    clip.data = std::make_shared<const QByteArray>("x");
    ASSERT_TRUE(doc.addSound(clip));
    DocumentContent c = doc.content();
    QByteArray bytes = saved(c);
    const auto at = bytes.indexOf("SOND");
    ASSERT_GT(at, 0);
    bytes[at] = 'X';
    EXPECT_FALSE(parse(bytes));
}

TEST(AnimationFile, TrimsAndAnOpenTimelineSurviveSaving) {
    Document doc(QSize(32, 32), Qt::white);
    ASSERT_TRUE(doc.newFrame());
    SoundClip clip = oneSecond("a.wav");
    clip.seconds = 3.0;
    const int id = doc.addSound(clip).value();
    ASSERT_TRUE(doc.trimSound(id, 1, 1.0 / 12.0, 0.75));
    TimelineView view = doc.animation().view;
    view.timelineShown = true;
    doc.setTimelineView(view);
    auto loaded = parse(saved(doc.content()));
    ASSERT_TRUE(loaded) << loaded.error().detail.toStdString();
    const Animation& a = loaded.value().content.state.animation;
    ASSERT_EQ(a.sounds.size(), 1u);
    EXPECT_DOUBLE_EQ(a.sounds[0].trimStart, 1.0 / 12.0);
    EXPECT_DOUBLE_EQ(a.sounds[0].trimEnd, 0.75);
    EXPECT_TRUE(a.view.timelineShown);
    view.timelineShown = false;
    doc.setTimelineView(view);
    EXPECT_FALSE(parse(saved(doc.content())).value().content.state.animation.view.timelineShown);
}

namespace {

int topLevelCount(const Document& doc) {
    return static_cast<int>(doc.state().layers.root().children.size());
}

// Two tracks: the first with a red frame and a green one, the second (over it, current) with one frame of two beats, blue in a
// corner, so it shows over both; the playhead on beat 1, the green frame.
void twoTracks(Document& doc) {
    paint(doc, QRect(0, 0, 32, 32), Qt::red);
    ASSERT_TRUE(doc.newFrame());
    paint(doc, QRect(0, 0, 32, 32), Qt::green);
    ASSERT_TRUE(doc.addTrack());  // one frame of one beat, the playhead at beat 0
    paint(doc, QRect(0, 0, 8, 8), Qt::blue);
    ASSERT_TRUE(doc.setFrameHold(0, 2));
    ASSERT_TRUE(doc.goToBeat(1));
}

}

// An upper track draws over a lower one. Past its end a track shows nothing (AnimationTrack::showsAt): the canvas and export at a
// beat past it hold only the other tracks.
TEST(AnimationTracks, UpperTrackDrawsOver) {
    Document doc(QSize(32, 32), Qt::white);
    twoTracks(doc);
    const Animation& a = doc.animation();
    ASSERT_EQ(a.trackCount(), 2);
    EXPECT_EQ(doc.currentTrack(), 1);
    EXPECT_EQ(a.tracks[1].name, QStringLiteral("Track 2"));
    EXPECT_EQ(shown(doc, 0, 0), QColor(Qt::blue).rgba());
    EXPECT_EQ(shown(doc, 20, 20), QColor(Qt::green).rgba());
    EXPECT_EQ(topLevelCount(doc), 2);  // one layer of each track's frame at the playhead
    ASSERT_TRUE(doc.goToBeat(0));
    EXPECT_EQ(shown(doc, 20, 20), QColor(Qt::red).rgba());
    EXPECT_EQ(shown(doc, 0, 0), QColor(Qt::blue).rgba());
    EXPECT_EQ(a.totalBeats(), 2);
    // The upper track's frame one beat again: at beat 1 it has ended, and shows nothing there.
    ASSERT_TRUE(doc.setFrameHold(0, 1));
    EXPECT_TRUE(a.tracks[1].showsAt(0));
    EXPECT_FALSE(a.tracks[1].showsAt(1));
    EXPECT_EQ(animation_ops::exportedBeat(doc.state(), 1).pixel(0, 0), QColor(Qt::green).rgba());
    ASSERT_TRUE(doc.goToCell(0, 1));  // the lower track's green frame, at beat 1
    EXPECT_EQ(doc.beat(), 1);
    EXPECT_EQ(shown(doc, 0, 0), QColor(Qt::green).rgba());
    EXPECT_EQ(topLevelCount(doc), 1);  // only the lower track's layer in the stack
    EXPECT_EQ(doc.displayImage().pixel(0, 0), QColor(Qt::green).rgba());
}

namespace {

// The owner's case: Track 2 has three frames; Track 1 under it and Track 3 over it one frame each, of one beat. Track 1 red all
// over, Track 2 green in a corner, Track 3 blue in another.
void threeTracks(Document& doc) {
    paint(doc, QRect(0, 0, 32, 32), Qt::red);
    ASSERT_TRUE(doc.addTrack());
    paint(doc, QRect(0, 0, 8, 8), Qt::green);
    ASSERT_TRUE(doc.newFrame());
    paint(doc, QRect(0, 0, 8, 8), Qt::green);
    ASSERT_TRUE(doc.newFrame());
    paint(doc, QRect(0, 0, 8, 8), Qt::green);
    ASSERT_TRUE(doc.addTrack());  // the third, at beat 0
    paint(doc, QRect(24, 24, 8, 8), Qt::blue);
}

}

// The owner's report: at beat 3 (the third beat, 2 from 0) only Track 2 has a frame, and only it shows, on the canvas, in export, in
// a frame picture and in the frames read ahead; Tracks 1 and 3 have ended.
TEST(AnimationTracks, EndedTracksShowNothing) {
    Document doc(QSize(32, 32), Qt::white);
    threeTracks(doc);
    ASSERT_EQ(doc.animation().trackCount(), 3);
    ASSERT_TRUE(doc.goToCell(1, 2));  // Track 2's third frame
    EXPECT_EQ(doc.beat(), 2);
    EXPECT_EQ(doc.displayImage().pixel(2, 2), QColor(Qt::green).rgba());
    EXPECT_EQ(doc.displayImage().pixel(20, 20), QColor(Qt::white).rgba());  // no red: Track 1 has ended
    EXPECT_EQ(doc.displayImage().pixel(28, 28), QColor(Qt::white).rgba());  // no blue: Track 3 has ended
    EXPECT_EQ(topLevelCount(doc), 1);
    const QImage exported = animation_ops::exportedBeat(doc.state(), 2);
    EXPECT_EQ(exported.pixel(20, 20), QColor(Qt::white).rgba());
    EXPECT_EQ(exported.pixel(28, 28), QColor(Qt::white).rgba());
    EXPECT_EQ(doc.framePicture(2).pixel(28, 28), QColor(Qt::white).rgba());
    EXPECT_TRUE(animation_ops::handlesAt(doc.state(), 2).empty());  // nothing to read but Track 2's frame, in the stack
    // At beat 0 all three show.
    EXPECT_EQ(animation_ops::exportedBeat(doc.state(), 0).pixel(28, 28), QColor(Qt::blue).rgba());
    EXPECT_EQ(animation_ops::exportedBeat(doc.state(), 0).pixel(20, 20), QColor(Qt::red).rgba());
}

// A Hold Always last frame reaches the timeline's end: its track shows at every beat, however long the others grow.
TEST(AnimationTracks, AHoldAlwaysFrameShowsToTheEnd) {
    Document doc(QSize(32, 32), Qt::white);
    threeTracks(doc);
    ASSERT_TRUE(doc.goToCell(0, 0));
    ASSERT_TRUE(doc.setHoldAlways(0, true));  // Track 1's red frame
    const AnimationTrack& t = doc.animation().tracks[0];
    EXPECT_TRUE(t.showsAt(2));
    EXPECT_FALSE(doc.animation().tracks[2].showsAt(2));  // Track 3's plain frame of one beat
    EXPECT_EQ(animation_ops::exportedBeat(doc.state(), 2).pixel(20, 20), QColor(Qt::red).rgba());
    EXPECT_EQ(doc.animation().totalBeats(), 3);
}

// Choosing a track ended at the playhead selects its last frame and moves the playhead to its start; a stroke or New Layer on a
// current track that has ended does the same (Document::showCurrentTrack). No frame is made.
TEST(AnimationTracks, EndedTrackGoesToLast) {
    Document doc(QSize(32, 32), Qt::white);
    threeTracks(doc);
    ASSERT_TRUE(doc.goToCell(1, 2));
    ASSERT_EQ(doc.beat(), 2);
    ASSERT_TRUE(doc.goToCell(2, doc.animation().tracks[2].frameAtBeat(doc.beat())));  // as a click on Track 3's header does
    EXPECT_EQ(doc.currentTrack(), 2);
    EXPECT_EQ(doc.beat(), 0);
    EXPECT_EQ(doc.animation().tracks[2].frameCount(), 1);
    // A current track that has ended (the playhead moved on along another track's frames): New Layer brings it back.
    ASSERT_TRUE(doc.goToBeat(2));
    EXPECT_FALSE(doc.animation().track()->showsAt(doc.beat()));
    EXPECT_TRUE(doc.showCurrentTrack());
    EXPECT_EQ(doc.beat(), 0);
    EXPECT_FALSE(doc.showCurrentTrack());  // it shows now: nothing to do
    ASSERT_TRUE(doc.goToBeat(2));
    ASSERT_TRUE(doc.addLayer());
    EXPECT_EQ(doc.beat(), 0);
    EXPECT_EQ(doc.animation().trackOfLayer(doc.currentLayerId()), 2);
}

namespace {

// threeTracks with Track 1 current and the playhead at beat 2, where it has ended: the current layer stands in from Track 2.
void endedCurrentTrack(Document& doc) {
    threeTracks(doc);
    ASSERT_TRUE(doc.goToCell(1, 2));
    ASSERT_TRUE(doc.goToCell(0, 0));  // back to beat 0, Track 1's frame
    ASSERT_TRUE(doc.goToBeat(2));
    ASSERT_EQ(doc.currentTrack(), 0);
    ASSERT_FALSE(doc.animation().track()->showsAt(2));
    ASSERT_NE(doc.animation().trackOfLayer(doc.currentLayerId()), 0);  // another track's layer stands in
}

// Track 2's third frame's pixel at (x, y), read from its frame wherever it is.
QRgb track2Pixel(const Document& doc, int x, int y) {
    const auto own = animation_ops::ownLayers(doc.state(), 1, 2);
    EXPECT_FALSE(own.nodes.empty());
    return own.nodes.empty() ? 0 : own.nodes.front()->pixels.toImage().pixel(x, y);
}

}

// No edit reaches another track's layer: on a current track ended at the playhead, a fill, a paste, Clear and a transform each move
// the playhead back to its last frame and change that frame alone (Document::reachLayer).
TEST(AnimationTracks, EndedTrackEditsGoBack) {
    {
        Document doc(QSize(32, 32), Qt::white);
        endedCurrentTrack(doc);
        const QRgb before = track2Pixel(doc, 20, 20);
        ASSERT_TRUE(doc.fillLayer(doc.currentLayerId(), Qt::yellow));
        EXPECT_EQ(doc.beat(), 0);
        EXPECT_EQ(doc.animation().trackOfLayer(doc.currentLayerId()), 0);
        EXPECT_EQ(animation_ops::exportedBeat(doc.state(), 0).pixel(20, 20), QColor(Qt::yellow).rgba());
        EXPECT_EQ(track2Pixel(doc, 20, 20), before);
    }
    {
        Document doc(QSize(32, 32), Qt::white);
        endedCurrentTrack(doc);
        QImage picture(4, 4, QImage::Format_RGBA8888);
        picture.fill(Qt::yellow);
        const auto pasted = doc.paste(ClipboardImage{picture, QPoint(0, 0), {}}, false);
        ASSERT_TRUE(pasted);
        EXPECT_EQ(doc.beat(), 0);
        EXPECT_EQ(doc.animation().trackOfLayer(pasted.value()), 0);
    }
    {
        Document doc(QSize(32, 32), Qt::white);
        endedCurrentTrack(doc);
        const QRgb before = track2Pixel(doc, 2, 2);
        ASSERT_TRUE(doc.clearLayer(doc.currentLayerId()));
        EXPECT_EQ(doc.beat(), 0);
        EXPECT_EQ(animation_ops::exportedBeat(doc.state(), 0).pixel(20, 20), QColor(Qt::white).rgba());  // Track 1's red cleared
        EXPECT_EQ(track2Pixel(doc, 2, 2), before);
    }
    {
        Document doc(QSize(32, 32), Qt::white);
        endedCurrentTrack(doc);
        const QRgb before = track2Pixel(doc, 2, 2);
        ASSERT_TRUE(doc.transformLayer(doc.currentLayerId(), transform::Quad::of(QRectF(0, 0, 16, 16)), transform::Interpolation::Bilinear));
        EXPECT_EQ(doc.beat(), 0);
        EXPECT_EQ(animation_ops::exportedBeat(doc.state(), 0).pixel(20, 20), QColor(Qt::white).rgba());  // red shrunk to a corner
        EXPECT_EQ(track2Pixel(doc, 2, 2), before);
    }
}

// + Track makes one frame of one beat at beat 0 and goes there. New Frame on a track ended at the playhead puts the frame after
// its last one, holding through the playhead, which stays; on a track that hasn't ended there it goes after the frame there.
TEST(AnimationTracks, NewTrackAndNewFramePastATracksEnd) {
    Document doc(QSize(32, 32), Qt::white);
    threeTracks(doc);
    ASSERT_TRUE(doc.goToCell(1, 2));
    ASSERT_TRUE(doc.addTrack());
    EXPECT_EQ(doc.beat(), 0);
    EXPECT_EQ(doc.animation().track()->frameCount(), 1);
    EXPECT_EQ(doc.animation().track()->holdOf(0), 1);
    ASSERT_TRUE(doc.goToCell(1, 2));  // beat 2
    ASSERT_TRUE(doc.goToCell(0, 0));  // Track 1, ended at beat 2: the playhead goes back to 0
    ASSERT_TRUE(doc.goToBeat(2));
    ASSERT_FALSE(doc.animation().track()->showsAt(2));
    const auto added = doc.newFrame();
    ASSERT_TRUE(added);
    EXPECT_EQ(added.value(), 1);
    EXPECT_EQ(doc.beat(), 2);  // stays
    EXPECT_EQ(doc.animation().track()->holdOf(1), 2);  // beats 1 and 2: through the playhead
    EXPECT_TRUE(doc.animation().track()->showsAt(2));
    ASSERT_TRUE(doc.goToBeat(1));
    ASSERT_TRUE(doc.newFrame());  // shown there: after the frame at the playhead (beats 1 and 2), as before
    EXPECT_EQ(doc.beat(), 3);
}

// Onion skins: none for a current track ended at the playhead. And with the longest track hidden, a beat where no shown track has a
// frame shows the paper alone.
TEST(AnimationTracks, NothingShownNoOnion) {
    Document doc(QSize(32, 32), Qt::white);
    threeTracks(doc);
    TimelineView view = doc.animation().view;
    view.onionSkin = true;
    doc.setTimelineView(view);
    ASSERT_TRUE(doc.goToCell(1, 2));
    ASSERT_TRUE(doc.goToCell(1, 1));
    ASSERT_TRUE(doc.goToCell(0, 0));
    ASSERT_TRUE(doc.goToBeat(2));  // Track 1 current, ended
    EXPECT_TRUE(animation_ops::onionSkins(doc.state()).empty());
    ASSERT_TRUE(doc.setTrackHidden(1, true));  // the longest track hidden: nothing shows at beat 2
    EXPECT_EQ(topLevelCount(doc), 0);
    EXPECT_EQ(doc.displayImage().pixel(2, 2), QColor(Qt::white).rgba());
}

// Saved with the playhead past a track's end, the file keeps that track's last frame in the stack, as 0.1.4 reads it; opened, the
// track has ended again, its frame whole.
TEST(AnimationFile, EndedTrackRoundTrips) {
    Document doc(QSize(32, 32), Qt::white);
    threeTracks(doc);
    ASSERT_TRUE(doc.goToCell(1, 2));
    ASSERT_TRUE(animation_ops::hasEndedTracks(doc.state()));
    auto loaded = parse(saved(doc.content()));
    ASSERT_TRUE(loaded) << loaded.error().detail.toStdString();
    doodlebold::testing::expectSavesSafely(loaded.value().content);
    Document back(loaded.value().content);
    EXPECT_EQ(back.beat(), 2);
    EXPECT_EQ(back.displayImage().pixel(20, 20), QColor(Qt::white).rgba());  // Track 1 ended
    EXPECT_EQ(animation_ops::exportedBeat(back.state(), 0).pixel(20, 20), QColor(Qt::red).rgba());  // its frame whole
    EXPECT_EQ(animation_ops::exportedBeat(back.state(), 0).pixel(28, 28), QColor(Qt::blue).rgba());
}

// The playhead past the end of every track, the stack empty: the file names the current track's layer as the current one, so it
// opens again, and the playhead stays where it was.
TEST(AnimationFile, SavesPastEveryTracksEnd) {
    Document doc(QSize(32, 32), Qt::white);
    threeTracks(doc);
    const LayerId top = doc.currentLayerId();
    ASSERT_TRUE(doc.goToBeat(3));
    ASSERT_EQ(topLevelCount(doc), 0);
    doodlebold::testing::expectSavesSafely(doc.content());
    auto loaded = parse(saved(doc.content()));
    ASSERT_TRUE(loaded) << loaded.error().detail.toStdString();
    Document back(loaded.value().content);
    EXPECT_EQ(back.beat(), 3);
    EXPECT_EQ(topLevelCount(back), 0);
    ASSERT_TRUE(back.goToBeat(0));
    EXPECT_EQ(back.currentLayerId(), top);
}

// The chosen track hidden or ended, so that another track's layer is the current one: it is the one in use there, not the top one,
// which nothing had noted: the file then read back with another layer in use than was written, and every save was refused.
TEST(AnimationFile, SavesWithLowerLayerInUse) {
    constexpr int kPastTrack2 = 2, kPastEveryEnd = 9;
    for (const bool hidden : {false, true})
        for (const int beat : {kPastTrack2, kPastEveryEnd}) {
            SCOPED_TRACE(::testing::Message() << (hidden ? "hidden" : "ended") << " at beat " << beat);
            Document doc(QSize(32, 32), Qt::white);
            const LayerId low = doc.currentLayerId();
            ASSERT_TRUE(doc.addLayer());
            doc.setCurrentLayer(low);
            ASSERT_TRUE(doc.addTrack());
            ASSERT_TRUE(doc.goToCell(0, 0));
            ASSERT_TRUE(doc.setFrameHold(0, 4));
            ASSERT_TRUE(doc.setTrackHidden(1, hidden) || !hidden);
            ASSERT_TRUE(doc.goToCell(1, 0));
            ASSERT_TRUE(doc.goToBeat(beat));
            EXPECT_EQ(doc.currentLayerId(), beat == kPastTrack2 ? low : kNoLayer);
            doodlebold::testing::expectSavesSafely(doc.content());
            auto loaded = parse(saved(doc.content()));
            ASSERT_TRUE(loaded) << loaded.error().detail.toStdString();
            Document back(loaded.value().content);
            EXPECT_EQ(back.currentLayerId(), doc.currentLayerId());
            ASSERT_TRUE(back.goToCell(0, 0));
            EXPECT_EQ(back.currentLayerId(), low);
        }
}

// Clear Frames makes a text layer a plain one, which keeps no text: a file doesn't write a plain layer's, so it read back unlike the
// one written, and every save was refused. With the frame in the stack, and away from the playhead.
TEST(AnimationFile, ClearedTextLayerSaves) {
    for (const int playhead : {0, 1}) {
        SCOPED_TRACE(playhead);
        Document doc(QSize(32, 32), Qt::white);
        const auto text = doc.addTextLayer({});
        ASSERT_TRUE(text);
        ASSERT_TRUE(doc.newFrame());
        (void)doc.goToCell(0, playhead);
        ASSERT_TRUE(doc.clearFrames({0}));
        ASSERT_TRUE(doc.goToCell(0, 1 - playhead));
        const animation_ops::OwnLayers cleared = animation_ops::ownLayers(doc.state(), 0);
        const auto was = std::ranges::find_if(cleared, [&](const LayerNode* n) { return n->props.id == text.value(); });
        ASSERT_NE(was, cleared.end());
        EXPECT_FALSE((*was)->isText());
        EXPECT_FALSE((*was)->text.has_value());
        doodlebold::testing::expectSavesSafely(doc.content());
    }
}

// Clear Track leaves the frame's layers and folders, blank. Out of the stack, a folder given a picture of its own there read back
// unlike the one written, and every save was refused.
TEST(AnimationFile, ClearedFolderSaves) {
    Document doc(QSize(32, 32), Qt::white);
    ASSERT_TRUE(doc.newFrame());
    ASSERT_TRUE(doc.addFolder());
    ASSERT_TRUE(doc.clearTrack(0));
    ASSERT_TRUE(doc.newFrame());  // the cleared frame leaves the stack
    const animation_ops::OwnLayers cleared = animation_ops::ownLayers(doc.state(), 0);
    ASSERT_TRUE(std::ranges::any_of(cleared, [](const LayerNode* n) { return n->isFolder(); }));
    doodlebold::testing::expectSavesSafely(doc.content());
}

// Folders, one in the other, pasted from a canvas of another size are given no picture of their own: a folder read back has none, so
// once their frame left the stack every save was refused.
TEST(AnimationFile, PastedFoldersSave) {
    Document from(QSize(64, 64), Qt::white);
    const LayerId painted = from.currentLayerId();
    paint(from, QRect(0, 0, 8, 8), Qt::red);
    const auto outer = from.addFolder(), inner = from.addFolder();
    ASSERT_TRUE(outer && inner);
    (void)from.moveLayer(inner.value(), outer.value(), 0);
    ASSERT_TRUE(from.moveLayer(painted, inner.value(), 0));
    const auto copied = from.copyLayers({outer.value()});
    ASSERT_TRUE(copied);
    Document doc(QSize(32, 32), Qt::white);
    const auto pasted = doc.pasteLayers(copied.value());
    ASSERT_TRUE(pasted);
    const LayerNode* folder = doc.layer(pasted.value().front());
    ASSERT_EQ(folder->children.size(), 1u);
    EXPECT_TRUE(folder->pixels.size().isEmpty());
    EXPECT_TRUE(folder->children.front().pixels.size().isEmpty());
    ASSERT_TRUE(doc.newFrame());
    doodlebold::testing::expectSavesSafely(doc.content());
}

// With a hidden track chosen, every command that adds a layer is refused: a layer put there was in no frame, and every save failed.
// Also with the playhead past the end of the shown track, where Paste and Import Layer had no frame to put theirs in either.
TEST(AnimationTracks, HiddenTrackTakesNoNewLayer) {
    ClipboardImage picture;
    picture.image = QImage(4, 4, QImage::Format_RGBA8888_Premultiplied);
    picture.image.fill(Qt::red);
    const auto refusal = [](const auto& done) { return done ? std::nullopt : std::optional(done.error()); };
    using Command = std::function<std::optional<EditError>(Document&)>;
    const std::vector<std::pair<const char*, Command>> commands{
        {"New Layer", [&](Document& d) { return refusal(d.addLayer()); }},
        {"New Layer Folder", [&](Document& d) { return refusal(d.addFolder()); }},
        {"New Text Layer", [&](Document& d) { return refusal(d.addTextLayer({})); }},
        {"Flatten Image", [&](Document& d) { return refusal(d.flattenImage()); }},
        {"Paste", [&](Document& d) { return refusal(d.paste(picture)); }},
        {"Paste copied layers",
         [&](Document& d) {
             ClipboardImage copied;
             copied.layers.push_back(LayerStack(d.size()).makeRaster(QStringLiteral("copied")));
             copied.canvas = d.size();
             return refusal(d.pasteLayers(copied));
         }},
        {"Import Layer", [&](Document& d) { return refusal(d.addImageLayer(TiledImage(d.size()), {})); }},
    };
    for (const int beat : {0, 3})
        for (const auto& [name, command] : commands) {
            SCOPED_TRACE(::testing::Message() << name << " at beat " << beat);
            Document doc(QSize(32, 32), Qt::white);
            twoTracks(doc);
            ASSERT_TRUE(doc.setTrackHidden(1, true));
            ASSERT_TRUE(doc.goToCell(1, 0));
            (void)doc.goToBeat(beat);
            const int before = topLevelCount(doc);
            EXPECT_EQ(command(doc), EditError::TrackHidden);
            EXPECT_EQ(topLevelCount(doc), before);
            doodlebold::testing::expectSavesSafely(doc.content());
            ASSERT_TRUE(doc.setTrackHidden(1, false));
            ASSERT_TRUE(doc.goToCell(1, 0));
            EXPECT_TRUE(doc.addLayer()) << "shown again, it takes one";
        }
}

// A hidden track shows and plays nothing.
TEST(AnimationTracks, OneTrackStaysShown) {
    Document doc(QSize(32, 32), Qt::white);
    twoTracks(doc);
    ASSERT_TRUE(doc.setTrackHidden(1, true));
    EXPECT_EQ(shown(doc, 0, 0), QColor(Qt::green).rgba());
    EXPECT_EQ(topLevelCount(doc), 1);  // its layers are out of the stack, so nothing can paint them
    EXPECT_EQ(animation_ops::exportedBeat(doc.state(), 1).pixel(0, 0), QColor(Qt::green).rgba());
    EXPECT_FALSE(doc.setTrackHidden(0, true));  // the only one shown
    ASSERT_TRUE(doc.goToBeat(0));
    EXPECT_EQ(shown(doc, 0, 0), QColor(Qt::red).rgba());
    ASSERT_TRUE(doc.undo());  // the beat isn't an undo step: undo shows the track again
    EXPECT_FALSE(doc.animation().tracks[1].hidden);
    EXPECT_EQ(shown(doc, 0, 0), QColor(Qt::blue).rgba());
}

TEST(AnimationTracks, FrameCommandsActOnTheCurrentTrack) {
    Document doc(QSize(32, 32), Qt::white);
    twoTracks(doc);
    ASSERT_TRUE(doc.newFrame());  // on the second track
    EXPECT_EQ(doc.animation().tracks[1].frameCount(), 2);
    EXPECT_EQ(doc.animation().tracks[0].frameCount(), 2);
    EXPECT_EQ(doc.frameCount(), 2);
    ASSERT_TRUE(doc.changeHold({0}, +2));
    EXPECT_EQ(doc.animation().tracks[1].holdOf(0), 4);  // twoTracks gave it two beats
    EXPECT_EQ(doc.animation().tracks[0].holdOf(0), 1);
    // Going to a frame of the first track makes it current, with its layer.
    ASSERT_TRUE(doc.goToCell(0, 0));
    EXPECT_EQ(doc.currentTrack(), 0);
    EXPECT_EQ(doc.animation().trackOfLayer(doc.currentLayerId()), 0);
    EXPECT_EQ(doc.beat(), 0);
    ASSERT_TRUE(doc.deleteFrames({1}));
    EXPECT_EQ(doc.animation().tracks[0].frameCount(), 1);
    EXPECT_FALSE(doc.deleteFrames({0}));  // a track keeps a frame
}

TEST(AnimationTracks, NewLayerJoinsItsTrack) {
    Document doc(QSize(32, 32), Qt::white);
    twoTracks(doc);
    const LayerId upper = doc.currentLayerId();
    const LayerId lower = doc.state().layers.root().children.front().props.id;
    ASSERT_EQ(doc.animation().trackOfLayer(lower), 0);
    const auto added = doc.addLayer();
    ASSERT_TRUE(added);
    EXPECT_EQ(doc.animation().trackOfLayer(added.value()), 1);
    // Choosing the lower track's layer chooses its track; a layer added over it joins that track and stays below the upper's.
    doc.setCurrentLayer(lower);
    EXPECT_EQ(doc.currentTrack(), 0);
    const auto second = doc.addLayer();
    ASSERT_TRUE(second);
    EXPECT_EQ(doc.animation().trackOfLayer(second.value()), 0);
    const auto& kids = doc.state().layers.root().children;
    ASSERT_EQ(kids.size(), 4u);
    EXPECT_EQ(kids[0].props.id, lower);
    EXPECT_EQ(kids[1].props.id, second.value());
    EXPECT_EQ(kids[2].props.id, upper);
}

TEST(AnimationTracks, ClearMoveRenameAndDeleteTracks) {
    Document doc(QSize(32, 32), Qt::white);
    twoTracks(doc);
    ASSERT_TRUE(doc.clearTrack(0));
    const AnimationTrack& first = doc.animation().tracks[0];
    EXPECT_EQ(first.frameCount(), 1);
    EXPECT_EQ(first.holdOf(0), 1);  // every frame goes and no hold is left
    EXPECT_FALSE(animation_ops::frameHasDrawing(doc.state(), 0, 0));
    EXPECT_EQ(shown(doc, 20, 20), QColor(Qt::white).rgba());
    EXPECT_FALSE(doc.clearTrack(0));  // empty already
    ASSERT_TRUE(doc.goToCell(0, 0));
    ASSERT_TRUE(doc.setFramesHold({0}, 4));
    ASSERT_TRUE(doc.clearTrack(0));  // an empty frame held for beats: the hold goes too
    EXPECT_EQ(doc.animation().tracks[0].holdOf(0), 1);
    ASSERT_TRUE(doc.goToCell(1, 0));
    ASSERT_TRUE(doc.renameTrack(1, QStringLiteral("  Character ")));
    EXPECT_EQ(doc.animation().tracks[1].name, QStringLiteral("Character"));
    ASSERT_TRUE(doc.moveTrack(1, 0));
    EXPECT_EQ(doc.animation().tracks[0].name, QStringLiteral("Character"));
    EXPECT_EQ(doc.currentTrack(), 0);  // the current track moved with it
    EXPECT_EQ(doc.animation().trackOfLayer(doc.state().layers.root().children.front().props.id), 0);
    ASSERT_TRUE(doc.deleteTrack(1));
    EXPECT_EQ(doc.animation().trackCount(), 1);
    EXPECT_FALSE(doc.deleteTrack(0));
    EXPECT_EQ(shown(doc, 0, 0), QColor(Qt::blue).rgba());
}

TEST(AnimationTracks, UndoGoesToItsTrack) {
    Document doc(QSize(32, 32), Qt::white);
    twoTracks(doc);
    ASSERT_TRUE(doc.newFrame());  // the blue frame of the second track is set aside
    ASSERT_TRUE(doc.goToCell(0, 0));
    ASSERT_TRUE(doc.undo());  // the new frame
    ASSERT_TRUE(doc.undo());  // the hold twoTracks set
    ASSERT_TRUE(doc.undo());  // the blue stroke: its track and frame are shown again
    EXPECT_EQ(doc.currentTrack(), 1);
    EXPECT_EQ(shown(doc, 0, 0), QColor(Qt::red).rgba());  // it was made at beat 0 (+ Track goes there), over the red frame
    ASSERT_TRUE(doc.redo());
    EXPECT_EQ(shown(doc, 0, 0), QColor(Qt::blue).rgba());
}

TEST(AnimationFile, TracksRoundTrip) {
    const doodlebold::testing::EarlierTileCodecs earlier;  // an earlier version's files
    Document doc(QSize(32, 32), Qt::white);
    twoTracks(doc);
    ASSERT_TRUE(doc.renameTrack(1, QStringLiteral("Ball")));
    SoundClip clip = oneSecond("a.wav");
    const int id = doc.addSound(clip).value();
    ASSERT_TRUE(doc.setSoundMuted(id, true));
    const int soundTrack = doc.animation().indexOfTrack(clipOf(doc, id).track);
    ASSERT_TRUE(doc.setTrackHidden(soundTrack, true));
    ASSERT_TRUE(doc.setTrackLocked(soundTrack, true));
    const QByteArray bytes = saved(doc.content());
    EXPECT_EQ(quint8(bytes[8]), DoodleFormat::kAnimationVersion);
    auto loaded = parse(bytes);
    ASSERT_TRUE(loaded) << loaded.error().detail.toStdString();
    doodlebold::testing::expectSavesSafely(loaded.value().content);
    Document back(loaded.value().content);
    const Animation& a = back.animation();
    ASSERT_EQ(a.trackCount(), 3);
    EXPECT_EQ(a.tracks[2].name, QStringLiteral("Ball"));
    EXPECT_EQ(a.tracks[0].kind, TrackKind::Sound);  // imported at the bottom
    EXPECT_TRUE(a.tracks[0].hidden);
    EXPECT_TRUE(a.tracks[0].locked);
    EXPECT_EQ(a.tracks[1].frameCount(), 2);
    EXPECT_EQ(back.currentTrack(), 2);
    EXPECT_EQ(back.beat(), 1);
    EXPECT_TRUE(a.sounds.front().muted);
    EXPECT_EQ(a.sounds.front().track, a.tracks[0].id);
    EXPECT_EQ(back.projection().pixel(0, 0), QColor(Qt::blue).rgba());
    EXPECT_EQ(back.projection().pixel(20, 20), QColor(Qt::green).rgba());
    ASSERT_TRUE(back.goToBeat(0));
    EXPECT_EQ(back.projection().pixel(20, 20), QColor(Qt::red).rgba());

    // The same frames as version 20 wrote them, before tracks: one row of frames and the current one.
    Document one(QSize(32, 32), Qt::white);
    paint(one, QRect(0, 0, 32, 32), Qt::red);
    ASSERT_TRUE(one.newFrame());
    paint(one, QRect(0, 0, 32, 32), Qt::green);
    QBuffer in;
    in.setData(saved(one.content()));
    in.open(QIODevice::ReadOnly);
    QBuffer out;
    out.open(QIODevice::WriteOnly);
    QByteArray head = in.read(12);
    head[8] = static_cast<char>(DoodleFormat::kOneTrackVersion);
    out.write(head);
    for (auto chunk = doodle_file::readChunk(in); chunk; chunk = doodle_file::readChunk(in)) {
        QByteArray payload = chunk.value().payload;
        if (chunk.value().is("MNFT")) {
            QJsonObject root = QJsonDocument::fromJson(qUncompress(payload)).object();
            QJsonObject animation = root.value(QStringLiteral("animation")).toObject();
            const QJsonObject track = animation.value(QStringLiteral("tracks")).toArray().first().toObject();
            animation[QStringLiteral("frames")] = track.value(QStringLiteral("frames"));
            animation[QStringLiteral("current")] = track.value(QStringLiteral("current"));
            for (const char* key : {"tracks", "currentTrack", "beat", "nextTrackId"})
                animation.remove(QString::fromLatin1(key));
            root[QStringLiteral("animation")] = animation;
            payload = qCompress(QJsonDocument(root).toJson(QJsonDocument::Compact));
        }
        ASSERT_TRUE(doodle_file::writeChunk(out, chunk.value().type.data(), payload));
        if (chunk.value().is("END "))
            break;
    }
    auto old = parse(out.data());
    ASSERT_TRUE(old) << old.error().detail.toStdString();
    doodlebold::testing::expectSavesSafely(old.value().content);  // version 20
    Document opened(old.value().content);
    ASSERT_EQ(opened.animation().trackCount(), 1);
    EXPECT_EQ(opened.frameCount(), 2);
    EXPECT_EQ(opened.currentFrame(), 1);
    EXPECT_EQ(opened.animation().trackOfLayer(opened.currentLayerId()), 0);
    EXPECT_EQ(opened.projection().pixel(4, 4), QColor(Qt::green).rgba());
    ASSERT_TRUE(opened.goToFrame(0));
    EXPECT_EQ(opened.projection().pixel(4, 4), QColor(Qt::red).rgba());
}

namespace {

// A saved file as an older version wrote it: `change` edits the manifest's "animation" object.
QByteArray asVersion(const QByteArray& file, int version, const std::function<void(QJsonObject&)>& change) {
    QBuffer in;
    in.setData(file);
    in.open(QIODevice::ReadOnly);
    QBuffer out;
    out.open(QIODevice::WriteOnly);
    QByteArray head = in.read(12);
    head[8] = static_cast<char>(version);
    out.write(head);
    for (auto chunk = doodle_file::readChunk(in); chunk; chunk = doodle_file::readChunk(in)) {
        QByteArray payload = chunk.value().payload;
        if (chunk.value().is("MNFT")) {
            QJsonObject root = QJsonDocument::fromJson(qUncompress(payload)).object();
            QJsonObject animation = root.value(QStringLiteral("animation")).toObject();
            change(animation);
            root[QStringLiteral("animation")] = animation;
            payload = qCompress(QJsonDocument(root).toJson(QJsonDocument::Compact));
        }
        EXPECT_TRUE(doodle_file::writeChunk(out, chunk.value().type.data(), payload));
        if (chunk.value().is("END "))
            break;
    }
    return out.data();
}

}

// Version 21 kept clips in rows of one sound lane and the video in a row of its own; they open as tracks.
TEST(AnimationFile, V21SoundLaneOpens) {
    Document doc(QSize(32, 32), Qt::white);
    ASSERT_TRUE(doc.newFrame());
    ASSERT_TRUE(doc.addSound(oneSecond("a.wav")));
    const QByteArray old = asVersion(saved(doc.content()), DoodleFormat::kFramesTracksVersion, [](QJsonObject& a) {
        QJsonArray tracks;
        for (const auto& t : a.value(QStringLiteral("tracks")).toArray())
            if (t.toObject().value(QStringLiteral("kind")).toString() == QLatin1String("frames"))
                tracks.append(t);
        a[QStringLiteral("tracks")] = tracks;
        a[QStringLiteral("currentTrack")] = 0;  // among the frames tracks, the only kind version 21 had
        QJsonArray sounds;
        for (const auto& v : a.value(QStringLiteral("sounds")).toArray()) {
            QJsonObject clip = v.toObject();
            clip.remove(QStringLiteral("track"));
            clip[QStringLiteral("row")] = 0;
            sounds.append(clip);
        }
        a[QStringLiteral("sounds")] = sounds;
        a[QStringLiteral("soundsHidden")] = true;
    });
    auto loaded = parse(old);
    ASSERT_TRUE(loaded) << loaded.error().detail.toStdString();
    doodlebold::testing::expectSavesSafely(loaded.value().content);
    Document back(loaded.value().content);
    const Animation& a = back.animation();
    ASSERT_EQ(a.trackCount(), 2);
    EXPECT_EQ(a.tracks[1].kind, TrackKind::Sound);
    EXPECT_TRUE(a.tracks[1].hidden);
    EXPECT_EQ(a.sounds.front().track, a.tracks[1].id);
    EXPECT_EQ(back.frameCount(), 2);
}

TEST(AnimationTracks, ALockedTrackKeepsItsFramesAndClips) {
    Document doc(QSize(32, 32), Qt::white);
    twoTracks(doc);
    const int clip = doc.addSound(oneSecond("a.wav")).value();
    const int soundTrack = doc.animation().indexOfTrack(clipOf(doc, clip).track);
    const int top = doc.currentTrack();  // the frames tracks are over the sound track
    ASSERT_TRUE(doc.setTrackLocked(top, true));
    ASSERT_TRUE(doc.setTrackLocked(soundTrack, true));
    EXPECT_FALSE(doc.newFrame());
    EXPECT_FALSE(doc.changeHold({0}, 1));
    EXPECT_FALSE(doc.clearTrack(top));
    EXPECT_FALSE(doc.deleteTrack(top));
    EXPECT_FALSE(doc.paintTarget(doc.currentLayerId()));
    EXPECT_FALSE(doc.moveSound(clip, 20, clipOf(doc, clip).track));
    EXPECT_FALSE(doc.removeSound(clip));
    EXPECT_FALSE(doc.removeSounds({clip}));
    EXPECT_TRUE(doc.setTrackHidden(top, true));  // hiding still works
    ASSERT_TRUE(doc.goToCell(top - 1, 0));
    EXPECT_TRUE(doc.newFrame());  // the other track isn't locked
}

// Feedback: "It works in a single track, but I should be able to move them from all tracks."
TEST(AnimationTracks, TracksMoveInOneStep) {
    Document doc(QSize(32, 32), Qt::white);
    twoTracks(doc);  // the lower track: red, green; the upper: blue
    ASSERT_TRUE(doc.newFrame());
    const Animation& a = doc.animation();
    const int lower = 0, upper = 1;
    const int red = a.tracks[lower].frames[0].id, blue = a.tracks[upper].frames[0].id;
    const int steps = doc.undoStack()->count();
    ASSERT_TRUE(doc.moveFrameGroups({{lower, {0}, 1}, {upper, {0}, 1}}));
    EXPECT_EQ(a.tracks[lower].frames[1].id, red);
    EXPECT_EQ(a.tracks[upper].frames[1].id, blue);
    EXPECT_EQ(doc.undoStack()->count(), steps + 1);
    EXPECT_EQ(a.tracks[static_cast<std::size_t>(a.currentTrack)].frameAtBeat(a.beat), 0);  // the playhead stays on its frame
    EXPECT_EQ(doc.moveFrameGroups({{lower, {1}, 1}, {upper, {1}, 1}}).error(), EditError::NoChange);
    ASSERT_TRUE(doc.setTrackLocked(upper, true));
    EXPECT_EQ(doc.moveFrameGroups({{lower, {1}, 0}, {upper, {1}, 0}}).error(), EditError::TrackLocked);
    EXPECT_EQ(a.tracks[lower].frames[1].id, red);  // neither moved
    ASSERT_TRUE(doc.undo());
    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(a.tracks[lower].frames[0].id, red);
    EXPECT_EQ(a.tracks[upper].frames[0].id, blue);
}

namespace {

// A file as 0.1.4 wrote one with a video under its frames: `doc`'s lower track made its video track, its frames showing the
// video's pictures 0, 1, …, with the video at 40 % from the first beat; or, frameless, the track listing none
// (files from before the video's pictures were frames).
QByteArray olderVideoFile(const Document& doc, bool frameless) {
    return asVersion(saved(doc.content()), DoodleFormat::kAnimationVersion, [frameless](QJsonObject& a) {
        QJsonArray tracks = a.value(QStringLiteral("tracks")).toArray();
        QJsonObject video = tracks[0].toObject();
        video[QStringLiteral("kind")] = QStringLiteral("video");
        QJsonArray frames;
        int picture = 0;
        for (const auto& f : video.value(QStringLiteral("frames")).toArray()) {
            QJsonObject frame = f.toObject();
            frame[QStringLiteral("picture")] = picture++;
            frames.append(frame);
        }
        video[QStringLiteral("frames")] = frameless ? QJsonArray() : frames;
        if (frameless) {
            video[QStringLiteral("layers")] = QJsonArray();
            video[QStringLiteral("current")] = -1;
            video[QStringLiteral("hidden")] = true;
        }
        tracks[0] = video;
        a[QStringLiteral("tracks")] = tracks;
        a[QStringLiteral("video")] = QJsonObject{{"path", "/videos/walk.mp4"}, {"width", 32}, {"height", 32}, {"sourceFps", 12.0},
                                               {"seconds", 0.25}, {"hasSound", false}, {"fps", 12.0}, {"startBeat", 0},
                                               {"opacity", 40}, {"lossless", false}};
    });
}

}

// Files from 0.1.4 and before with a video under the frames: its track opens as a drawn track keeping its drawings, with a note
// of which picture each frame showed, and the pictures put in become raster layers at the bottom at the old opacity.
TEST(AnimationFile, OldVideoTrackOpensDrawn) {
    const doodlebold::testing::EarlierTileCodecs earlier;  // an earlier version's files
    Document doc(QSize(32, 32), Qt::white);
    ASSERT_TRUE(doc.newFrame());  // the lower track's two frames: the video's
    paint(doc, QRect(0, 0, 8, 8), Qt::red);  // drawn over picture 1
    ASSERT_TRUE(doc.addTrack());
    auto loaded = parse(olderVideoFile(doc, false));
    ASSERT_TRUE(loaded) << loaded.error().detail.toStdString();
    doodlebold::testing::expectSavesSafely(loaded.value().content);
    const DocumentContent& content = loaded.value().content;
    ASSERT_TRUE(content.olderVideo);
    EXPECT_EQ(content.olderVideo->video.path, QStringLiteral("/videos/walk.mp4"));
    EXPECT_EQ(content.olderVideo->video.opacity, 40);
    const AnimationTrack& lower = content.state.animation.tracks[0];
    EXPECT_EQ(lower.kind, TrackKind::Frames);
    EXPECT_EQ(content.olderVideo->track, lower.id);
    ASSERT_EQ(content.olderVideo->pictures.size(), 2u);
    EXPECT_EQ(content.olderVideo->pictures[1], std::make_pair(lower.frames[1].id, 1));
    Document back(loaded.value().content);
    const std::optional<OlderVideo> older = back.takeOlderVideo();
    ASSERT_TRUE(older);
    back.putOlderPictures(*older, [](int i) {
        QImage picture(32, 32, QImage::Format_RGBA8888_Premultiplied);
        picture.fill(i == 0 ? Qt::blue : Qt::green);
        return picture;
    });
    EXPECT_FALSE(back.takeOlderVideo());  // once
    const auto own = animation_ops::ownLayers(back.state(), 0, 1);
    ASSERT_EQ(own.size(), 2u);
    EXPECT_EQ(own[0]->props.name, QStringLiteral("walk.mp4 · 2"));  // at the bottom, at the old opacity
    EXPECT_EQ(own[0]->props.opacity, 40);
    EXPECT_TRUE(animation_ops::frameHasDrawing(back.state(), 0, 1));
    EXPECT_FALSE(back.isModified());  // part of opening it
}

// Files from before the video's pictures were frames: its track had none, and gets a frame a picture as it opens.
TEST(AnimationFile, EmptyVideoTrackGetsFrames) {
    Document doc(QSize(32, 32), Qt::white);
    ASSERT_TRUE(doc.addTrack());
    auto loaded = parse(olderVideoFile(doc, true));
    ASSERT_TRUE(loaded) << loaded.error().detail.toStdString();
    const DocumentContent& content = loaded.value().content;
    ASSERT_TRUE(content.olderVideo);
    EXPECT_EQ(content.state.animation.tracks[0].frameCount(), 3);  // a quarter of a second at 12 a second
    EXPECT_EQ(content.olderVideo->pictures.size(), 3u);
    Document back(loaded.value().content);
    back.putOlderPictures(*back.takeOlderVideo(), [](int) { return QImage(); });  // the video couldn't be read
    for (int f = 0; f < 3; ++f)  // each frame has a layer to draw on all the same
        EXPECT_EQ(animation_ops::ownLayers(back.state(), 0, f).size(), 1u);
    Document pictured(loaded.value().content);
    pictured.putOlderPictures(*pictured.takeOlderVideo(), [](int) {
        QImage picture(32, 32, QImage::Format_RGBA8888_Premultiplied);
        picture.fill(Qt::blue);
        return picture;
    });
    const auto own = animation_ops::ownLayers(pictured.state(), 0, 1);
    ASSERT_EQ(own.size(), 1u);  // the picture alone, current, as Add Video makes it
    EXPECT_EQ(pictured.animation().tracks[0].frames[1].current, own[0]->props.id);
}

// The timeline redesign: a sound track's volume is an undo step, kept in the file with the folded tracks; a frames track has
// none.
TEST(Animation, VolumeAndFoldsAreSaved) {
    Document doc(QSize(32, 32), Qt::white);
    ASSERT_TRUE(doc.newFrame());
    SoundClip clip;
    clip.name = QStringLiteral("a.wav");
    clip.data = std::make_shared<const QByteArray>(QByteArray("RIFF\0\0\0\0WAVE", 12));
    clip.seconds = 0.5;
    ASSERT_TRUE(doc.addSound(clip));
    const Animation& a = doc.animation();
    const int sound = static_cast<int>(std::ranges::find_if(a.tracks, [](const AnimationTrack& t) { return t.kind == TrackKind::Sound; }) -
                                       a.tracks.begin());
    const int frames = a.currentTrack;
    EXPECT_EQ(a.tracks[static_cast<std::size_t>(sound)].volume, AnimationTrack::kFullVolume);
    EXPECT_DOUBLE_EQ(a.gainOf(a.sounds.front()), 1.0);
    EXPECT_FALSE(doc.setTrackVolume(frames, 50));  // a frames track has no volume
    ASSERT_TRUE(doc.setTrackVolume(sound, 40));
    EXPECT_DOUBLE_EQ(doc.animation().gainOf(doc.animation().sounds.front()), 0.4);
    EXPECT_EQ(doc.setTrackVolume(sound, 40).error(), EditError::NoChange);
    ASSERT_TRUE(doc.setTrackVolume(sound, 500));  // clamped to full
    EXPECT_EQ(doc.animation().tracks[static_cast<std::size_t>(sound)].volume, AnimationTrack::kFullVolume);
    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(doc.animation().tracks[static_cast<std::size_t>(sound)].volume, 40);
    ASSERT_TRUE(doc.setTrackLocked(sound, true));
    EXPECT_EQ(doc.setTrackVolume(sound, 10).error(), EditError::TrackLocked);
    ASSERT_TRUE(doc.setTrackLocked(sound, false));
    TimelineView view = doc.animation().view;
    view.collapsed.insert(doc.animation().tracks[static_cast<std::size_t>(sound)].id);
    doc.setTimelineView(view);

    auto loaded = parse(saved(doc.content()));
    ASSERT_TRUE(loaded) << loaded.error().detail.toStdString();
    doodlebold::testing::expectSavesSafely(loaded.value().content);
    Document back(loaded.value().content);
    EXPECT_EQ(back.animation().tracks[static_cast<std::size_t>(sound)].volume, 40);
    EXPECT_EQ(back.animation().view.collapsed, view.collapsed);
}

// Duplicate Track (the timeline's track bar): every frame's layers copied, the same pixels and holds, new ids; one undo step.
TEST(Animation, DuplicateTrackCopiesEveryFrame) {
    Document doc(QSize(32, 32), Qt::white);
    ASSERT_TRUE(doc.fillLayer(doc.currentLayerId(), Qt::red));
    ASSERT_TRUE(doc.newFrame());
    ASSERT_TRUE(doc.fillLayer(doc.currentLayerId(), Qt::blue));
    ASSERT_TRUE(doc.changeHold({1}, +2));
    const int copied = doc.duplicateTrack(0).value();
    const Animation& a = doc.animation();
    ASSERT_EQ(a.trackCount(), 2);
    EXPECT_EQ(copied, 1);
    EXPECT_EQ(a.currentTrack, 1);
    EXPECT_EQ(a.tracks[1].frameCount(), 2);
    EXPECT_EQ(a.tracks[1].holdOf(1), 3);
    EXPECT_EQ(a.tracks[1].name, a.tracks[0].name + QStringLiteral(" copy"));
    EXPECT_NE(a.tracks[1].frames[0].id, a.tracks[0].frames[0].id);
    ASSERT_TRUE(doc.goToFrame(0));
    EXPECT_EQ(qRed(doc.projection().pixel(4, 4)), 255);
    ASSERT_TRUE(doc.goToFrame(1));
    EXPECT_EQ(qBlue(doc.projection().pixel(4, 4)), 255);
    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(doc.animation().trackCount(), 1);
}

// A faded track's copy is as faded: a copy at 100 % would show stronger than the track it was made from.
TEST(Animation, DuplicateTrackKeepsItsOpacity) {
    constexpr int kFaded = 40;  // percent: anything but the default
    Document doc(QSize(32, 32), Qt::white);
    ASSERT_TRUE(doc.newFrame());
    ASSERT_TRUE(doc.setTrackOpacity(0, kFaded));
    const int copied = doc.duplicateTrack(0).value();
    EXPECT_EQ(doc.animation().tracks[static_cast<std::size_t>(copied)].opacity, kFaded);
}

// The play range and Play's speed are kept in the file; the range stays inside the animation.
TEST(Animation, ThePlayRangeAndSpeedAreSaved) {
    Document doc(QSize(32, 32), Qt::white);
    for (int i = 0; i < 5; ++i)
        ASSERT_TRUE(doc.newFrame());
    EXPECT_EQ(doc.animation().playFirst(), 0);
    EXPECT_EQ(doc.animation().playLast(), 5);
    ASSERT_TRUE(doc.setPlayRange(2, 4));
    EXPECT_EQ(doc.setPlayRange(2, 4).error(), EditError::NoChange);
    ASSERT_TRUE(doc.setPlayRange(3, 99));  // past the end: the end, following the animation
    EXPECT_EQ(doc.animation().playEnd, -1);
    ASSERT_TRUE(doc.setPlayRange(1, 4));
    TimelineView view = doc.animation().view;
    view.speed = 0.5;
    doc.setTimelineView(view);
    auto loaded = parse(saved(doc.content()));
    ASSERT_TRUE(loaded) << loaded.error().detail.toStdString();
    Document back(loaded.value().content);
    EXPECT_EQ(back.animation().playFirst(), 1);
    EXPECT_EQ(back.animation().playLast(), 4);
    EXPECT_EQ(back.animation().view.speed, 0.5);
    ASSERT_TRUE(back.deleteFrames({0, 1, 2}));  // the range shrinks with the animation
    EXPECT_LE(back.animation().playLast(), back.animation().totalBeats() - 1);
}

// A file saved by the timeline build that had tweens opens: its tracks' keyframes and pivots are let go (feedback: "Remove
// keyframes"; "dropping the keys is fine").
TEST(AnimationFile, TweenFileOpens) {
    Document doc(QSize(32, 32), Qt::white);
    ASSERT_TRUE(doc.newFrame());
    const QByteArray withKeys = asVersion(saved(doc.content()), DoodleFormat::kAnimationVersion, [](QJsonObject& a) {
        QJsonArray tracks = a.value(QStringLiteral("tracks")).toArray();
        QJsonObject t = tracks[0].toObject();
        t[QStringLiteral("keys")] = QJsonArray{QJsonObject{{QStringLiteral("beat"), 0},
                                                           {QStringLiteral("x"), 12.0},
                                                           {QStringLiteral("y"), 0.0},
                                                           {QStringLiteral("scale"), 1.0},
                                                           {QStringLiteral("rotation"), 30.0},
                                                           {QStringLiteral("opacity"), 50.0},
                                                           {QStringLiteral("easing"), QStringLiteral("easeIn")}}};
        t[QStringLiteral("pivot")] = QJsonArray{16.0, 16.0};
        tracks[0] = t;
        a[QStringLiteral("tracks")] = tracks;
    });
    auto loaded = parse(withKeys);
    ASSERT_TRUE(loaded) << loaded.error().detail.toStdString();
    doodlebold::testing::expectSavesSafely(loaded.value().content);
    Document back(loaded.value().content);
    EXPECT_EQ(back.frameCount(), 2);
}

// Delete with several tracks chosen is one step, refused whole when any can't go; a track's label colour is an undo step,
// kept in the file and by Duplicate Track.
TEST(Animation, TracksGoInOneStep) {
    Document doc(QSize(32, 32), Qt::white);
    ASSERT_TRUE(doc.newFrame());
    ASSERT_TRUE(doc.addTrack());
    ASSERT_TRUE(doc.addTrack());
    ASSERT_TRUE(doc.addTrack());
    ASSERT_EQ(doc.animation().trackCount(), 4);
    const int steps = doc.undoStack()->count();
    ASSERT_TRUE(doc.deleteTracks({1, 3}));
    EXPECT_EQ(doc.animation().trackCount(), 2);
    EXPECT_EQ(doc.undoStack()->count(), steps + 1);
    EXPECT_EQ(doc.deleteTracks({0, 1}).error(), EditError::LastTrack);  // not every drawn track
    EXPECT_EQ(doc.animation().trackCount(), 2);
    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(doc.animation().trackCount(), 4);

    ASSERT_TRUE(doc.setTrackLabel(1, 3));
    EXPECT_EQ(doc.animation().tracks[1].label, 3);
    EXPECT_EQ(doc.setTrackLabel(1, AnimationTrack::kLabels + 1).error(), EditError::NoSuchTrack);
    ASSERT_TRUE(doc.duplicateTrack(1));
    EXPECT_EQ(doc.animation().tracks[2].label, 3);
    auto loaded = parse(saved(doc.content()));
    ASSERT_TRUE(loaded) << loaded.error().detail.toStdString();
    Document back(loaded.value().content);
    EXPECT_EQ(back.animation().tracks[1].label, 3);
    EXPECT_EQ(back.animation().tracks[0].label, 0);
    ASSERT_TRUE(doc.undo());
    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(doc.animation().tracks[1].label, 0);
}

// Feedback: "make a new layer inside of a frame. Create a new frame. Going back to the previous frame should have the previously
// selected layer as active." Through the calls the timeline and the layers list make, and each way back to the frame.
TEST(Animation, FrameKeepsPickedLayer) {
    for (const std::string back : {"frame", "cell", "beat"}) {
        Document doc(QSize(32, 32), Qt::white);
        ASSERT_TRUE(doc.addLayer());  // the first frame has two layers
        ASSERT_TRUE(doc.newFrame());
        ASSERT_TRUE(doc.goToCell(0, 0));
        const auto added = doc.addLayer();
        ASSERT_TRUE(added);
        doc.setCurrentLayer(added.value());
        ASSERT_TRUE(doc.newFrame());
        ASSERT_NE(doc.currentLayerId(), added.value());
        const auto went = back == "frame" ? doc.goToFrame(0) : back == "cell" ? doc.goToCell(0, 0) : doc.goToBeat(0);
        ASSERT_TRUE(went) << back;
        EXPECT_EQ(doc.currentLayerId(), added.value()) << back;
    }
}

// The same with an older layer picked instead of the new one.
TEST(Animation, FrameKeepsOlderPick) {
    Document doc(QSize(32, 32), Qt::white);
    const LayerId bottom = doc.currentLayerId();
    ASSERT_TRUE(doc.addLayer());
    ASSERT_TRUE(doc.addLayer());
    doc.setCurrentLayer(bottom);
    ASSERT_TRUE(doc.newFrame());
    ASSERT_TRUE(doc.goToFrame(0));
    EXPECT_EQ(doc.currentLayerId(), bottom);
    ASSERT_TRUE(doc.goToFrame(1));
    ASSERT_TRUE(doc.goToCell(0, 0));
    EXPECT_EQ(doc.currentLayerId(), bottom);
}

namespace {

// Two tracks of two frames each. The lower one: red, then green, in the top-left corner; its first frame also has `sky`, cyan in
// the bottom-right corner, over the red. The upper one: blue, then yellow, in the middle; it is current. The playhead is on the
// first beat. Returns `sky`.
LayerId twoTracksWithASky(Document& doc) {
    paint(doc, QRect(0, 0, 8, 8), Qt::red);
    EXPECT_TRUE(doc.addLayer());
    const LayerId sky = doc.currentLayerId();
    paint(doc, QRect(24, 24, 8, 8), Qt::cyan);
    EXPECT_TRUE(doc.newFrame());
    paint(doc, QRect(0, 0, 8, 8), Qt::green);
    EXPECT_TRUE(doc.addTrack());
    paint(doc, QRect(12, 12, 8, 8), Qt::blue);
    EXPECT_TRUE(doc.newFrame());
    paint(doc, QRect(12, 12, 8, 8), Qt::yellow);
    EXPECT_TRUE(doc.goToBeat(0));
    return sky;
}

QJsonArray idList(const std::vector<LayerId>& ids) {
    QJsonArray out;
    for (const LayerId id : ids)
        out.append(static_cast<qint64>(id.value()));
    return out;
}

std::vector<LayerId> ownIds(const Document& doc, int track, int frame) {
    std::vector<LayerId> out;
    for (const LayerNode* n : animation_ops::ownLayers(doc.state(), track, frame))
        out.push_back(n->props.id);
    return out;
}

// A manifest's track, changed.
void changeTrack(QJsonObject& animation, int track, const std::function<void(QJsonObject&)>& change) {
    QJsonArray tracks = animation.value(QStringLiteral("tracks")).toArray();
    QJsonObject t = tracks[track].toObject();
    change(t);
    tracks[track] = t;
    animation[QStringLiteral("tracks")] = tracks;
}

}

// Layers aren't shared any more, so an animation is written as version 22 again, with the empty canvas-wide "shared" list the
// released 0.1.4 requires: it opens these files.
TEST(AnimationFile, WrittenAsVersion22) {
    const doodlebold::testing::EarlierTileCodecs earlier;  // an earlier version's files
    Document doc(QSize(32, 32), Qt::white);
    twoTracksWithASky(doc);
    const QByteArray bytes = saved(doc.content());
    EXPECT_EQ(quint8(bytes[8]), 22);
    QJsonValue shared;
    QJsonArray tracks;
    asVersion(bytes, DoodleFormat::kAnimationVersion, [&](QJsonObject& a) {
        shared = a.value(QStringLiteral("shared"));
        tracks = a.value(QStringLiteral("tracks")).toArray();
    });
    EXPECT_EQ(shared, QJsonValue(QJsonArray()));
    for (const QJsonValue& t : tracks) {
        EXPECT_FALSE(t.toObject().contains(QStringLiteral("shared")));
        EXPECT_FALSE(t.toObject().contains(QStringLiteral("sharedLayers")));
    }
}

// Version 22 files from before tracks had their own shared layers kept one list for the canvas: they open, those layers
// their tracks' own.
TEST(AnimationFile, AVersion22CanvasWideSharedListOpens) {
    const doodlebold::testing::EarlierTileCodecs earlier;  // an earlier version's files
    Document doc(QSize(32, 32), Qt::white);
    const LayerId sky = twoTracksWithASky(doc);
    const QByteArray old = asVersion(saved(doc.content()), DoodleFormat::kAnimationVersion, [&](QJsonObject& a) {
        changeTrack(a, 0, [&](QJsonObject& t) {
            QJsonArray layers;
            for (const auto& id : t.value(QStringLiteral("layers")).toArray())
                if (id.toInteger() != static_cast<qint64>(sky.value()))
                    layers.append(id);
            t[QStringLiteral("layers")] = layers;
        });
        a[QStringLiteral("shared")] = idList({sky});
    });
    auto loaded = parse(old);
    ASSERT_TRUE(loaded) << loaded.error().detail.toStdString();
    doodlebold::testing::expectSavesSafely(loaded.value().content);
    Document back(loaded.value().content);
    // It joins the track of the layer under it, so the picture stays as it was.
    EXPECT_EQ(back.animation().trackOfLayer(sky), 0);
    EXPECT_EQ(back.projection().pixel(28, 28), QColor(Qt::cyan).rgba());
    EXPECT_TRUE(back.goToCell(0, 1));
}

// Version 23, written between releases, kept a track's shared layers apart. They open as their frames' own: a shown track's,
// in the stack, its frame's at the playhead; a hidden track's, held, its frame's at the playhead too, at the bottom.
TEST(AnimationFile, V23SharedLayersOpen) {
    const doodlebold::testing::EarlierTileCodecs earlier;  // an earlier version's files
    Document doc(QSize(32, 32), Qt::white);
    const LayerId sky = twoTracksWithASky(doc);
    const std::vector<LayerId> first = ownIds(doc, 0, 0);
    ASSERT_EQ(first.size(), 2u);
    const QByteArray shown = asVersion(saved(doc.content()), DoodleFormat::kTrackSharedVersion, [&](QJsonObject& a) {
        changeTrack(a, 0, [&](QJsonObject& t) {
            t[QStringLiteral("layers")] = idList({first[0]});
            t[QStringLiteral("shared")] = idList({sky});
        });
    });
    auto loaded = parse(shown);
    ASSERT_TRUE(loaded) << loaded.error().detail.toStdString();
    doodlebold::testing::expectSavesSafely(loaded.value().content);
    Document back(loaded.value().content);
    EXPECT_EQ(ownIds(back, 0, 0), (std::vector<LayerId>{first[0], sky}));
    EXPECT_EQ(back.projection().pixel(28, 28), QColor(Qt::cyan).rgba());
    ASSERT_TRUE(back.goToCell(0, 1));
    EXPECT_FALSE(back.layers().find(sky));  // the first frame's alone
    EXPECT_EQ(back.projection().pixel(28, 28), QColor(Qt::white).rgba());

    // A hidden track held them: here its second frame's layers, as if they were its shared ones.
    ASSERT_TRUE(doc.setTrackHidden(0, true));
    const std::vector<LayerId> second = ownIds(doc, 0, 1);
    const QByteArray hidden = asVersion(saved(doc.content()), DoodleFormat::kTrackSharedVersion, [&](QJsonObject& a) {
        changeTrack(a, 0, [&](QJsonObject& t) {
            QJsonArray frames = t.value(QStringLiteral("frames")).toArray();
            QJsonObject last = frames[1].toObject();
            t[QStringLiteral("sharedLayers")] = last.value(QStringLiteral("layers"));
            t[QStringLiteral("shared")] = idList(second);
            last[QStringLiteral("layers")] = QJsonArray();
            frames[1] = last;
            t[QStringLiteral("frames")] = frames;
        });
    });
    auto held = parse(hidden);
    ASSERT_TRUE(held) << held.error().detail.toStdString();
    doodlebold::testing::expectSavesSafely(held.value().content);
    Document again(held.value().content);
    ASSERT_TRUE(again.setTrackHidden(0, false));
    std::vector<LayerId> expected = second;
    expected.insert(expected.end(), first.begin(), first.end());
    EXPECT_EQ(ownIds(again, 0, 0), expected);
    EXPECT_TRUE(ownIds(again, 0, 1).empty());
    EXPECT_EQ(again.projection().pixel(4, 4), QColor(Qt::red).rgba());
}

// The Layers panel lists the chosen frame's layers alone: the other tracks' stay in the stack, drawn, but aren't listed.
TEST(AnimationTracks, OnlyTheChosenFramesLayersAreListed) {
    Document picture(QSize(32, 32), Qt::white);
    ASSERT_TRUE(picture.addLayer());
    EXPECT_EQ(picture.frameLayers().size(), 2u);  // a picture lists every layer

    Document doc(QSize(32, 32), Qt::white);
    twoTracks(doc);
    const LayerId upper = doc.currentLayerId();
    EXPECT_EQ(doc.frameLayers(), std::vector<LayerId>{upper});
    ASSERT_TRUE(doc.goToCell(0, 0));
    const LayerId red = doc.currentLayerId();
    EXPECT_EQ(doc.frameLayers(), std::vector<LayerId>{red});
    EXPECT_EQ(topLevelCount(doc), 2);  // the upper track's layer is still drawn
    EXPECT_FALSE(doc.inChosenFrame(upper));
    EXPECT_EQ(shown(doc, 0, 0), QColor(Qt::blue).rgba());
    // A new layer is the chosen frame's, and listed.
    const auto added = doc.addLayer();
    ASSERT_TRUE(added);
    EXPECT_EQ(doc.animation().trackOfLayer(added.value()), 0);
    EXPECT_EQ(doc.frameLayers(), (std::vector<LayerId>{red, added.value()}));
}

// Merge Down, moving, deleting and merging every layer stop at the chosen frame's layers, never reaching another track's.
TEST(AnimationTracks, LayerCommandsStayInFrame) {
    Document doc(QSize(32, 32), Qt::white);
    twoTracks(doc);
    const LayerId upper = doc.currentLayerId();
    const LayerId lower = doc.state().layers.root().children.front().props.id;
    const auto refused = [](const EditResult<>& r) { return r ? EditError::NoChange : r.error(); };
    EXPECT_EQ(refused(doc.mergeDown(upper)), EditError::NothingBelow);  // the layer under it is the lower track's
    EXPECT_EQ(refused(doc.transferDown(upper)), EditError::NothingBelow);
    EXPECT_EQ(refused(doc.lowerLayer(upper)), EditError::NoChange);
    EXPECT_EQ(refused(doc.deleteLayer(upper)), EditError::LastLayer);  // a frame keeps a layer
    const int steps = doc.undoStack()->count();

    // A layer moved to the bottom of the frame's rows stays the frame's, over the lower track's.
    const auto added = doc.addLayer();
    ASSERT_TRUE(added);
    ASSERT_TRUE(doc.moveLayers({added.value()}, kNoLayer, 0));
    EXPECT_EQ(doc.frameLayers(), (std::vector<LayerId>{added.value(), upper}));
    EXPECT_EQ(doc.state().layers.root().children.front().props.id, lower);
    EXPECT_EQ(doc.undoStack()->count(), steps + 2);

    // A folder made to hold both is the frame's too, over the lower track's layer.
    const auto holding = doc.addFolderHolding({added.value(), upper});
    ASSERT_TRUE(holding);
    EXPECT_EQ(doc.frameLayers(), std::vector<LayerId>{holding.value()});
    EXPECT_EQ(doc.state().layers.root().children.front().props.id, lower);
    doc.undoStack()->undo();
    doc.setCurrentLayer(added.value());

    // A folder made of it, and the layer taken out again to the frame's bottom, stays the frame's.
    const auto folder = doc.addFolder();
    ASSERT_TRUE(folder);
    ASSERT_TRUE(doc.moveLayers({upper}, folder.value(), 0));
    ASSERT_TRUE(doc.moveLayers({upper}, kNoLayer, 0));
    EXPECT_EQ(doc.animation().trackOfLayer(upper), 1);
    EXPECT_EQ(doc.frameLayers().front(), upper);

    // Merge Visible and Flatten Image merge the frame's layers: the lower track keeps its own.
    ASSERT_TRUE(doc.flattenImage());
    ASSERT_EQ(doc.frameLayers().size(), 1u);
    EXPECT_EQ(doc.animation().trackOfLayer(doc.currentLayerId()), 1);
    EXPECT_EQ(doc.state().layers.root().children.front().props.id, lower);
    EXPECT_EQ(shown(doc, 20, 20), QColor(Qt::green).rgba());
    EXPECT_EQ(shown(doc, 0, 0), QColor(Qt::blue).rgba());
    ASSERT_TRUE(doc.addLayer());
    ASSERT_TRUE(doc.mergeVisible());
    EXPECT_EQ(doc.frameLayers().size(), 1u);
    EXPECT_EQ(doc.state().layers.root().children.front().props.id, lower);
}

namespace {

const AnimationFrame& frameOf(const Document& doc, int track, int frame) {
    return doc.animation().tracks[static_cast<std::size_t>(track)].frames[static_cast<std::size_t>(frame)];
}

}

// Hold Always: a track's last frame shows until the timeline's end, growing and shrinking with the other tracks.
TEST(AnimationTracks, HoldAlwaysReachesEnd) {
    Document doc(QSize(32, 32), Qt::white);
    twoTracks(doc);  // the lower track: two frames of a beat; the upper one, current: one frame
    ASSERT_TRUE(doc.setHoldAlways(0, true));
    EXPECT_TRUE(frameOf(doc, 1, 0).holdAlways);
    EXPECT_EQ(frameOf(doc, 1, 0).hold, 2);
    ASSERT_TRUE(doc.goToCell(0, 1));
    ASSERT_TRUE(doc.newFrame());  // the lower track grows
    EXPECT_EQ(frameOf(doc, 1, 0).hold, 3);
    ASSERT_TRUE(doc.changeHold({0}, +2));
    EXPECT_EQ(frameOf(doc, 1, 0).hold, 5);
    ASSERT_TRUE(doc.deleteFrames({2}));  // and shrinks
    EXPECT_EQ(frameOf(doc, 1, 0).hold, 4);
    const Animation& a = doc.animation();
    EXPECT_EQ(a.totalBeats(), 4);
    EXPECT_EQ(a.tracks[1].totalBeats(), 4);
    EXPECT_EQ(a.tracks[1].frameAtBeat(3), 0);
    EXPECT_EQ(animation_ops::exportedBeat(doc.state(), 3).pixel(0, 0), QColor(Qt::blue).rgba());
    EXPECT_EQ(planAnimationExport(a, doc.size()).beats.size(), 4u);

    // Undone and redone with the edit that changed it.
    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(frameOf(doc, 1, 0).hold, 5);
    ASSERT_TRUE(doc.redo());
    EXPECT_EQ(frameOf(doc, 1, 0).hold, 4);

    // A last frame's alone, and a frame coming after it makes it a plain hold of the length it had.
    EXPECT_EQ(doc.setHoldAlways(0, true).error(), EditError::NoSuchFrame);  // the lower track's first frame
    ASSERT_TRUE(doc.goToCell(1, 0));
    ASSERT_TRUE(doc.newFrame());
    EXPECT_FALSE(frameOf(doc, 1, 0).holdAlways);
    EXPECT_EQ(frameOf(doc, 1, 0).hold, 4);
    EXPECT_EQ(doc.setHoldAlways(0, true).error(), EditError::NoSuchFrame);
    ASSERT_TRUE(doc.undo());
    EXPECT_TRUE(frameOf(doc, 1, 0).holdAlways);

    // A hold set on it does too.
    ASSERT_TRUE(doc.setFramesHold({0}, 2));
    EXPECT_FALSE(frameOf(doc, 1, 0).holdAlways);
    EXPECT_EQ(frameOf(doc, 1, 0).hold, 2);
    ASSERT_TRUE(doc.setHoldAlways(0, true));
    ASSERT_TRUE(doc.setHoldAlways(0, false));  // off: the length it had
    EXPECT_EQ(frameOf(doc, 1, 0).hold, 4);
    EXPECT_EQ(doc.setHoldAlways(0, false).error(), EditError::NoChange);
}

// Two Hold Always frames count as a beat each towards the end, so they don't lengthen each other; the end is the longest other
// track's, or one beat past where they start.
TEST(AnimationTracks, HoldAlwaysIsIndependent) {
    Document doc(QSize(32, 32), Qt::white);
    twoTracks(doc);
    ASSERT_TRUE(doc.setHoldAlways(0, true));
    ASSERT_TRUE(doc.goToCell(0, 1));
    ASSERT_TRUE(doc.setHoldAlways(1, true));  // the lower track's last frame starts at beat 1
    EXPECT_EQ(frameOf(doc, 0, 1).hold, 1);
    EXPECT_EQ(frameOf(doc, 1, 0).hold, 2);
    EXPECT_EQ(doc.animation().totalBeats(), 2);
}

// The file keeps Hold Always; its hold is worked out again as it opens, past kMaxHold if the timeline is longer, while the
// written hold stays in the range every reader takes.
TEST(AnimationFile, HoldAlwaysSurvivesSaving) {
    const doodlebold::testing::EarlierTileCodecs earlier;  // an earlier version's files
    Document doc(QSize(32, 32), Qt::white);
    twoTracks(doc);
    ASSERT_TRUE(doc.setHoldAlways(0, true));
    ASSERT_TRUE(doc.goToCell(0, 0));
    ASSERT_TRUE(doc.setFramesHold({0, 1}, AnimationFrame::kMaxHold));
    const int end = 2 * AnimationFrame::kMaxHold;
    EXPECT_EQ(frameOf(doc, 1, 0).hold, end);
    const QByteArray bytes = saved(doc.content());
    EXPECT_EQ(quint8(bytes[8]), DoodleFormat::kAnimationVersion);
    QJsonObject written;
    asVersion(bytes, DoodleFormat::kAnimationVersion, [&](QJsonObject& a) {
        written = a.value(QStringLiteral("tracks")).toArray()[1].toObject().value(QStringLiteral("frames")).toArray()[0].toObject();
    });
    EXPECT_EQ(written.value(QStringLiteral("hold")).toInt(), AnimationFrame::kMaxHold);
    EXPECT_TRUE(written.value(QStringLiteral("holdAlways")).toBool());
    auto loaded = parse(bytes);
    ASSERT_TRUE(loaded) << loaded.error().detail.toStdString();
    doodlebold::testing::expectSavesSafely(loaded.value().content);
    Document back(loaded.value().content);
    EXPECT_TRUE(frameOf(back, 1, 0).holdAlways);
    EXPECT_EQ(frameOf(back, 1, 0).hold, end);
    EXPECT_FALSE(frameOf(back, 0, 1).holdAlways);
}

namespace {

constexpr int kLongEnd = 2 * AnimationFrame::kMaxHold;  // the beats of longBackground's drawings, past what one hold set by hand may be

// Two drawings held as long as may be on the lower track, and over them one held always, so for kLongEnd beats; the upper track current.
void longBackground(Document& doc) {
    twoTracks(doc);
    ASSERT_TRUE(doc.setHoldAlways(0, true));
    ASSERT_TRUE(doc.goToCell(0, 0));
    ASSERT_TRUE(doc.setFramesHold({0, 1}, AnimationFrame::kMaxHold));
    ASSERT_TRUE(doc.goToCell(1, 0));
}

std::vector<std::vector<int>> holdsOfTracks(const Animation& a) {
    std::vector<std::vector<int>> out;
    for (const AnimationTrack& t : a.tracks) {
        out.emplace_back();
        for (const AnimationFrame& f : t.frames)
            out.back().push_back(f.hold);
    }
    return out;
}

// One frame of a written file, as `change` leaves it.
QByteArray withFrame(const QByteArray& file, int track, int frame, const std::function<void(QJsonObject&)>& change) {
    return asVersion(file, file[8], [&](QJsonObject& a) {
        QJsonArray tracks = a.value(QStringLiteral("tracks")).toArray();
        QJsonObject t = tracks[track].toObject();
        QJsonArray frames = t.value(QStringLiteral("frames")).toArray();
        QJsonObject f = frames[frame].toObject();
        change(f);
        frames[frame] = f;
        t[QStringLiteral("frames")] = frames;
        tracks[track] = t;
        a[QStringLiteral("tracks")] = tracks;
    });
}

}

// A frame that stops being held always keeps the length it had, past a hold set by hand, however it stops and wherever it is copied:
// the file gives every frame the hold it shows for, and undo what was there before.
TEST(AnimationFile, LongPlainHoldsAreSaved) {
    const struct {
        const char* name;
        std::function<bool(Document&)> run;
    } kWays[] = {
        {"a frame after it", [](Document& d) { return d.newFrame().ok(); }},
        {"Hold Always off", [](Document& d) { return d.setHoldAlways(0, false).ok(); }},
        {"duplicated", [](Document& d) { return d.duplicateFrames({0}).ok(); }},
        {"pasted", [](Document& d) { return d.pasteFrames(animation_ops::copiedFrames(d.state(), {0}), 0).ok(); }},
        {"off, then its track duplicated", [](Document& d) { return d.setHoldAlways(0, false).ok() && d.duplicateTrack(1).ok(); }},
    };
    for (const auto& way : kWays) {
        SCOPED_TRACE(way.name);
        Document doc(QSize(32, 32), Qt::white);
        longBackground(doc);
        const std::vector<std::vector<int>> before = holdsOfTracks(doc.animation());
        const int steps = doc.undoStack()->count();
        ASSERT_TRUE(way.run(doc));
        EXPECT_FALSE(frameOf(doc, 1, 0).holdAlways);
        ASSERT_EQ(frameOf(doc, 1, 0).hold, kLongEnd);
        doodlebold::testing::expectSavesSafely(doc.content());
        const auto loaded = parse(saved(doc.content()));
        ASSERT_TRUE(loaded) << loaded.error().detail.toStdString();
        doodlebold::testing::expectSavesSafely(loaded.value().content);
        EXPECT_EQ(holdsOfTracks(loaded.value().content.state.animation), holdsOfTracks(doc.animation()));
        while (doc.undoStack()->count() > 0 && doc.undoStack()->index() > steps)
            ASSERT_TRUE(doc.undo());
        EXPECT_EQ(holdsOfTracks(doc.animation()), before);
        EXPECT_TRUE(frameOf(doc, 1, 0).holdAlways);
    }
}

// The playhead in the part of a long hold past kMaxHold, after which another frame comes: cut in the file, the hold would put that frame
// under the playhead.
TEST(AnimationFile, LongHoldKeepsThePlayhead) {
    Document doc(QSize(32, 32), Qt::white);
    longBackground(doc);
    ASSERT_TRUE(doc.newFrame());
    ASSERT_TRUE(doc.goToBeat(kLongEnd - 1));
    ASSERT_EQ(doc.animation().tracks[1].current, 0);
    doodlebold::testing::expectSavesSafely(doc.content());
    const auto loaded = parse(saved(doc.content()));
    ASSERT_TRUE(loaded) << loaded.error().detail.toStdString();
    EXPECT_EQ(loaded.value().content.state.animation.beat, kLongEnd - 1);
    EXPECT_EQ(loaded.value().content.state.animation.tracks[1].current, 0);
}

// The long hold is beside one that builds from before it take, at the version they read, and only where it is needed: without it, as in
// the files they wrote, the frame opens for the cut hold as it always has.
TEST(AnimationFile, OlderBuildsTakeLongHolds) {
    const doodlebold::testing::EarlierTileCodecs earlier;  // an earlier version's files
    Document doc(QSize(32, 32), Qt::white);
    longBackground(doc);
    const QString key = QStringLiteral("fullHold");
    withFrame(saved(doc.content()), 1, 0, [&](QJsonObject& f) { EXPECT_FALSE(f.contains(key)) << "held always"; });
    ASSERT_TRUE(doc.newFrame());
    const QByteArray bytes = saved(doc.content());
    EXPECT_EQ(quint8(bytes[8]), DoodleFormat::kAnimationVersion);
    withFrame(bytes, 0, 0, [&](QJsonObject& f) { EXPECT_FALSE(f.contains(key)) << "as long as one set by hand"; });
    const QByteArray older = withFrame(bytes, 1, 0, [&](QJsonObject& f) {
        EXPECT_EQ(f.value(QStringLiteral("hold")).toInt(), AnimationFrame::kMaxHold);
        EXPECT_EQ(f.value(key).toInt(), kLongEnd);
        f.remove(key);
    });
    const auto loaded = parse(older);
    ASSERT_TRUE(loaded) << loaded.error().detail.toStdString();
    EXPECT_EQ(loaded.value().content.state.animation.tracks[1].frames[0].hold, AnimationFrame::kMaxHold);
}

// Holds no save writes: one that needs no key of its own, one longer than a track may last, and ones that are so together.
TEST(AnimationFile, WrongLongHoldsAreRefused) {
    Document doc(QSize(32, 32), Qt::white);
    longBackground(doc);
    ASSERT_TRUE(doc.newFrame());
    const QByteArray bytes = saved(doc.content());
    const auto withHold = [&](const QJsonValue& hold) {
        return withFrame(bytes, 1, 0, [&](QJsonObject& f) { f[QStringLiteral("fullHold")] = hold; });
    };
    EXPECT_TRUE(parse(withHold(file_limits::kMaxTrackBeats - 1)));  // and the frame after it, of one beat
    EXPECT_FALSE(parse(withHold(file_limits::kMaxTrackBeats)));
    EXPECT_FALSE(parse(withHold(file_limits::kMaxTrackBeats + 1)));
    EXPECT_FALSE(parse(withHold(AnimationFrame::kMaxHold)));
    EXPECT_FALSE(parse(withHold(-1)));
    EXPECT_FALSE(parse(withHold(QStringLiteral("long"))));
}

// Long holds copied until the track lasts longer than a file can say: the edit is refused, and the canvas still saves.
TEST(AnimationFile, TooLongATrackIsRefused) {
    Document made(QSize(32, 32), Qt::white);
    ASSERT_TRUE(made.newFrame());
    DocumentContent content = made.content();
    content.state.animation.tracks[0].frames[0].hold = file_limits::kMaxTrackBeats / 2 + 1;
    Document doc(content);
    const int steps = doc.undoStack()->count();
    const auto twice = doc.duplicateFrames({0});
    ASSERT_FALSE(twice);
    EXPECT_EQ(twice.error(), EditError::MoreThanAFileHolds);
    EXPECT_EQ(doc.undoStack()->count(), steps);
    EXPECT_EQ(doc.animation().tracks[0].frameCount(), 2);
    doodlebold::testing::expectSavesSafely(doc.content());
}

namespace {

std::vector<int> frameIds(const Document& doc, int track) {
    std::vector<int> out;
    for (const AnimationFrame& f : doc.animation().tracks[static_cast<std::size_t>(track)].frames)
        out.push_back(f.id);
    return out;
}

}

// Frames dragged onto another track move there with their layers and holds; a track left without frames goes, and one undo
// brings it back.
TEST(AnimationTracks, MovedFramesChangeTrack) {
    Document doc(QSize(32, 32), Qt::white);
    twoTracks(doc);  // the lower track: red, green; the upper one: blue in a corner
    const std::vector<int> lower = frameIds(doc, 0), upper = frameIds(doc, 1);
    ASSERT_TRUE(doc.goToCell(0, 1));
    ASSERT_TRUE(doc.changeHold({1}, +1));
    ASSERT_TRUE(doc.moveFramesToTrack({{0, {1}, 0}}, 1, 1));  // the green frame after the blue one
    EXPECT_EQ(frameIds(doc, 0), std::vector<int>{lower[0]});
    EXPECT_EQ(frameIds(doc, 1), (std::vector<int>{upper[0], lower[1]}));
    EXPECT_EQ(doc.animation().tracks[1].holdOf(1), 2);
    EXPECT_EQ(doc.currentTrack(), 1);
    EXPECT_EQ(doc.beat(), 2);  // on the moved frame, after the blue one's two beats
    EXPECT_EQ(shown(doc, 20, 20), QColor(Qt::green).rgba());
    EXPECT_EQ(doc.animation().trackOfLayer(doc.currentLayerId()), 1);
    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(frameIds(doc, 0), lower);
    EXPECT_EQ(frameIds(doc, 1), upper);

    // The upper track's only frame and the lower track's first, onto the lower track's start: the upper track goes.
    ASSERT_TRUE(doc.moveFramesToTrack({{1, {0}, 0}, {0, {0}, 0}}, 0, 0));
    ASSERT_EQ(doc.animation().trackCount(), 1);
    EXPECT_EQ(frameIds(doc, 0), (std::vector<int>{lower[0], upper[0], lower[1]}));  // the lower track's first
    ASSERT_TRUE(doc.undo());
    ASSERT_EQ(doc.animation().trackCount(), 2);
    EXPECT_EQ(doc.animation().tracks[1].name, QStringLiteral("Track 2"));
    EXPECT_EQ(frameIds(doc, 1), upper);
    ASSERT_TRUE(doc.redo());
    EXPECT_EQ(doc.animation().trackCount(), 1);
    ASSERT_TRUE(doc.undo());

    // A locked track refuses, as other edits do, and so does the video's track.
    ASSERT_TRUE(doc.setTrackLocked(0, true));
    EXPECT_EQ(doc.moveFramesToTrack({{1, {0}, 0}}, 0, 0).error(), EditError::TrackLocked);
    EXPECT_EQ(doc.moveFramesToTrack({{0, {0}, 0}}, 1, 0).error(), EditError::TrackLocked);
    ASSERT_TRUE(doc.setTrackLocked(0, false));
}

// New Frame gives one empty layer named as a frame's first, however many the frame it follows has; + Track's frame the same;
// Duplicate Frame copies every layer with its name.
TEST(Animation, NewFrameHasOneLayer) {
    Document doc(QSize(32, 32), Qt::white);
    ASSERT_TRUE(doc.addLayer());
    ASSERT_TRUE(doc.addLayer());
    paint(doc, QRect(0, 0, 8, 8), Qt::red);
    ASSERT_EQ(animation_ops::ownLayers(doc.state(), 0).size(), 3u);
    ASSERT_TRUE(doc.newFrame());
    const auto made = animation_ops::ownLayers(doc.state(), 1);
    ASSERT_EQ(made.size(), 1u);
    EXPECT_EQ(made.front()->props.name, QStringLiteral("Layer1"));
    EXPECT_TRUE(made.front()->pixels.isEmpty());
    EXPECT_EQ(doc.currentLayerId(), made.front()->props.id);
    const auto copied = doc.duplicateFrames({0});
    ASSERT_TRUE(copied);
    const auto copies = animation_ops::ownLayers(doc.state(), copied.value());
    ASSERT_EQ(copies.size(), 3u);
    EXPECT_EQ(copies[2]->props.name, QStringLiteral("Layer3"));
    ASSERT_TRUE(doc.addTrack());
    const auto first = animation_ops::ownLayers(doc.state(), doc.currentTrack(), 0);
    ASSERT_EQ(first.size(), 1u);
    EXPECT_EQ(first.front()->props.name, QStringLiteral("Layer1"));
}

namespace {

// twoTracks with a second layer on the upper track: yellow over its blue in the top-left corner.
void twoLayersOnTop(Document& doc) {
    twoTracks(doc);
    ASSERT_TRUE(doc.addLayer());
    paint(doc, QRect(0, 0, 4, 4), Qt::yellow);
}

// Whether `got` is `want` give or take the rounding of compositing in floats and drawing to 8 bits.
bool closeTo(QRgb got, const QColor& want) {
    constexpr int kRounding = 2;
    const QColor g = QColor::fromRgba(got);
    return std::abs(g.red() - want.red()) <= kRounding && std::abs(g.green() - want.green()) <= kRounding &&
           std::abs(g.blue() - want.blue()) <= kRounding;
}

constexpr int kHalf = 50;  // percent

}

// A track at 50 %: its layers are flattened first (the yellow hides the blue under it), then drawn at half over the tracks below,
// on the canvas, in export and in the frame's picture alike. A track whose layers each faded would show its blue through the
// yellow.
TEST(AnimationTracks, FadedTrackIsFlattened) {
    Document doc(QSize(32, 32), Qt::white);
    twoLayersOnTop(doc);
    EXPECT_FALSE(doc.hasUnderlay());  // every track at full opacity: the canvas is its layers as they are
    ASSERT_TRUE(doc.setTrackOpacity(1, kHalf));
    EXPECT_TRUE(doc.hasUnderlay());
    ASSERT_EQ(doc.beat(), 1);  // the green frame below
    const QImage canvas = doc.displayImage();
    EXPECT_TRUE(closeTo(canvas.pixel(2, 2), QColor(128, 255, 0)));  // yellow alone, half over green
    EXPECT_TRUE(closeTo(canvas.pixel(6, 6), QColor(0, 128, 128)));  // blue, half over green
    EXPECT_EQ(canvas.pixel(20, 20), QColor(Qt::green).rgba());   // nothing of the faded track there
    EXPECT_EQ(doc.projection().pixel(2, 2), QColor(Qt::yellow).rgba());  // what the tools read: the layers as they are
    const QImage exported = animation_ops::exportedBeat(doc.state(), 1);
    for (const QPoint at : {QPoint(2, 2), QPoint(6, 6), QPoint(20, 20)})
        EXPECT_TRUE(closeTo(exported.pixel(at), QColor::fromRgba(canvas.pixel(at))));
    // At beat 0 the lower track shows its red frame, from outside the stack.
    const QImage first = animation_ops::exportedBeat(doc.state(), 0);
    EXPECT_TRUE(closeTo(first.pixel(2, 2), QColor(255, 128, 0)));
    EXPECT_TRUE(closeTo(doc.framePicture(0).pixel(2, 2), QColor(255, 128, 0)));
    ASSERT_TRUE(doc.setTrackOpacity(1, AnimationTrack::kFullOpacity));
    EXPECT_FALSE(doc.hasUnderlay());
    EXPECT_EQ(doc.displayImage().pixel(2, 2), QColor(Qt::yellow).rgba());
}

// Keep Only This Frame: a faded track's layers go into a folder at its opacity, so the picture stays as it was.
TEST(AnimationTracks, KeepOnlyKeepsATracksFade) {
    Document doc(QSize(32, 32), Qt::white);
    twoLayersOnTop(doc);
    ASSERT_TRUE(doc.setTrackOpacity(1, kHalf));
    const QString track = doc.animation().tracks[1].name;
    const LayerId current = doc.currentLayerId();
    const QImage before = doc.displayImage();
    ASSERT_TRUE(doc.keepOnlyCurrentFrame());
    EXPECT_EQ(doc.displayImage(), before);
    EXPECT_EQ(doc.currentLayerId(), current);
    const std::vector<LayerNode>& kept = doc.layers().root().children;
    ASSERT_EQ(kept.size(), 2u);
    EXPECT_FALSE(kept[0].isFolder());
    EXPECT_TRUE(kept[1].isFolder());
    EXPECT_NE(kept[1].props.id, kNoLayer);
    EXPECT_EQ(kept[1].props.name, track);
    EXPECT_EQ(kept[1].props.opacity, kHalf);
    EXPECT_EQ(kept[1].children.size(), 2u);
    doodlebold::testing::expectSavesSafely(doc.content());
    const auto opened = parse(saved(doc.content()));
    ASSERT_TRUE(opened.ok());
    EXPECT_EQ(Document(opened.value().content).displayImage(), before);
    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(doc.animation().tracks[1].opacity, kHalf);
    EXPECT_EQ(doc.displayImage(), before);
}

// Only a faded track with layers there gets a folder: not one at full opacity, nor a hidden one.
TEST(AnimationTracks, KeepOnlyFoldsOnlyFadedTracks) {
    Document doc(QSize(32, 32), Qt::white);
    twoLayersOnTop(doc);
    const auto ids = [&doc] {
        std::vector<LayerId> out;
        for (const LayerNode& n : doc.layers().root().children)
            out.push_back(n.props.id);
        return out;
    };
    std::vector<LayerId> before = ids();
    ASSERT_TRUE(doc.keepOnlyCurrentFrame());
    EXPECT_EQ(ids(), before);
    ASSERT_TRUE(doc.undo());
    ASSERT_TRUE(doc.setTrackOpacity(1, kHalf));
    ASSERT_TRUE(doc.setTrackHidden(1, true));
    before = ids();
    ASSERT_EQ(before.size(), 1u);
    ASSERT_TRUE(doc.keepOnlyCurrentFrame());
    EXPECT_EQ(ids(), before);
}

// The track's folder is one level more: refused where the layers' own folders go as deep as folders may.
TEST(AnimationTracks, KeepOnlyRefusesTooDeepFolders) {
    Document doc(QSize(32, 32), Qt::white);
    ASSERT_TRUE(doc.newFrame());
    LayerId top = doc.currentLayerId();
    for (int i = 0; i < LayerStack::kMaxFolderLevels; ++i)
        top = doc.addFolderHolding({top}).value();
    ASSERT_TRUE(doc.setTrackOpacity(0, kHalf));
    const int steps = doc.undoStack()->count();
    EXPECT_EQ(doc.keepOnlyCurrentFrame().error(), EditError::FoldersTooDeep);
    EXPECT_EQ(doc.undoStack()->count(), steps);
    EXPECT_EQ(doc.frameCount(), 2);
    EXPECT_EQ(doc.layers().root().children.front().props.id, top);
    ASSERT_TRUE(doc.setTrackOpacity(0, AnimationTrack::kFullOpacity));
    EXPECT_TRUE(doc.keepOnlyCurrentFrame());
}

// The track's folder counts: a frame with as many layers as a file holds would make a canvas that can't be saved.
TEST(AnimationTracks, KeepOnlyCountsTheNewFolder) {
    Document doc(QSize(32, 32), Qt::white);
    ASSERT_TRUE(doc.newFrame());
    ASSERT_TRUE(doc.setTrackOpacity(0, kHalf));
    for (const bool full : {false, true}) {
        DocumentState s = doc.state();
        LayerNode folder = s.layers.makeFolder(QStringLiteral("Full"));
        folder.children.assign(static_cast<std::size_t>(file_limits::kMaxLayers - (full ? 1 : 2)), LayerNode{});
        for (LayerNode& n : folder.children)
            n.props.id = s.layers.allocateId();
        s.animation.tracks[0].layers = {folder.props.id};
        s.layers.root().children = {std::move(folder)};
        const EditResult<> kept = animation_ops::keepOnly(s);
        ASSERT_EQ(kept.ok(), !full);
        EXPECT_TRUE(!full || kept.error() == EditError::MoreLayersThanAFile);
    }
}

// While a stroke paints the faded track, the canvas shows what it paints at the track's opacity, as it will be.
TEST(AnimationTracks, FadedTrackStrokeIsFaded) {
    Document doc(QSize(32, 32), Qt::white);
    twoLayersOnTop(doc);
    ASSERT_TRUE(doc.setTrackOpacity(1, kHalf));
    (void)doc.displayImage();
    doc.setPainting(true);
    TiledImage* layer = doc.paintTarget(doc.currentLayerId()).value();
    const QRect dab(10, 0, 4, 4);
    layer->fill(dab, Qt::blue);
    doc.notifyPixelsChanged(doc.currentLayerId(), dab);
    EXPECT_TRUE(closeTo(doc.displayImage().pixel(11, 1), QColor(0, 128, 128)));
    doc.setPainting(false);
}

// A drag on the opacity bar is one undo step; a locked track and a sound track refuse it.
TEST(AnimationTracks, ADragOnATracksOpacityIsOneUndoStep) {
    Document doc(QSize(32, 32), Qt::white);
    twoTracks(doc);
    const int steps = doc.undoStack()->count();
    constexpr int kDrag = 0x51ed;  // a merge key, as the bar's drag has
    for (const int opacity : {80, 60, 40})
        ASSERT_TRUE(doc.setTrackOpacity(1, opacity, kDrag));
    EXPECT_EQ(doc.undoStack()->count(), steps + 1);
    EXPECT_EQ(doc.animation().tracks[1].opacity, 40);
    EXPECT_EQ(doc.setTrackOpacity(1, 40).error(), EditError::NoChange);
    ASSERT_TRUE(doc.setTrackOpacity(1, 500));  // clamped to full
    EXPECT_EQ(doc.animation().tracks[1].opacity, AnimationTrack::kFullOpacity);
    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(doc.animation().tracks[1].opacity, 40);
    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(doc.animation().tracks[1].opacity, AnimationTrack::kFullOpacity);
    EXPECT_FALSE(doc.hasUnderlay());
    ASSERT_TRUE(doc.setTrackLocked(1, true));
    EXPECT_EQ(doc.setTrackOpacity(1, 10).error(), EditError::TrackLocked);
    ASSERT_TRUE(doc.addSound(oneSecond("a.wav")));
    const auto sound = std::ranges::find_if(doc.animation().tracks, [](const AnimationTrack& t) { return t.kind == TrackKind::Sound; });
    EXPECT_EQ(doc.setTrackOpacity(static_cast<int>(sound - doc.animation().tracks.begin()), 10).error(), EditError::NoSuchTrack);
}

// A track's opacity is kept in the file, written only below full: a file without faded tracks is as before.
TEST(AnimationFile, ATracksOpacityIsSavedOnlyBelowFull) {
    Document doc(QSize(32, 32), Qt::white);
    twoTracks(doc);
    constexpr int kFaded = 35;
    ASSERT_TRUE(doc.setTrackOpacity(1, kFaded));
    const QByteArray bytes = saved(doc.content());
    auto loaded = parse(bytes);
    ASSERT_TRUE(loaded) << loaded.error().detail.toStdString();
    Document back(loaded.value().content);
    EXPECT_EQ(back.animation().tracks[0].opacity, AnimationTrack::kFullOpacity);
    EXPECT_EQ(back.animation().tracks[1].opacity, kFaded);
    EXPECT_TRUE(back.hasUnderlay());
    const int version = quint8(bytes[8]);
    QJsonArray tracks;
    asVersion(bytes, version, [&](QJsonObject& a) { tracks = a.value(QStringLiteral("tracks")).toArray(); });
    EXPECT_FALSE(tracks[0].toObject().contains(QStringLiteral("opacity")));
    EXPECT_EQ(tracks[1].toObject().value(QStringLiteral("opacity")).toInt(), kFaded);
    constexpr int kPastFull = 150;
    const QByteArray damaged = asVersion(bytes, version, [](QJsonObject& a) {
        changeTrack(a, 1, [](QJsonObject& t) { t[QStringLiteral("opacity")] = kPastFull; });
    });
    EXPECT_FALSE(parse(damaged));  // refused as a damaged manifest, as a volume past full is
}

// A picture file of an animation (PNG, JPEG, the PSD composite) shows a faded track as the canvas does.
TEST(AnimationTracks, FlatSaveShowsFading) {
    Document doc(QSize(32, 32), Qt::white);
    twoLayersOnTop(doc);
    ASSERT_TRUE(doc.setTrackOpacity(1, kHalf));
    const QImage picture = io::flattenedPicture(doc.content(), false);
    EXPECT_TRUE(closeTo(picture.pixel(2, 2), QColor(128, 255, 0)));  // yellow alone, half over green
    EXPECT_TRUE(closeTo(picture.pixel(6, 6), QColor(0, 128, 128)));
    EXPECT_EQ(picture.pixel(20, 20), QColor(Qt::green).rgb());
}
