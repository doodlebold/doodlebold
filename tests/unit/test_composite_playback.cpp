#include "CompositeTestSupport.h"
#include "FfmpegTestSupport.h"

#include "core/animation/AnimationGif.h"
#include "core/animation/AnimationVideo.h"

#include <QDir>
#include <QFile>

#include <optional>
#include <random>

using namespace doodlebold;
using namespace doodlebold::testing;

// Composites as they play, scrub, show onion skins and export (Composites.h's shownAt, picturesBefore, picturesAfter): as the same
// frames do broken apart, each picture made once however often a block repeats it.
namespace {

const AnimationTrack& trackOf(const Document& doc, int track) {
    return doc.animation().tracks[std::size_t(track)];
}

// The canvas with every block broken apart, for what a block shows to be compared with.
void breakAllApart(Document& doc) {
    for (;;) {
        bool any = false;
        for (int t = 0; t < doc.animation().trackCount() && !any; ++t)
            for (int f = 0; f < trackOf(doc, t).frameCount() && !any; ++f)
                if (trackOf(doc, t).frames[std::size_t(f)].isBlock()) {
                    ASSERT_TRUE(doc.breakApart(t, f).ok());
                    any = true;
                }
        if (!any)
            return;
    }
}

// Three frames made a composite, its block played `times` times, after a frame of its own and before another.
void loopOfThree(Document& doc, int times) {
    drawFrames(doc, 5, 10);
    ASSERT_TRUE(doc.makeComposite(cellsOf(0, {1, 2, 3})).ok());
    ASSERT_TRUE(doc.repeatComposite(0, 1, times).ok());
    ASSERT_TRUE(doc.goToBeat(0).ok());
}

void letGoOfAll(const Document& doc) {
    for (const animation_ops::FramePlace& p : animation_ops::everyFrame(doc.animation()))
        if (p.frame().layers)
            FrameStore::shared()->letGo(p.frame().layers);
}

// Whether Break Apart gives the same picture to the last bit. It can't where a faded track's block shows several frames, which that
// track's opacity fades together, or a faded one, whose two fades become one whole percent.
bool sameWhenBroken(const Animation& a) {
    return std::ranges::all_of(a.tracks, [&a](const AnimationTrack& t) {
        return !t.faded() || std::ranges::all_of(t.frames, [&a](const AnimationFrame& f) {
            const CompositeHandle c = a.composite(f.composite);
            return !c || (c->tracks.size() == 1 && !c->tracks.front().faded());
        });
    });
}

// Composites of a random few frames, some faded or hidden inside, on faded and hidden tracks, on two tracks at once, cut part-way.
void randomComposites(Document& doc, std::mt19937& random) {
    const auto upTo = [&random](int n) { return int(random() % unsigned(n)); };
    drawTwoTracks(doc);
    if (upTo(2)) {
        ASSERT_TRUE(doc.setTrackOpacity(1, 40 + upTo(50)).ok());
    }
    if (upTo(3) == 0) {
        ASSERT_TRUE(doc.newFrame().ok());  // an empty one, which the plan's longer runs pass over
    }
    std::vector<animation_ops::FrameCell> cells = cellsOf(0, {1, 2, 3});
    if (upTo(2))
        cells.push_back({1, upTo(3)});
    const auto made = doc.makeComposite(cells);
    ASSERT_TRUE(made.ok());
    // Where the block went: the lower track's second frame. A hold it has already is no change.
    (void)doc.goToCell(0, 1);
    ASSERT_TRUE(trackOf(doc, 0).frames[1].isBlock());
    (void)doc.setFramesHold({1}, 3 + upTo(20));
    if (upTo(2)) {
        ASSERT_TRUE(doc.placeComposite(made.value(), -1, 0).ok());
        (void)doc.setFramesHold({0}, 2 + upTo(15));
    }
    const auto copy = doc.duplicateComposites({made.value()});
    ASSERT_TRUE(copy.ok());
    ASSERT_TRUE(doc.placeComposite(copy.value().front(), 0, trackOf(doc, 0).frameCount()).ok());
    (void)doc.setTrackOpacity(upTo(doc.animation().trackCount()), 30 + upTo(60));
    if (upTo(3) == 0) {
        (void)doc.setTrackHidden(upTo(doc.animation().trackCount()), true);
    }
    (void)doc.goToBeat(upTo(doc.animation().totalBeats()));
}

#ifndef Q_OS_WIN
struct Sent {
    QByteArray frames;  // every beat's, as a video gets them
    int composed = 0;
};

// Export Video with a stand-in for FFmpeg that keeps what it is sent.
Sent sentToVideo(const Document& doc, qint64 keptBytes = kKeptPictureBytes) {
    Sent sent;
    QTemporaryDir dir;
    const QString into = dir.filePath(QStringLiteral("frames.rgba"));
    FfmpegTools tools;
    tools.ffmpeg = dir.filePath(QStringLiteral("ffmpeg"));
    tools.encoders = {QStringLiteral("libx264")};
    QFile program(tools.ffmpeg);
    EXPECT_TRUE(program.open(QIODevice::WriteOnly));
    program.write("#!/bin/sh\nexec cat > '" + into.toUtf8() + "'\n");
    program.close();
    program.setPermissions(program.permissions() | QFileDevice::ExeOwner | QFileDevice::ExeUser);
    EncodeSettings settings;
    settings.output = dir.filePath(QStringLiteral("a.mp4"));
    const AnimationExportResult done = exportAnimation(
        tools, planAnimationExport(doc.animation(), doc.size()), settings, {},
        [&](int beat) {
            ++sent.composed;
            return animation_ops::exportedBeat(doc.state(), beat);
        },
        {}, keptBytes);
    EXPECT_TRUE(done.ok) << done.error.toStdString();
    QFile frames(into);
    EXPECT_TRUE(frames.open(QIODevice::ReadOnly));
    sent.frames = frames.readAll();
    return sent;
}
#endif

struct Gif {
    AnimationExportResult done;
    QByteArray file;
    int composed = 0;
    int written = 0;  // PNG files left in the work folder
};

// The plan's GIF, by the real FFmpeg.
Gif exportedGif(const Document& doc, const GifExportPlan& plan, const GifExportSettings& settings, const VideoProgress& progress = {}) {
    Gif gif;
    QTemporaryDir dir, work;
    const QString path = dir.filePath(QStringLiteral("a.gif"));
    gif.done = exportGif(
        *test::systemFfmpeg(), plan, settings, path, work.path(),
        [&](int beat) {
            ++gif.composed;
            return settings.transparent ? animation_ops::exportedBeatClear(doc.state(), beat)
                                        : animation_ops::exportedBeat(doc.state(), beat);
        },
        progress);
    gif.written = int(QDir(work.path()).entryList({QStringLiteral("p*.png")}).size()) -
                  int(QFile::exists(work.filePath(QStringLiteral("palette.png"))));
    if (QFile file(path); file.open(QIODevice::ReadOnly))
        gif.file = file.readAll();
    return gif;
}

// The same plan with every beat a frame of its own that is like no other, so each picture is composed and written as it comes.
GifExportPlan nothingAlike(GifExportPlan plan) {
    const int beats = plan.animation.totalBeats();
    plan.animation = {};
    AnimationTrack track;
    for (int id = 1; id <= beats; ++id) {
        AnimationFrame frame;
        frame.id = id;
        track.frames.push_back(frame);
    }
    plan.animation.tracks = {track};
    return plan;
}

}

TEST(CompositePlayback, GifMatchesEachWritten) {
    if (!test::systemFfmpeg())
        GTEST_SKIP() << "no FFmpeg on this machine";
    constexpr int kCanvases = 12;  // each at one of the rates, so the test takes seconds
    int reused = 0;
    for (int seed = 0; seed < kCanvases; ++seed) {
        SCOPED_TRACE(seed);
        std::mt19937 random(unsigned(seed) + 1);
        const Store store(seed % 2);
        Document doc(kCompositeCanvas, seed % 3 ? QColor(Qt::white) : QColor(Qt::transparent));
        randomComposites(doc, random);
        if (HasFatalFailure())
            return;
        if (seed % 4 == 3)
            breakAllApart(doc);
        const double rates[] = {doc.animation().fps, 8.0, GifExportSettings::kMostFps};
        for (const bool transparent : {false, true}) {
            GifExportSettings settings;
            settings.fps = rates[seed / 2 % 3];
            settings.transparent = transparent;
            settings.dither = seed % 2;
            settings.scale = seed % 5 ? GifExportSettings::kFullScale : 50;
            SCOPED_TRACE(::testing::Message() << settings.fps << " fps, transparent " << transparent);
            const GifExportPlan plan = planGifExport(doc.animation(), doc.size(), settings);
            const Gif gif = exportedGif(doc, plan, settings);
            const Gif each = exportedGif(doc, nothingAlike(plan), settings);
            ASSERT_TRUE(gif.done.ok) << gif.done.error.toStdString();
            ASSERT_EQ(each.composed, int(plan.pictures.size()));
            EXPECT_FALSE(gif.file.isEmpty());
            EXPECT_TRUE(gif.file == each.file) << gif.file.size() << " bytes, not the " << each.file.size() << " of each written";
            EXPECT_EQ(gif.written, gif.composed);
            reused += each.composed - gif.composed;
        }
    }
    EXPECT_GT(reused, kCanvases);
}

// Every repeat of a loop, a block's or its frames copied, counts as a step but writes nothing; Cancel among them stops the export.
TEST(CompositePlayback, GifRepeatsAreWrittenOnce) {
    if (!test::systemFfmpeg())
        GTEST_SKIP() << "no FFmpeg on this machine";
    Document doc(kCompositeCanvas, Qt::white);
    loopOfThree(doc, 20);
    GifExportSettings settings;
    settings.fps = doc.animation().fps;
    for (const bool apart : {false, true}) {
        SCOPED_TRACE(apart ? "broken apart" : "a block");
        if (apart) {
            breakAllApart(doc);
            (void)doc.goToBeat(0);  // before the loop: the frame at the playhead is like no other, and would be made once more
        }
        const GifExportPlan plan = planGifExport(doc.animation(), doc.size(), settings);
        const int pictures = int(plan.pictures.size());
        ASSERT_EQ(pictures, 1 + 20 * 3 + 1);
        std::vector<int> steps;
        const Gif gif = exportedGif(doc, plan, settings, [&](int done, int total) {
            EXPECT_EQ(total, pictures + kGifFfmpegSteps);
            if (steps.empty() || steps.back() != done)
                steps.push_back(done);
            return true;
        });
        ASSERT_TRUE(gif.done.ok) << gif.done.error.toStdString();
        EXPECT_EQ(gif.composed, 1 + 3 + 1) << "the frames before and after, and the composite's three";
        EXPECT_EQ(gif.written, gif.composed);
        EXPECT_TRUE(std::ranges::is_sorted(steps));
        EXPECT_EQ(steps.back(), pictures + kGifFfmpegSteps);

        constexpr int kStopAt = 30;
        const Gif stopped = exportedGif(doc, plan, settings, [](int done, int) { return done < kStopAt; });
        EXPECT_TRUE(stopped.done.cancelled);
        EXPECT_FALSE(stopped.done.ok);
        EXPECT_TRUE(stopped.file.isEmpty());
    }
}

#ifndef Q_OS_WIN
TEST(CompositePlayback, VideoMatchesBrokenApart) {
    constexpr int kCanvases = 60;
    int compared = 0;
    for (int seed = 0; seed < kCanvases; ++seed) {
        SCOPED_TRACE(seed);
        std::mt19937 random(unsigned(seed) + 1);
        const Store store(seed % 2);
        Document doc(kCompositeCanvas, Qt::white);
        randomComposites(doc, random);
        if (HasFatalFailure())
            return;
        const std::vector<QImage> blocks = pictures(doc.state());
        const Sent sent = sentToVideo(doc);
        QByteArray each;
        for (const QImage& picture : blocks) {
            const QImage bytes = picture.convertToFormat(QImage::Format_RGBA8888);
            each.append(reinterpret_cast<const char*>(bytes.constBits()), bytes.sizeInBytes());
        }
        EXPECT_EQ(sent.frames, each) << "each beat's own picture";
        const QByteArray fewKept = sentToVideo(doc, 2 * blocks.front().sizeInBytes()).frames;
        EXPECT_EQ(fewKept, each) << "with room for two pictures";
        if (!sameWhenBroken(doc.animation()))
            continue;
        ++compared;
        breakAllApart(doc);
        expectSamePictures(blocks, pictures(doc.state()), "each beat");
        EXPECT_EQ(sentToVideo(doc).frames, each) << "broken apart";
    }
    EXPECT_GT(compared, kCanvases / 4);
}

TEST(CompositePlayback, RepeatsAreComposedOnce) {
    Document doc(kCompositeCanvas, Qt::white);
    loopOfThree(doc, 20);
    EXPECT_EQ(sentToVideo(doc).composed, 1 + 3 + 1) << "the frames before and after, and the composite's three";
}

// Two composites that look the same but for a track's opacity inside are two pictures.
TEST(CompositePlayback, AnInnerFadeIsAnotherPicture) {
    Document doc(kCompositeCanvas, Qt::white);
    drawTwoTracks(doc);
    std::vector<animation_ops::FrameCell> cells = cellsOf(0, {0});
    cells.push_back({1, 0});
    const auto made = doc.makeComposite(cells);
    ASSERT_TRUE(made.ok());
    const auto copy = doc.duplicateComposites({made.value()});
    ASSERT_TRUE(copy.ok());
    ASSERT_TRUE(doc.openComposite(copy.value().front()).ok());
    ASSERT_TRUE(doc.setTrackOpacity(1, 40).ok());
    ASSERT_TRUE(doc.closeComposite().ok());
    ASSERT_TRUE(doc.placeComposite(copy.value().front(), 0, 1).ok());
    const Sent sent = sentToVideo(doc);
    breakAllApart(doc);
    EXPECT_EQ(sent.frames, sentToVideo(doc).frames);
}
#endif

TEST(CompositePlayback, APictureLastsWhileItShows) {
    Document doc(kCompositeCanvas, Qt::white);
    drawFrames(doc, 3, 10);
    ASSERT_TRUE(doc.setFramesHold({1}, 2).ok());
    ASSERT_TRUE(doc.makeComposite(cellsOf(0, {0, 1})).ok());
    ASSERT_TRUE(doc.repeatComposite(0, 0, 2).ok());
    const AnimationExportPlan plan = planAnimationExport(doc.animation(), doc.size());
    EXPECT_EQ(plan.beats, (std::vector<int>{0, 1, 1, 3, 4, 4, 6}));
    EXPECT_EQ(plan.pictures, plan.beats);
    GifExportSettings settings;
    settings.fps = doc.animation().fps;
    std::vector<int> beats;
    for (const GifPicture& p : planGifExport(doc.animation(), doc.size(), settings).pictures)
        beats.push_back(p.beat);
    EXPECT_EQ(beats, (std::vector<int>{0, 1, 3, 4, 6}));
}

// A composite of one picture plays as one held frame does.
TEST(CompositePlayback, AStillIsOnePicture) {
    Document doc(kCompositeCanvas, Qt::white);
    drawFrames(doc, 2, 10);
    ASSERT_TRUE(doc.makeComposite(cellsOf(0, {0})).ok());
    ASSERT_TRUE(doc.repeatComposite(0, 0, 4).ok());
    EXPECT_EQ(planAnimationExport(doc.animation(), doc.size()).beats, (std::vector<int>{0, 0, 0, 0, 4}));
}

// What a beat reads is the frames inside, the same ones at every repeat.
TEST(CompositePlayback, RepeatsReadTheSameFrames) {
    Document doc(kCompositeCanvas, Qt::white);
    loopOfThree(doc, 5);
    constexpr int kLoop = 3;
    for (int beat = 1; beat <= kLoop; ++beat) {
        const std::vector<FrameHandle> first = animation_ops::handlesAt(doc.state(), beat);
        ASSERT_EQ(first.size(), 1u) << "beat " << beat;
        for (int repeat = 1; repeat < 5; ++repeat)
            EXPECT_EQ(animation_ops::handlesAt(doc.state(), beat + repeat * kLoop), first);
    }
}

// A beat inside a block whose frame isn't in memory shows from its preview and never waits for the disk; then the frame comes.
TEST(CompositePlayback, ScrubbingShowsPreviews) {
    const Store store(true);
    Document doc(kCompositeCanvas, Qt::white);
    loopOfThree(doc, 5);
    ASSERT_TRUE(doc.goToFrame(2).ok());
    ASSERT_TRUE(doc.addFrames(8).ok());  // past the read-ahead's near frames
    for (const int beat : {2, 9, 4}) {
        SCOPED_TRACE(beat);
        const int from = doc.beat();
        ASSERT_TRUE(doc.goToBeat(beat).ok());
        const QImage whole = doc.displayImage().copy();
        ASSERT_TRUE(doc.goToBeat(from).ok());
        FrameStore::shared()->waitForWork();
        doc.waitForReadAhead();
        letGoOfAll(doc);
        ASSERT_TRUE(doc.scrubTo(beat).ok());
        EXPECT_EQ(doc.beat(), from) << "waited for the frame";
        EXPECT_EQ(doc.shownBeat(), beat);
        const QImage shown = doc.displayImage().copy();
        QImage paper(shown.size(), shown.format());
        paper.fill(Qt::white);
        EXPECT_NE(shown, paper) << "the block shows nothing";
        doc.waitForReadAhead();
        EXPECT_EQ(doc.beat(), beat);
        EXPECT_EQ(doc.displayImage(), whole);
        ASSERT_TRUE(doc.goToBeat(from).ok());
    }
}

// From previews, a faded track's block is faded whole: the upper of its two frames hides the lower one all the same.
TEST(CompositePlayback, PreviewsFadeABlockWhole) {
    const Store store(true);
    Document doc(kCompositeCanvas, Qt::white);
    const auto fill = [&doc](const QColor& colour) {
        const LayerId id = doc.currentLayerId();
        TiledImage* target = doc.paintTarget(id).value();
        target->fill(QRect(QPoint(0, 0), kCompositeCanvas), colour);
        doc.commitPixelEdit(id, {}, QStringLiteral("Fill"));
    };
    fill(Qt::red);
    ASSERT_TRUE(doc.addTrack().ok());
    fill(Qt::blue);
    std::vector<animation_ops::FrameCell> cells = cellsOf(0, {0});
    cells.push_back({1, 0});
    ASSERT_TRUE(doc.makeComposite(cells).ok());
    ASSERT_TRUE(doc.setTrackOpacity(0, 50).ok());
    ASSERT_TRUE(doc.newFrame().ok());
    ASSERT_TRUE(doc.addFrames(8).ok());  // past the read-ahead's near frames
    FrameStore::shared()->waitForWork();
    doc.waitForReadAhead();
    letGoOfAll(doc);
    ASSERT_TRUE(doc.scrubTo(0).ok());
    ASSERT_NE(doc.beat(), 0) << "it was in memory: nothing shown from previews";
    const QColor shown = doc.displayImage().pixelColor(20, 20);
    EXPECT_NEAR(shown.red(), 128, 2);
    EXPECT_NEAR(shown.green(), 128, 2);
    EXPECT_NEAR(shown.blue(), 255, 2) << "the red frame shows through the blue one";
}

// At every beat the onion skins are those of the same frames broken apart, over the ends of repeats and of the block, and with frames
// held inside and the block cut while one is.
TEST(CompositePlayback, OnionSkinsStepInside) {
    for (const bool held : {false, true}) {
        SCOPED_TRACE(held);
        const Store store(held);
        Document doc(kCompositeCanvas, Qt::white);
        if (held) {
            drawFrames(doc, 5, 10);
            ASSERT_TRUE(doc.setFramesHold({1}, 3).ok());
            ASSERT_TRUE(doc.setFramesHold({3}, 2).ok());
            ASSERT_TRUE(doc.makeComposite(cellsOf(0, {1, 2, 3})).ok());
            ASSERT_TRUE(doc.setFramesHold({1}, 2 * 6 + 2).ok());  // two repeats of six beats, and two of the first frame's three
            ASSERT_TRUE(doc.goToBeat(0).ok());
        } else {
            loopOfThree(doc, 3);
        }
        TimelineView view = doc.animation().view;
        view.onionSkin = true;
        view.onionBefore = 3;
        view.onionAfter = 2;
        doc.setTimelineView(view);
        std::vector<QImage> blocks;
        std::vector<std::size_t> skins;
        const auto look = [&] {
            for (int beat = 0; beat < doc.animation().totalBeats(); ++beat) {
                ASSERT_TRUE(doc.goToBeat(beat).ok() || doc.beat() == beat);
                blocks.push_back(doc.displayImage().copy());
                skins.push_back(animation_ops::onionSkins(doc.state()).size());
            }
        };
        look();
        const std::vector<QImage> inBlock = std::exchange(blocks, {});
        const std::vector<std::size_t> skinsInBlock = std::exchange(skins, {});
        EXPECT_EQ(skinsInBlock[5], 5u);  // in the middle: all it asks for
        breakAllApart(doc);
        look();
        expectSamePictures(inBlock, blocks, "onion skins");
        EXPECT_EQ(skinsInBlock, skins);
    }
}

// A frame held inside goes on being one picture, and so does a composite of one: neither is its own neighbour.
TEST(CompositePlayback, OnionSkinsPassAStillOver) {
    Document doc(kCompositeCanvas, Qt::white);
    drawFrames(doc, 3, 10);
    ASSERT_TRUE(doc.makeComposite(cellsOf(0, {1})).ok());
    ASSERT_TRUE(doc.setFramesHold({1}, AnimationFrame::kMaxBlockBeats).ok());
    const Animation& a = doc.animation();
    const AnimationTrack& t = trackOf(doc, 0);
    const auto before = animation_ops::picturesBefore(a, t, 500, 4), after = animation_ops::picturesAfter(a, t, 500, 4);
    ASSERT_EQ(before.size(), 1u);
    ASSERT_EQ(after.size(), 1u);
    EXPECT_EQ(before[0][0].frame, &t.frames[0]);
    EXPECT_EQ(after[0][0].frame, &t.frames[2]);
}

// Moving over the beats a frame inside is held for leaves the stack alone, as over those of an ordinary held frame.
TEST(CompositePlayback, AHeldPictureStaysLoaded) {
    Document doc(kCompositeCanvas, Qt::white);
    drawFrames(doc, 2, 10);
    ASSERT_TRUE(doc.setFramesHold({0}, 3).ok());
    ASSERT_TRUE(doc.makeComposite(cellsOf(0, {0, 1})).ok());
    ASSERT_TRUE(doc.repeatComposite(0, 0, 2).ok());
    ASSERT_TRUE(doc.goToBeat(4).ok());
    const std::vector<LayerId> loaded = trackOf(doc, 0).layers;
    ASSERT_TRUE(doc.goToBeat(6).ok());
    EXPECT_EQ(trackOf(doc, 0).layers, loaded);
    ASSERT_TRUE(doc.goToBeat(7).ok());
    EXPECT_NE(trackOf(doc, 0).layers, loaded);
    ASSERT_TRUE(doc.goToBeat(2).ok());
    EXPECT_NE(trackOf(doc, 0).layers, loaded);
    expectWhole(doc.state());
}

// A block's thumbnail is its composite's first picture, wherever the playhead is, as that frame's own was.
TEST(CompositePlayback, AThumbnailIsTheFirstPicture) {
    constexpr int kHeight = 40;  // px
    Document doc(kCompositeCanvas, Qt::white);
    drawFrames(doc, 4, 10);
    ASSERT_TRUE(doc.goToFrame(0).ok());
    const QImage own = doc.cellThumbnail(0, 1, kHeight);
    ASSERT_TRUE(doc.makeComposite(cellsOf(0, {1, 2, 3})).ok());
    for (const int beat : {0, 1, 2, 3}) {
        (void)doc.goToBeat(beat);
        EXPECT_EQ(doc.cellThumbnail(0, 1, kHeight), own) << "playhead at " << beat;
    }
}
