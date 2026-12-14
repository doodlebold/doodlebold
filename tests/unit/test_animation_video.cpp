#include "FfmpegTestSupport.h"

#include "core/animation/AnimationVideo.h"
#include "core/document/Document.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include <optional>

using namespace doodlebold;

namespace {

// A second of 48 kHz stereo silence as a WAV file.
QByteArray silentWav(double seconds) {
    const auto frames = static_cast<quint32>(48000 * seconds);
    const quint32 data = frames * 4;
    QByteArray out;
    const auto u32 = [&](quint32 v) { out.append(reinterpret_cast<const char*>(&v), 4); };
    const auto u16 = [&](quint16 v) { out.append(reinterpret_cast<const char*>(&v), 2); };
    out.append("RIFF");
    u32(36 + data);
    out.append("WAVEfmt ");
    u32(16);
    u16(1);
    u16(2);
    u32(48000);
    u32(48000 * 4);
    u16(4);
    u16(16);
    out.append("data");
    u32(data);
    out.append(QByteArray(static_cast<qsizetype>(data), '\0'));
    return out;
}

}

TEST(AnimationVideo, ExportPlanHoldsEachFrameForItsBeats) {
    Animation a;
    a.tracks.resize(1);
    a.tracks[0].frames.resize(3);
    a.tracks[0].frames[0].hold = 2;
    a.tracks[0].frames[2].hold = 3;
    a.fps = 12;
    const AnimationExportPlan plan = planAnimationExport(a, QSize(40, 30));
    // Each beat names the first beat showing the same frames, whose picture it reuses.
    EXPECT_EQ(plan.beats, (std::vector<int>{0, 0, 2, 3, 3, 3}));
    // A second track changing at beat 1 splits the first frame's beats; a hidden one changes nothing.
    AnimationTrack over;
    over.frames.resize(2);
    a.tracks.push_back(over);
    EXPECT_EQ(planAnimationExport(a, QSize(40, 30)).beats, (std::vector<int>{0, 1, 2, 3, 3, 3}));
    a.tracks[1].hidden = true;
    EXPECT_EQ(planAnimationExport(a, QSize(40, 30)).beats, (std::vector<int>{0, 0, 2, 3, 3, 3}));
    EXPECT_EQ(plan.rate, (FrameRate{12, 1}));
    EXPECT_DOUBLE_EQ(plan.seconds(), 0.5);
    EXPECT_EQ(planAnimationExport(Animation{}, QSize(4, 4)).beats, std::vector<int>{0});
}

TEST(AnimationVideo, FractionalRatesBecomeFractions) {
    EXPECT_EQ(frameRateOf(24), (FrameRate{24, 1}));
    EXPECT_EQ(frameRateOf(23.976), (FrameRate{2997, 125}));
}

TEST(AnimationVideo, SoundClipsAreDelayedToTheirBeatsAndMixed) {
    QTemporaryDir dir;
    SoundClip a;
    a.id = 1;
    a.name = QStringLiteral("a.wav");
    a.data = std::make_shared<const QByteArray>(silentWav(0.2));
    a.startBeat = 6;
    SoundClip late = a;
    late.id = 2;
    late.startBeat = 200;  // after the end: left out
    const AudioPlan plan = soundClipsPlan({a, late}, {}, 12, 2.0, dir.path());
    ASSERT_EQ(plan.inputs.size(), 1);
    EXPECT_TRUE(QFile::exists(plan.inputs[0]));
    EXPECT_TRUE(plan.filterGraph.contains(QStringLiteral("adelay=500|500")));
    EXPECT_TRUE(plan.filterGraph.contains(QStringLiteral("amix=inputs=1")));
    EXPECT_EQ(plan.output, QStringLiteral("mix"));
    EXPECT_TRUE(soundClipsPlan({}, {}, 12, 2.0, dir.path()).isEmpty());
    // A trimmed clip plays only its part.
    a.seconds = 0.2;
    a.trimStart = 0.05;
    a.trimEnd = 0.1;
    EXPECT_TRUE(
        soundClipsPlan({a}, {}, 12, 2.0, dir.path()).filterGraph.contains(QStringLiteral("atrim=start=0.050000:duration=0.050000,")));
}

TEST(AnimationVideo, PicturesAreFittedIntoTheCanvas) {
    EXPECT_EQ(fittedSize(QSize(1920, 1080), QSize(2000, 2000)), QSize(2000, 1125));
    EXPECT_EQ(fittedSize(QSize(100, 400), QSize(200, 200)), QSize(50, 200));
    VideoReference v;
    v.path = QStringLiteral("/v/walk.mp4");
    v.sourceSize = QSize(1920, 1080);
    v.fps = 16;
    const QStringList args = videoExtractArguments(v, QSize(2000, 1125), QStringLiteral("/cache/x"));
    EXPECT_TRUE(args.contains(QStringLiteral("fps=16.000000,scale=2000:1125:flags=bicubic")));
    EXPECT_TRUE(args.last().endsWith(QStringLiteral("%06d.jpg")));
    v.lossless = true;
    EXPECT_TRUE(videoExtractArguments(v, QSize(2000, 1125), QStringLiteral("/cache/x")).last().endsWith(QStringLiteral("%06d.png")));
}

// Add Video's smaller size and lower rate: the pictures read at a share of the size fitted into the canvas, and every 2nd or 3rd
// of the pictures at the timeline's rate, counted so the last covers the beats that are left.
TEST(AnimationVideo, ASmallerSizeAndEveryNthPictureAreWhatIsRead) {
    VideoReference v;
    v.path = QStringLiteral("/v/walk.mp4");
    v.sourceSize = QSize(1920, 1080);
    const QSize canvas(2000, 1125);
    EXPECT_EQ(pictureSize(v, canvas), QSize(2000, 1125));
    v.scale = 75;
    EXPECT_EQ(pictureSize(v, canvas), QSize(1500, 844));
    v.scale = 50;
    EXPECT_EQ(pictureSize(v, canvas), QSize(1000, 563));
    v.seconds = 2.1;
    v.fps = 12;
    EXPECT_EQ(v.beatCount(), 25);
    EXPECT_EQ(v.pictureCount(), 25);
    v.step = 2;
    EXPECT_EQ(v.pictureCount(), 13);
    v.step = 3;
    EXPECT_EQ(v.pictureCount(), 9);
    EXPECT_EQ(v.beatCount(), 25);  // the timeline keeps its beats
    EXPECT_TRUE(videoExtractArguments(v, canvas, QStringLiteral("/cache/x"))
                    .contains(QStringLiteral("fps=12.000000,select='not(mod(n\\,3))',setpts=N/(12.000000/3*TB),fps=12.000000/3,"
                                             "scale=1000:563:flags=bicubic")));
}

namespace {

VideoReference patternAt12(const QString& file, int step, int scale) {
    VideoReference v;
    v.path = file;
    v.sourceSize = QSize(64, 48);
    v.sourceFps = 30;
    v.seconds = 2.1;
    v.fps = 12;
    v.step = step;
    v.scale = scale;
    v.lossless = true;  // PNG, so pictures can be compared to the bit
    return v;
}

}

TEST(AnimationVideo, EveryThirdPictureIsThePictureAtItsBeatAndHalfSizeIsScaledUp) {
    const auto& tools = test::systemFfmpeg();
    if (!tools)
        GTEST_SKIP() << "no FFmpeg on this machine";
    QTemporaryDir dir;
    const auto file = test::movingPatternVideo(*tools, dir.path());
    ASSERT_TRUE(file);
    const QString cache = dir.filePath(QStringLiteral("cache"));
    VideoFrames every(patternAt12(*file, 1, VideoReference::kFullScale), QSize(64, 48), cache);
    VideoFrames third(patternAt12(*file, 3, VideoReference::kFullScale), QSize(64, 48), cache);
    VideoFrames half(patternAt12(*file, 1, 50), QSize(64, 48), cache);
    EXPECT_NE(every.folder(), third.folder());
    EXPECT_NE(every.folder(), half.folder());
    for (VideoFrames* frames : {&every, &third, &half})
        ASSERT_TRUE(frames->extract(*tools, {}));
    // FFmpeg wrote as many as are counted: the ninth covers beat 24, the one left after eight of 3.
    EXPECT_TRUE(QFile::exists(every.picturePath(24)));
    EXPECT_FALSE(QFile::exists(every.picturePath(25)));
    EXPECT_TRUE(QFile::exists(third.picturePath(8)));
    EXPECT_FALSE(QFile::exists(third.picturePath(9)));
    for (int i = 0; i < 9; ++i)
        EXPECT_EQ(third.picture(i), every.picture(i * 3)) << "picture " << i;
    // At half the size: a 32 × 24 picture, scaled up to fill the canvas.
    EXPECT_EQ(QImage(half.picturePath(0)).size(), QSize(32, 24));
    EXPECT_EQ(half.picture(0).size(), QSize(64, 48));
}

TEST(AnimationVideo, TheEstimateOfWhatFramesTakeComesFromTheVideosPictures) {
    const auto& tools = test::systemFfmpeg();
    if (!tools)
        GTEST_SKIP() << "no FFmpeg on this machine";
    QTemporaryDir dir;
    const auto file = test::movingPatternVideo(*tools, dir.path());
    ASSERT_TRUE(file);
    const auto costs = estimateFrameCosts(*tools, patternAt12(*file, 1, VideoReference::kFullScale), QSize(64, 48), {100, 50});
    ASSERT_TRUE(costs) << costs.error().toStdString();
    for (const std::vector<FrameCost>* cache : {&costs.value().jpeg, &costs.value().lossless}) {
        ASSERT_EQ(cache->size(), 2u);
        for (const FrameCost& c : *cache) {
            EXPECT_GT(c.storeBytes, 0);
            EXPECT_GT(c.fileBytes, 0);
        }
        // Each scale packs its own picture. (Whether the half-size one is the smaller isn't asked here: on a 64 × 48 test
        // pattern, one tile, it needn't be; on 1080p video it is, by 21 to 58 % in the file.)
        EXPECT_NE((*cache)[1].fileBytes, (*cache)[0].fileBytes);
    }
    EXPECT_NE(costs.value().jpeg[0].fileBytes, costs.value().lossless[0].fileBytes);  // the JPEG's and the PNG's pictures
    EXPECT_FALSE(estimateFrameCosts(*tools, patternAt12(dir.filePath(QStringLiteral("none.mp4")), 1, 100), QSize(64, 48), {100}));
}

TEST(AnimationVideo, AnExportedAnimationComesBackAsAVideoUnderTheFrames) {
    const auto& tools = test::systemFfmpeg();
    if (!tools)
        GTEST_SKIP() << "no FFmpeg on this machine";
    QTemporaryDir dir;
    Document doc(QSize(64, 48), Qt::white);
    ASSERT_TRUE(doc.fillLayer(doc.currentLayerId(), QColor(200, 30, 30)));
    ASSERT_TRUE(doc.newFrame());
    ASSERT_TRUE(doc.fillLayer(doc.currentLayerId(), QColor(30, 30, 200)));
    ASSERT_TRUE(doc.changeHold({1}, +1));
    SoundClip clip;
    clip.name = QStringLiteral("a.wav");
    clip.data = std::make_shared<const QByteArray>(silentWav(0.1));
    ASSERT_TRUE(doc.addSound(clip));

    const AnimationExportPlan plan = planAnimationExport(doc.animation(), doc.size());
    EncodeSettings settings;
    settings.output = dir.filePath(QStringLiteral("walk.mp4"));
    const AudioPlan audio = soundClipsPlan(doc.animation().sounds, {}, doc.animation().fps, plan.seconds(), dir.path());
    const AnimationExportResult done = exportAnimation(*tools, plan, settings, audio, [&](int f) { return doc.framePicture(f); }, {});
    ASSERT_TRUE(done.ok) << done.error.toStdString();

    const auto info = probeVideo(*tools, settings.output);
    ASSERT_TRUE(info) << info.error().toStdString();
    EXPECT_EQ(info.value().size, QSize(64, 48));
    EXPECT_NEAR(info.value().fps, 12.0, 0.01);
    EXPECT_NEAR(info.value().seconds, 0.25, 0.1);
    EXPECT_TRUE(info.value().hasSound);

    VideoReference v;
    v.path = settings.output;
    v.sourceSize = info.value().size;
    v.sourceFps = info.value().fps;
    v.seconds = info.value().seconds;
    v.fps = 12;
    VideoFrames frames(v, QSize(128, 96), dir.filePath(QStringLiteral("cache")));
    EXPECT_FALSE(frames.isCached());
    const auto extracted = frames.extract(*tools, {});
    ASSERT_TRUE(extracted) << extracted.error().toStdString();
    EXPECT_TRUE(frames.isCached());
    const QImage first = frames.picture(0);
    ASSERT_EQ(first.size(), QSize(128, 96));
    EXPECT_GT(qRed(first.pixel(64, 48)), 150);
    const QImage last = frames.picture(2);
    EXPECT_GT(qBlue(last.pixel(64, 48)), 150);
    EXPECT_TRUE(frames.picture(50).isNull());

    const auto sound = extractVideoSound(*tools, settings.output);
    ASSERT_TRUE(sound) << sound.error().toStdString();
    EXPECT_TRUE(sound.value().startsWith("RIFF"));
}

TEST(AnimationVideo, AWaveformIsTheLoudestSampleOfEachHundredthOfASecond) {
    // A quiet tenth of a second, then a loud one, at 8 kHz.
    QByteArray samples;
    for (int i = 0; i < 1600; ++i) {
        const qint16 v = static_cast<qint16>((i < 800 ? 1000 : 32000) * (i % 2 ? 1 : -1));
        samples.append(reinterpret_cast<const char*>(&v), 2);
    }
    const SoundPeaks peaks = peaksOf(samples, 8000);
    ASSERT_EQ(peaks.peaks.size(), 20u);
    EXPECT_LT(peaks.loudest(0.0, 0.05), 10);
    EXPECT_GT(peaks.loudest(0.15, 0.15), 240);
    EXPECT_GT(peaks.loudest(0.05, 0.12), 240);  // reaches into the loud part
    EXPECT_EQ(peaks.loudest(5.0, 6.0), 0);       // past the end
}

// A sound track's volume goes into the export as FFmpeg's volume filter; at full volume nothing is added.
TEST(AnimationVideo, AClipIsExportedAtItsTracksVolume) {
    QTemporaryDir dir;
    SoundClip a;
    a.id = 1;
    a.name = QStringLiteral("a.wav");
    a.data = std::make_shared<const QByteArray>(silentWav(0.2));
    EXPECT_TRUE(soundClipsPlan({a}, {0.4}, 12, 2.0, dir.path()).filterGraph.contains(QStringLiteral("volume=0.4")));
    EXPECT_FALSE(soundClipsPlan({a}, {1.0}, 12, 2.0, dir.path()).filterGraph.contains(QStringLiteral("volume=")));
}
