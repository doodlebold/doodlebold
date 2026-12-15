#include "FfmpegTestSupport.h"

#include "core/animation/AnimationVideo.h"
#include "core/document/Document.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtEndian>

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

// Splice: FFmpeg reads only the part, seeking to its start and reading its length; the whole file is read as before, with neither.
TEST(AnimationVideo, ASplicedPartIsReadFromItsStartForItsLength) {
    VideoReference v = patternAt12(QStringLiteral("/v/walk.mp4"), 1, VideoReference::kFullScale);
    const QString cache = QStringLiteral("/cache");
    const QStringList whole = videoExtractArguments(v, QSize(64, 48), cache);
    EXPECT_FALSE(whole.contains(QStringLiteral("-ss")));
    EXPECT_FALSE(whole.contains(QStringLiteral("-t")));
    EXPECT_FALSE(whole.contains(QStringLiteral("-frames:v")));
    const QString wholeFolder = VideoFrames(v, QSize(64, 48), cache).folder();
    v.spliced = true;
    v.start = 0.5;
    v.seconds = 1.25;
    const QStringList part = videoExtractArguments(v, QSize(64, 48), cache);
    const auto at = [&](const QString& arg) { return part.indexOf(arg); };
    ASSERT_GE(at(QStringLiteral("-ss")), 0);
    EXPECT_EQ(part[at(QStringLiteral("-ss")) + 1], QStringLiteral("0.500000"));
    EXPECT_EQ(part[at(QStringLiteral("-t")) + 1], QStringLiteral("1.250000"));  // 15 beats at 12 fps, whole
    EXPECT_LT(at(QStringLiteral("-t")), at(QStringLiteral("-i")));  // input options: only the part is decoded
    EXPECT_EQ(v.beatCount(), 15);
    EXPECT_EQ(part[at(QStringLiteral("-frames:v")) + 1], QStringLiteral("15"));  // the pictures it counts, and no more
    // Another part's pictures are cached apart; the whole file's folder is as it was.
    const QString partFolder = VideoFrames(v, QSize(64, 48), cache).folder();
    EXPECT_NE(partFolder, wholeFolder);
    v.start = 0.75;
    EXPECT_NE(VideoFrames(v, QSize(64, 48), cache).folder(), partFolder);
    EXPECT_FALSE(v.samePictures(patternAt12(QStringLiteral("/v/walk.mp4"), 1, VideoReference::kFullScale)));
}

// FFmpeg writes as many pictures as a spliced part counts, starts and lengths off the beats and the video's own pictures, every
// picture and on twos and threes, down to the least part Splice takes (one of the video's pictures); and the part's first picture
// is the video's at its start.
TEST(AnimationVideo, ASplicedPartHasThePicturesItCounts) {
    const auto& tools = test::systemFfmpeg();
    if (!tools)
        GTEST_SKIP() << "no FFmpeg on this machine";
    QTemporaryDir dir;
    const auto file = test::movingPatternVideo(*tools, dir.path());
    ASSERT_TRUE(file);
    const QString cache = dir.filePath(QStringLiteral("cache"));
    VideoFrames whole(patternAt12(*file, 1, VideoReference::kFullScale), QSize(64, 48), cache);
    ASSERT_TRUE(whole.extract(*tools, {}));
    struct Part {
        double start, seconds;
        int step, pictures;
    };
    for (const Part& p : {Part{0.5, 1.0, 1, 12}, Part{0.37, 1.13, 1, 13}, Part{0.37, 1.13, 2, 7}, Part{0.71, 0.9, 3, 4},
                          Part{1.9, 0.2, 1, 2}, Part{1.0, 0.034, 1, 1}, Part{0.0, 1.6, 1, 19}, Part{0.25, 1.85, 1, 22}}) {
        VideoReference v = patternAt12(*file, p.step, VideoReference::kFullScale);
        v.spliced = true;
        v.start = p.start;
        v.seconds = p.seconds;
        ASSERT_EQ(v.pictureCount(), p.pictures) << p.start << " + " << p.seconds;
        VideoFrames part(v, QSize(64, 48), cache);
        ASSERT_TRUE(part.extract(*tools, {})) << p.start << " + " << p.seconds;
        EXPECT_TRUE(QFile::exists(part.picturePath(p.pictures - 1))) << p.start << " + " << p.seconds << " / " << p.step;
        EXPECT_FALSE(QFile::exists(part.picturePath(p.pictures))) << p.start << " + " << p.seconds << " / " << p.step;
    }
    // From 0.5 s, beat 6 at 12 a second: the part's pictures are the whole video's from there.
    VideoReference v = patternAt12(*file, 1, VideoReference::kFullScale);
    v.spliced = true;
    v.start = 0.5;
    v.seconds = 1.0;
    VideoFrames part(v, QSize(64, 48), cache);
    for (int i = 0; i < 12; ++i)
        EXPECT_EQ(part.picture(i), whole.picture(6 + i)) << "picture " << i;
}

namespace {

// ms: FFmpeg making quietThenLoudVideo's clip, a fraction of a second, as movingPatternVideo's.
constexpr int kQuietThenLoudTimeoutMs = test::kPatternVideoTimeoutMs;

// A 64 × 48 test pattern, 2.1 s at 30 fps, silent for its first second and a tone after: where its sound starts can be heard.
std::optional<QString> quietThenLoudVideo(const FfmpegTools& tools, const QString& folder) {
    const QString file = QDir(folder).filePath(QStringLiteral("quiet-then-loud.mp4"));
    const ProcessOutput out = runProcess(
        tools.ffmpeg,
        {QStringLiteral("-hide_banner"), QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-y"), QStringLiteral("-f"),
         QStringLiteral("lavfi"), QStringLiteral("-i"), QStringLiteral("testsrc2=s=64x48:rate=30"), QStringLiteral("-f"),
         QStringLiteral("lavfi"), QStringLiteral("-i"),
         QStringLiteral("aevalsrc=exprs='if(lt(t,1),0,0.8*sin(2*PI*440*t))':s=48000"), QStringLiteral("-t"),
         QStringLiteral("2.1"), QStringLiteral("-pix_fmt"), QStringLiteral("yuv420p"), file},
        kQuietThenLoudTimeoutMs);
    return out.succeeded() ? std::optional(file) : std::nullopt;
}

// A WAV file's samples: the bytes of its "data" chunk.
QByteArray wavSamples(const QByteArray& wav) {
    const qsizetype at = wav.indexOf("data");
    if (at < 0)
        return {};
    const quint32 size = qFromLittleEndian<quint32>(wav.constData() + at + 4);
    return wav.mid(at + 8, size);
}

}

// The sound kept from a spliced video is cut to the same part: its length, starting where the part does.
TEST(AnimationVideo, ASplicedVideosSoundIsCutToThePart) {
    const auto& tools = test::systemFfmpeg();
    if (!tools)
        GTEST_SKIP() << "no FFmpeg on this machine";
    QTemporaryDir dir;
    const auto file = quietThenLoudVideo(*tools, dir.path());
    ASSERT_TRUE(file);
    constexpr int kStereoRate = 48000 * 2;  // samples a second, both channels: extractVideoSound's 48 kHz stereo
    constexpr double kLengthWithin = 0.03;  // s: AAC's frames of 1024 samples, about 21 ms, round a cut length
    // Peaks, of 255: the silence's are 0, the tone's 0.8 of full scale 204, read back from AAC at 144 to 210.
    constexpr int kQuiet = 10;
    constexpr int kLoud = 100;
    const auto soundOf = [&](bool spliced, double start, double seconds) {
        VideoReference v;
        v.path = *file;
        v.spliced = spliced;
        v.start = start;
        v.seconds = seconds;
        const auto sound = extractVideoSound(*tools, v);
        return sound ? wavSamples(sound.value()) : QByteArray();
    };
    const auto lengthOf = [&](const QByteArray& samples) { return double(samples.size()) / 2 / kStereoRate; };
    const QByteArray whole = soundOf(false, 0, 0);
    EXPECT_NEAR(lengthOf(whole), 2.1, kLengthWithin);
    const SoundPeaks wholePeaks = peaksOf(whole, kStereoRate);
    EXPECT_LT(wholePeaks.loudest(0.0, 0.9), kQuiet);
    EXPECT_GT(wholePeaks.loudest(1.1, 2.0), kLoud);
    // From 0.5 s for 1 s: quiet for its first half, loud for its second.
    const QByteArray part = soundOf(true, 0.5, 1.0);
    EXPECT_NEAR(lengthOf(part), 1.0, kLengthWithin);
    const SoundPeaks partPeaks = peaksOf(part, kStereoRate);
    EXPECT_LT(partPeaks.loudest(0.0, 0.4), kQuiet);
    EXPECT_GT(partPeaks.loudest(0.6, 0.95), kLoud);
    // From 1.2 s: loud from its start.
    const QByteArray loud = soundOf(true, 1.2, 0.5);
    EXPECT_NEAR(lengthOf(loud), 0.5, kLengthWithin);
    EXPECT_GT(peaksOf(loud, kStereoRate).loudest(0.0, 0.05), kLoud);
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

    const auto sound = extractVideoSound(*tools, v);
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
