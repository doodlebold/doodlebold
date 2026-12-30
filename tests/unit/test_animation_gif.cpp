#include "ExportTestSupport.h"
#include "FfmpegTestSupport.h"
#include "GifTestSupport.h"
#include "ImageReaderSpy.h"
#include "PictureTestSupport.h"

#include "core/animation/AnimationGif.h"
#include "core/document/Document.h"
#include "core/io/FileError.h"
#include "core/io/FileLimits.h"

#include <QFileInfo>
#include <QImageReader>
#include <QRandomGenerator>
#include <QTemporaryDir>

#ifndef Q_OS_WIN
#include <unistd.h>
#endif

#include <gtest/gtest.h>

using namespace doodlebold;
using test::GifTestFile;
using test::GifTestPicture;

namespace {

constexpr int kSide = 4;
const QColor kRed(255, 0, 0);
const QColor kGreen(0, 255, 0);
const QColor kBlue(0, 0, 255);
const QColor kWhite(255, 255, 255);
enum : std::uint8_t { Red, Green, Blue, White };

GifTestFile fourByFour(std::vector<GifTestPicture> pictures, std::optional<int> loop = 0) {
    GifTestFile f;
    f.width = kSide;
    f.height = kSide;
    f.palette = {kRed, kGreen, kBlue, kWhite};
    f.background = White;
    f.loop = loop;
    f.pictures = std::move(pictures);
    return f;
}

GifTestPicture patch(int x, int y, int w, int h, std::uint8_t index, int disposal, std::optional<int> transparent = {}) {
    GifTestPicture p = test::filledPicture(w, h, index, 10);
    p.x = x;
    p.y = y;
    p.disposal = disposal;
    p.transparent = transparent;
    return p;
}

QString written(const QTemporaryDir& dir, const QString& name, const GifTestFile& f) {
    const QString path = dir.filePath(name);
    EXPECT_TRUE(test::writeGif(path, f));
    return path;
}

// Every picture of the GIF at `path` as Doodlebold's reader gives it, whole, straight colours.
std::vector<QImage> pictures(const QString& path) {
    const auto info = readGifInfo(path);
    EXPECT_TRUE(info) << info.error().toStdString();
    std::vector<QImage> out;
    GifPictureReader reader(path, info.value());
    for (int i = 0; i < info.value().pictureCount(); ++i) {
        const QImage p = reader.picture(i);
        EXPECT_EQ(p.size(), info.value().size);
        out.push_back(p.convertToFormat(QImage::Format_ARGB32));
    }
    return out;
}

}

TEST(AnimationGif, DelaysLoopAndSizeAreReadFromTheGif) {
    QTemporaryDir dir;
    std::vector<GifTestPicture> pictures;
    for (const int delay : {10, 20, 10, 30})
        pictures.push_back(test::filledPicture(kSide, kSide, Red, delay));
    const QString path = written(dir, QStringLiteral("walk.gif"), fourByFour(pictures));
    EXPECT_EQ(gifPictureCount(path), 4);
    const auto info = readGifInfo(path);
    ASSERT_TRUE(info) << info.error().toStdString();
    EXPECT_EQ(info.value().size, QSize(kSide, kSide));
    EXPECT_EQ(info.value().delaysMs, (std::vector<int>{100, 200, 100, 300}));
    EXPECT_EQ(info.value().totalMs(), 700);
    EXPECT_EQ(info.value().loopCount, -1);
    EXPECT_TRUE(info.value().loops());
    EXPECT_DOUBLE_EQ(info.value().seconds(), 0.7);
    // The shortest delay is a beat. At its rate the GIF's 0.7 s are 7 beats, a longer picture on more of them.
    EXPECT_DOUBLE_EQ(gifFrameRate(info.value()), 10.0);
    EXPECT_EQ(gifBeatPictures(info.value(), 10.0), (std::vector<int>{0, 1, 1, 2, 3, 3, 3}));
    EXPECT_EQ(gifPicturesSkipped(info.value(), 10.0), 0);
    // Above it, the length kept: twice the beats, each picture on twice as many.
    EXPECT_EQ(gifBeatPictures(info.value(), 20.0), (std::vector<int>{0, 0, 1, 1, 1, 1, 2, 2, 3, 3, 3, 3, 3, 3}));
    // Below it, as many beats as fit in 0.7 s, each the picture showing at its middle (0.1, 0.3 and 0.5 s): the first is skipped.
    EXPECT_EQ(gifBeatPictures(info.value(), 5.0), (std::vector<int>{1, 2, 3}));
    EXPECT_EQ(gifPicturesSkipped(info.value(), 5.0), 1);
}

TEST(AnimationGif, BeatTakesMiddlePicture) {
    GifInfo info;
    info.delaysMs = {100, 170, 100};  // pictures from 0, 0.1 and 0.27 s; 0.37 s in all: 3 beats of 10 fps, middles 0.05, 0.15, 0.25
    EXPECT_EQ(gifBeatPictures(info, 10.0), (std::vector<int>{0, 1, 1}));
    EXPECT_EQ(gifPicturesSkipped(info, 10.0), 1);
    // Pictures shorter than a beat fall between the beats' middles.
    info.delaysMs = {30, 30, 30, 100, 100};
    EXPECT_EQ(gifBeatPictures(info, 10.0), (std::vector<int>{1, 3}));
    // Delays of 120 and 130 ms are 8 fps rounded to hundredths, and 40 and 50 ms 24 fps; a lone longer last delay is left out.
    info.delaysMs = {130, 120, 130, 120, 130, 120, 130, 120, 130, 120, 130, 130};
    EXPECT_DOUBLE_EQ(gifFrameRate(info), 8.0);
    EXPECT_EQ(gifBeatPictures(info, 8.0), (std::vector<int>{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11}));
    info.delaysMs = {40, 40, 50, 40, 40, 300};
    EXPECT_DOUBLE_EQ(gifFrameRate(info), 24.0);
    // Delays all of one length keep the rate they make, whole or not.
    info.delaysMs = {80, 80, 80};
    EXPECT_DOUBLE_EQ(gifFrameRate(info), 12.5);
    info.delaysMs = {90, 90, 90};
    EXPECT_DOUBLE_EQ(gifFrameRate(info), 1000.0 / 90.0);
    info.delaysMs = {110, 110, 110};
    EXPECT_DOUBLE_EQ(gifFrameRate(info), 1000.0 / 110.0);
    // The rate stays within the timeline's.
    info.delaysMs = {10, 2000};
    EXPECT_DOUBLE_EQ(gifFrameRate(info), Animation::kMaxFps);
    info.delaysMs = {5000};
    EXPECT_DOUBLE_EQ(gifFrameRate(info), Animation::kMinFps);
}

TEST(AnimationGif, LongPictureIsHeld) {
    GifInfo info;
    info.delaysMs = {100, 200, 100, 300};
    const auto framesOf = [&](double fps) {
        std::vector<std::pair<int, int>> out;  // picture, hold
        for (const GifFrame& f : gifFrames(info, fps))
            out.emplace_back(f.picture, f.hold);
        return out;
    };
    // At its own rate the longer pictures are held; above it every picture is; below it one is skipped and none held.
    EXPECT_EQ(framesOf(10.0), (std::vector<std::pair<int, int>>{{0, 1}, {1, 2}, {2, 1}, {3, 3}}));
    EXPECT_EQ(framesOf(20.0), (std::vector<std::pair<int, int>>{{0, 2}, {1, 4}, {2, 2}, {3, 6}}));
    EXPECT_EQ(framesOf(5.0), (std::vector<std::pair<int, int>>{{1, 1}, {2, 1}, {3, 1}}));
    // A hold no longer than a hand-set one's longest: a picture of 20 s at 60 fps is split.
    info.delaysMs = {20000};
    const std::vector<GifFrame> split = gifFrames(info, 60.0);
    ASSERT_EQ(split.size(), 2u);
    EXPECT_EQ(split[0].hold, AnimationFrame::kMaxHold);
    EXPECT_EQ(split[0].hold + split[1].hold, 1200);
}

TEST(AnimationGif, TinyDelaysReadAsTenth) {
    QTemporaryDir dir;
    const QString path = written(dir, QStringLiteral("fast.gif"),
                                 fourByFour({test::filledPicture(kSide, kSide, Red, 0), test::filledPicture(kSide, kSide, Blue, 1),
                                             test::filledPicture(kSide, kSide, Green, 2)}));
    const auto info = readGifInfo(path);
    ASSERT_TRUE(info);
    EXPECT_EQ(info.value().delaysMs, (std::vector<int>{100, 100, 20}));
}

TEST(AnimationGif, TheLoopCountIsQtsReading) {
    QTemporaryDir dir;
    const std::vector<GifTestPicture> two{test::filledPicture(kSide, kSide, Red, 10), test::filledPicture(kSide, kSide, Blue, 10)};
    const auto loopOf = [&](std::optional<int> loop) {
        return readGifInfo(written(dir, QStringLiteral("loop.gif"), fourByFour(two, loop))).value().loopCount;
    };
    EXPECT_EQ(loopOf(std::nullopt), 0);  // no loop block: played once
    EXPECT_EQ(loopOf(0), -1);            // forever
    EXPECT_EQ(loopOf(3), 3);
}

TEST(AnimationGif, ReaderGivesInOrder) {
    QTemporaryDir dir;
    const QString path = written(dir, QStringLiteral("walk.gif"),
                                 fourByFour({test::filledPicture(kSide, kSide, Red, 10), test::filledPicture(kSide, kSide, Green, 10),
                                             test::filledPicture(kSide, kSide, Blue, 10)}));
    const GifInfo info = readGifInfo(path).value();
    GifPictureReader reader(path, info);
    EXPECT_EQ(reader.picture(0).pixelColor(0, 0), kRed);
    EXPECT_EQ(reader.picture(0).pixelColor(0, 0), kRed);
    EXPECT_EQ(reader.picture(2).pixelColor(0, 0), kBlue);  // the one between read and passed
    EXPECT_TRUE(reader.picture(3).isNull());
}

TEST(AnimationGif, EstimateUsesItsPictures) {
    QTemporaryDir dir;
    std::vector<GifTestPicture> noisy;
    for (int k = 0; k < 4; ++k) {
        GifTestPicture p = test::filledPicture(512, 256, Red, 10);
        for (std::size_t i = 0; i < p.indices.size(); ++i)
            p.indices[i] = std::uint8_t((i * 7 + i / 512 * 3 + std::size_t(k)) % 4);
        noisy.push_back(p);
    }
    GifTestFile f = fourByFour(noisy);
    f.width = 512;
    f.height = 256;
    const QString path = written(dir, QStringLiteral("noisy.gif"), f);
    const GifInfo info = readGifInfo(path).value();
    const FrameCosts costs = estimateGifFrameCosts(path, info, QSize(512, 256), {100, 50});
    ASSERT_EQ(costs.jpeg.size(), 2u);
    EXPECT_GT(costs.jpeg[0].storeBytes, 0.0);
    EXPECT_GT(costs.jpeg[0].fileBytes, 0.0);
    EXPECT_LT(costs.jpeg[1].storeBytes, costs.jpeg[0].storeBytes);  // read at half the size, scaled up: smoother, packs smaller
    EXPECT_EQ(costs.lossless.size(), costs.jpeg.size());
}

TEST(AnimationGif, PartialPicturesCompose) {
    QTemporaryDir dir;
    // Red; green kept over it in the middle and then restored to the background; blue in a corner, restored to what was before
    // it; blue in the other corner; and white with a clear pixel that keeps what is under it.
    GifTestPicture lastPicture = patch(0, 0, 2, 1, White, 1, Red);
    lastPicture.indices = {White, Red};
    const QString path = written(dir, QStringLiteral("parts.gif"),
                                 fourByFour({test::filledPicture(kSide, kSide, Red, 10), patch(1, 1, 2, 2, Green, 2),
                                             patch(0, 0, 1, 1, Blue, 3), patch(3, 3, 1, 1, Blue, 1), lastPicture}));
    const std::vector<QImage> b = pictures(path);
    ASSERT_EQ(b.size(), 5u);
    EXPECT_EQ(b[1].pixelColor(1, 1), kGreen);
    EXPECT_EQ(b[1].pixelColor(0, 0), kRed);
    // The green square went back to the background: clear, as browsers show it, though the GIF has no clear colour.
    EXPECT_EQ(qAlpha(b[2].pixel(1, 1)), 0);
    EXPECT_EQ(b[2].pixelColor(0, 0), kBlue);
    EXPECT_EQ(b[3].pixelColor(0, 0), kRed);  // restored to before the blue
    EXPECT_EQ(b[3].pixelColor(3, 3), kBlue);
    EXPECT_EQ(b[4].pixelColor(0, 0), kWhite);
    EXPECT_EQ(b[4].pixelColor(1, 0), kRed);  // the clear pixel shows what was under it
    EXPECT_EQ(b[4].pixelColor(3, 3), kBlue);
}

TEST(AnimationGif, OpaqueGifClearsDisposed) {
    QTemporaryDir dir;
    // gif.md's disposal-difference.gif: an opaque red picture, a green square in the middle restored to the background, then a
    // blue corner pixel. Qt's reader alone fills the square with the background colour (white); browsers clear it.
    GifTestFile f = fourByFour({test::filledPicture(kSide, kSide, Red, 50), patch(1, 1, 2, 2, Green, 2), patch(3, 3, 1, 1, Blue, 1)});
    f.width = f.height = 8;
    f.pictures[0] = test::filledPicture(8, 8, Red, 50);
    f.pictures[1] = patch(2, 2, 4, 4, Green, 2);
    f.pictures[2] = patch(7, 7, 1, 1, Blue, 1);
    const std::vector<QImage> b = pictures(written(dir, QStringLiteral("disposal-difference.gif"), f));
    ASSERT_EQ(b.size(), 3u);
    EXPECT_EQ(b[1].pixelColor(4, 4), kGreen);
    EXPECT_EQ(qAlpha(b[2].pixel(4, 4)), 0);
    EXPECT_EQ(b[2].pixelColor(1, 1), kRed);
    EXPECT_EQ(b[2].pixelColor(7, 7), kBlue);

    // A partial first picture with no clear colour: the rest of the canvas is clear, not the background colour.
    const std::vector<QImage> partial =
        pictures(written(dir, QStringLiteral("partial.gif"), fourByFour({patch(0, 0, 2, 2, Green, 1), patch(3, 3, 1, 1, Blue, 1)})));
    ASSERT_EQ(partial.size(), 2u);
    EXPECT_EQ(partial[0].pixelColor(1, 1), kGreen);
    EXPECT_EQ(qAlpha(partial[0].pixel(3, 0)), 0);
    EXPECT_EQ(qAlpha(partial[1].pixel(3, 0)), 0);
    EXPECT_EQ(partial[1].pixelColor(3, 3), kBlue);
}

TEST(AnimationGif, ClearColourClears) {
    QTemporaryDir dir;
    // A first picture with a clear colour and only part of the canvas: the rest is clear, and so is a picture restored to the
    // background.
    GifTestPicture first = patch(0, 0, 2, 2, Green, 2, White);
    first.indices = {Green, Green, Green, White};
    const QString path = written(dir, QStringLiteral("clear.gif"), fourByFour({first, patch(3, 3, 1, 1, Blue, 1, White)}));
    // The canvas is the whole GIF's, not its first picture's.
    EXPECT_EQ(readGifInfo(path).value().size, QSize(kSide, kSide));
    const std::vector<QImage> b = pictures(path);
    ASSERT_EQ(b.size(), 2u);
    ASSERT_EQ(b[0].size(), QSize(kSide, kSide));
    EXPECT_EQ(b[0].pixelColor(0, 0), kGreen);
    EXPECT_EQ(qAlpha(b[0].pixel(1, 1)), 0);
    EXPECT_EQ(qAlpha(b[0].pixel(3, 0)), 0);
    EXPECT_EQ(qAlpha(b[1].pixel(0, 0)), 0);
    EXPECT_EQ(b[1].pixelColor(3, 3), kBlue);
}

TEST(AnimationGif, OnePictureIsNoAnimation) {
    QTemporaryDir dir;
    const QString path = written(dir, QStringLiteral("still.gif"), fourByFour({test::filledPicture(kSide, kSide, Blue, 10)}));
    EXPECT_EQ(gifPictureCount(path), 1);
    // Not a GIF, whatever its name: none.
    const QString png = dir.filePath(QStringLiteral("named.gif"));
    QImage(kSide, kSide, QImage::Format_RGB32).save(png, "png");
    EXPECT_EQ(gifPictureCount(png), 0);
}

// A file is asked only whether it is a GIF, by the allow-list's GIF reader: never offered to every installed reader to find what it
// is (the spy stands for one outside the list). A picture of another format named .gif reads as no GIF at all, and real GIFs read
// as before.
TEST(AnimationGif, OnlyTheGifReaderIsAsked) {
    QTemporaryDir dir;
    const QString other = dir.filePath(QStringLiteral("other.gif"));
    ASSERT_TRUE(doodlebold::testing::writeFile(other, doodlebold::testing::ppmPicture()));
    const QString gif = written(dir, QStringLiteral("two.gif"),
                                fourByFour({test::filledPicture(kSide, kSide, Red, 10), test::filledPicture(kSide, kSide, Blue, 10)}));
    const int offeredBefore = test::imageReaderSpyOffers();

    EXPECT_EQ(gifPictureCount(other), 0);
    EXPECT_FALSE(readGifInfo(other));
    // A count the file's blocks don't match, so its pictures come from Qt's reader rather than the browser composer.
    GifInfo claimed;
    claimed.size = QSize(kSide, kSide);
    claimed.delaysMs = {100};
    EXPECT_TRUE(GifPictureReader(other, claimed).picture(0).isNull());

    EXPECT_EQ(gifPictureCount(gif), 2);
    const std::vector<QImage> read = pictures(gif);
    ASSERT_EQ(read.size(), 2u);
    EXPECT_EQ(read[0].pixelColor(0, 0), kRed);
    EXPECT_EQ(read[1].pixelColor(0, 0), kBlue);

    EXPECT_EQ(test::imageReaderSpyOffers(), offeredBefore);
}

TEST(AnimationGif, ExportPlanHoldsRuns) {
    Animation a;
    a.tracks.resize(1);
    a.tracks[0].frames.resize(3);
    a.tracks[0].frames[0].hold = 2;
    a.tracks[0].frames[2].hold = 3;
    a.fps = 10.0;  // whole hundredths a beat
    GifExportSettings s;
    s.fps = 10.0;
    GifExportPlan plan = planGifExport(a, QSize(40, 30), s);
    ASSERT_EQ(plan.pictures.size(), 3u);
    EXPECT_EQ(plan.pictures[0].beat, 0);
    EXPECT_EQ(plan.pictures[0].hundredths, 20);
    EXPECT_EQ(plan.pictures[1].beat, 2);
    EXPECT_EQ(plan.pictures[1].hundredths, 10);
    EXPECT_EQ(plan.pictures[2].beat, 3);
    EXPECT_EQ(plan.pictures[2].hundredths, 30);
    EXPECT_EQ(plan.size, QSize(40, 30));
    EXPECT_DOUBLE_EQ(plan.seconds, 0.6);

    // At 5 fps every other beat, each shown for two of the animation's: the length stays.
    s.fps = 5.0;
    plan = planGifExport(a, QSize(40, 30), s);
    ASSERT_EQ(plan.pictures.size(), 3u);
    EXPECT_EQ(plan.pictures[0].beat, 0);
    EXPECT_EQ(plan.pictures[1].beat, 2);
    EXPECT_EQ(plan.pictures[2].beat, 3);
    for (const GifPicture& p : plan.pictures)
        EXPECT_EQ(p.hundredths, 20);
    // At 2.5 fps, the frame shown at 0.4 s is the last one: the one-beat frame falls out.
    s.fps = 2.5;
    plan = planGifExport(a, QSize(40, 30), s);
    ASSERT_EQ(plan.pictures.size(), 2u);
    EXPECT_EQ(plan.pictures[0].beat, 0);
    EXPECT_EQ(plan.pictures[1].beat, 3);
    EXPECT_EQ(plan.pictures[0].hundredths + plan.pictures[1].hundredths, 60);

    // The play range only, at half the size.
    a.playStart = 2;
    a.playEnd = 3;
    s.fps = 10.0;
    s.playRange = true;
    s.scale = 50;
    plan = planGifExport(a, QSize(40, 30), s);
    EXPECT_EQ(plan.size, QSize(20, 15));
    EXPECT_EQ(plan.beats, 2);
    ASSERT_EQ(plan.pictures.size(), 2u);
    EXPECT_EQ(plan.pictures[0].beat, 2);
    EXPECT_EQ(plan.pictures[1].beat, 3);
}

TEST(AnimationGif, DelaysAddUpToLength) {
    Animation a;
    a.tracks.resize(1);
    a.tracks[0].frames.resize(24);
    a.fps = 24.0;
    GifExportSettings s;
    s.fps = 24.0;
    const GifExportPlan plan = planGifExport(a, QSize(8, 8), s);
    ASSERT_EQ(plan.pictures.size(), 24u);
    int total = 0;
    for (const GifPicture& p : plan.pictures) {
        EXPECT_NEAR(p.hundredths, 100.0 / 24.0, 1.0);
        total += p.hundredths;
    }
    EXPECT_EQ(total, 100);
}

TEST(AnimationGif, ALastTickCutToNothingMakesNoPicture) {
    Animation a;
    a.tracks.resize(1);
    a.tracks[0].frames.resize(100);
    a.fps = 24.0;
    GifExportSettings s;
    s.fps = 12.001;  // 51 ticks, the last starting 0.3 ms before the end
    const GifExportPlan plan = planGifExport(a, QSize(8, 8), s);
    int total = 0;
    for (const GifPicture& p : plan.pictures) {
        EXPECT_GT(p.hundredths, 0);
        total += p.hundredths;
    }
    EXPECT_EQ(total, static_cast<int>(std::lround(100 / 24.0 * 100)));
}

TEST(AnimationGif, HugeGifRefusedEarly) {
    QTemporaryDir dir;
    GifTestFile wide = fourByFour({test::filledPicture(1, 1, Red, 10), test::filledPicture(1, 1, Blue, 10)});
    wide.width = kMaxCanvasSide + 1;
    const QString path = written(dir, QStringLiteral("wide.gif"), wide);
    EXPECT_EQ(gifPictureCount(path), 2);
    const auto info = readGifInfo(path);
    ASSERT_FALSE(info);
    EXPECT_EQ(info.error(), FileError::canvasTooLarge(QSize(kMaxCanvasSide + 1, kSide), false).describe());
}

TEST(AnimationGif, LoopWrittenAsRepeats) {
    GifExportSettings s;
    EXPECT_EQ(gifLoopArgument(s), 0);
    s.loop = GifLoop::Once;
    EXPECT_EQ(gifLoopArgument(s), -1);
    s.loop = GifLoop::Times;
    s.times = 3;
    EXPECT_EQ(gifLoopArgument(s), 2);
}

namespace {

// Three frames of a 16 × 12 canvas on clear paper: red on the left half, then blue on the right half held three beats, then
// one green pixel in the corner. Each frame's pixels are clear elsewhere.
std::unique_ptr<Document> threeFrames() {
    auto doc = std::make_unique<Document>(QSize(16, 12), QColor(Qt::transparent));
    const auto fill = [&](const QRect& r, const QColor& c) {
        EXPECT_TRUE(doc->fillArea(doc->currentLayerId(), c, selection::rectangle(doc->size(), r, false)));
    };
    EXPECT_TRUE(doc->setPlayback(10.0, true));
    fill(QRect(0, 0, 8, 12), kRed);
    EXPECT_TRUE(doc->newFrame());
    fill(QRect(8, 0, 8, 12), kBlue);
    EXPECT_TRUE(doc->changeHold({1}, +2));
    EXPECT_TRUE(doc->newFrame());
    fill(QRect(0, 0, 1, 1), kGreen);
    return doc;
}

struct ReadBack {
    GifInfo info;
    std::vector<QImage> pictures;
};

ReadBack readBack(const QString& path) {
    ReadBack out;
    out.info = readGifInfo(path).value();
    QImageReader reader(path);
    for (QImage p = reader.read(); !p.isNull(); p = reader.read())
        out.pictures.push_back(p.convertToFormat(QImage::Format_ARGB32));
    return out;
}

}

TEST(AnimationGif, ExportReadsBack) {
    const auto& tools = test::systemFfmpeg();
    if (!tools)
        GTEST_SKIP() << "no FFmpeg on this machine";
    QTemporaryDir dir;
    const auto doc = threeFrames();
    const DocumentState state = doc->state();
    GifExportSettings s;
    s.fps = 10.0;
    s.loop = GifLoop::Times;
    s.times = 3;
    s.dither = false;
    const GifExportPlan plan = planGifExport(state.animation, doc->size(), s);
    const QString out = dir.filePath(QStringLiteral("walk.gif"));
    QTemporaryDir work;
    int steps = 0;
    const auto done = exportGif(*tools, plan, s, out, work.path(), [&](int beat) { return animation_ops::exportedBeat(state, beat); },
                                [&](int n, int total) {
                                    steps = n;
                                    EXPECT_EQ(total, 5);
                                    return true;
                                });
    ASSERT_TRUE(done.ok) << done.error.toStdString();
    EXPECT_EQ(steps, 5);
    const ReadBack r = readBack(out);
    EXPECT_EQ(r.info.size, QSize(16, 12));
    // The held frame is one picture, and the last one keeps its own delay.
    EXPECT_EQ(r.info.delaysMs, (std::vector<int>{100, 300, 100}));
    EXPECT_EQ(r.info.loopCount, 2);
    ASSERT_EQ(r.pictures.size(), 3u);
    EXPECT_EQ(r.pictures[0].pixelColor(2, 2), kRed);
    EXPECT_EQ(r.pictures[0].pixelColor(12, 2), QColor(Qt::white));  // on the paper: a clear canvas's light backdrop
    EXPECT_EQ(r.pictures[1].pixelColor(12, 2), kBlue);
    EXPECT_EQ(r.pictures[2].pixelColor(0, 0), kGreen);

    // Once, at half the size.
    s.loop = GifLoop::Once;
    s.scale = 50;
    const QString half = dir.filePath(QStringLiteral("half.gif"));
    QTemporaryDir work2;
    ASSERT_TRUE(exportGif(*tools, planGifExport(state.animation, doc->size(), s), s, half, work2.path(),
                          [&](int beat) { return animation_ops::exportedBeat(state, beat); }, {})
                    .ok);
    const ReadBack h = readBack(half);
    EXPECT_EQ(h.info.size, QSize(8, 6));
    EXPECT_EQ(h.info.loopCount, 0);
}

TEST(AnimationGif, TransparentGifHasNoTrail) {
    const auto& tools = test::systemFfmpeg();
    if (!tools)
        GTEST_SKIP() << "no FFmpeg on this machine";
    QTemporaryDir dir;
    const auto doc = threeFrames();
    const DocumentState state = doc->state();
    GifExportSettings s;
    s.fps = 10.0;
    s.transparent = true;
    const QString out = dir.filePath(QStringLiteral("clear.gif"));
    QTemporaryDir work;
    const auto done = exportGif(*tools, planGifExport(state.animation, doc->size(), s), s, out, work.path(),
                                [&](int beat) { return animation_ops::exportedBeatClear(state, beat); }, {});
    ASSERT_TRUE(done.ok) << done.error.toStdString();
    const ReadBack r = readBack(out);
    EXPECT_EQ(r.info.loopCount, -1);
    ASSERT_EQ(r.pictures.size(), 3u);
    EXPECT_EQ(r.pictures[0].pixelColor(2, 2), kRed);
    EXPECT_EQ(qAlpha(r.pictures[0].pixel(12, 2)), 0);
    // Red is gone in the second picture, blue in the third, though each was solid just before; the green pixel at the edge shows.
    EXPECT_EQ(qAlpha(r.pictures[1].pixel(2, 2)), 0);
    EXPECT_EQ(r.pictures[1].pixelColor(12, 2), kBlue);
    EXPECT_EQ(qAlpha(r.pictures[2].pixel(12, 2)), 0);
    EXPECT_EQ(r.pictures[2].pixelColor(0, 0), kGreen);
}

TEST(AnimationGif, ExportRoundTrips) {
    const auto& tools = test::systemFfmpeg();
    if (!tools)
        GTEST_SKIP() << "no FFmpeg on this machine";
    QTemporaryDir dir;
    const auto doc = threeFrames();
    const DocumentState state = doc->state();
    GifExportSettings s;
    s.fps = 10.0;
    const QString out = dir.filePath(QStringLiteral("round.gif"));
    QTemporaryDir work;
    ASSERT_TRUE(exportGif(*tools, planGifExport(state.animation, doc->size(), s), s, out, work.path(),
                          [&](int beat) { return animation_ops::exportedBeat(state, beat); }, {})
                    .ok);
    // At its own rate, the GIF read back is the animation's beats again: the held frame's picture on its three.
    const GifInfo back = readGifInfo(out).value();
    EXPECT_DOUBLE_EQ(gifFrameRate(back), 10.0);
    EXPECT_EQ(gifBeatPictures(back, 10.0), (std::vector<int>{0, 1, 1, 1, 2}));
    EXPECT_EQ(static_cast<int>(gifBeatPictures(back, 10.0).size()), state.animation.totalBeats());
}

TEST(AnimationGif, CancelStopsTheExportAndLeavesNoFile) {
    const auto& tools = test::systemFfmpeg();
    if (!tools)
        GTEST_SKIP() << "no FFmpeg on this machine";
    QTemporaryDir dir;
    const auto doc = threeFrames();
    const DocumentState state = doc->state();
    GifExportSettings s;
    const QString out = dir.filePath(QStringLiteral("stopped.gif"));
    QTemporaryDir work;
    const auto done = exportGif(*tools, planGifExport(state.animation, doc->size(), s), s, out, work.path(),
                                [&](int beat) { return animation_ops::exportedBeat(state, beat); }, [](int n, int) { return n < 2; });
    EXPECT_FALSE(done.ok);
    EXPECT_TRUE(done.cancelled);
    EXPECT_FALSE(QFile::exists(out));
}

namespace {

constexpr QSize kNoiseSize(64, 48);  // its GIF is some kilobytes, past what ffmpegOnAFullDisk lets through

// A GIF of two pictures of noise exported over `output`.
AnimationExportResult exportNoiseOver(const FfmpegTools& tools, const QString& output, const VideoProgress& progress = {}) {
    GifExportPlan plan;
    plan.size = kNoiseSize;
    plan.pictures = {{0, 10}, {1, 10}};
    QTemporaryDir work;
    return exportGif(
        tools, plan, {}, output, work.path(),
        [](int beat) {
            QImage noise(kNoiseSize, QImage::Format_RGB32);
            QRandomGenerator random(static_cast<quint32>(beat + 1));
            random.fillRange(reinterpret_cast<quint32*>(noise.bits()), noise.width() * noise.height());
            return noise;
        },
        progress);
}

}

TEST(GifOverAFile, GoodExportReplacesIt) {
    const auto& tools = test::systemFfmpeg();
    if (!tools)
        GTEST_SKIP() << "no FFmpeg on this machine";
    for (const QString& name : test::namesToReplace(QStringLiteral(".gif"))) {
        const test::OldFile old(name);
        const auto done = exportNoiseOver(*tools, old.path());
        ASSERT_TRUE(done.ok) << name.toStdString() << ": " << done.error.toStdString();
        const auto info = readGifInfo(old.path());
        ASSERT_TRUE(info) << name.toStdString();
        EXPECT_EQ(info.value().pictureCount(), 2);
        EXPECT_TRUE(old.alone()) << name.toStdString();
    }
}

#ifndef Q_OS_WIN
TEST(GifOverAFile, CancelKeepsIt) {
    QTemporaryDir programs;
    const test::StoppingFfmpeg ffmpeg(programs.path(), test::StoppingFfmpeg::kNeverEnds);
    const test::OldFile old(QStringLiteral("old.gif"));
    const auto done = exportNoiseOver(ffmpeg.tools(), old.path(), [&](int, int) { return !ffmpeg.wrote(); });
    EXPECT_TRUE(done.cancelled);
    EXPECT_FALSE(done.ok);
    EXPECT_TRUE(old.untouched());
    EXPECT_TRUE(old.alone());
}

TEST(GifOverAFile, FailedFfmpegKeepsIt) {
    for (const char* stop : {test::StoppingFfmpeg::kFails, test::StoppingFfmpeg::kIsKilled}) {
        QTemporaryDir programs;
        const test::StoppingFfmpeg ffmpeg(programs.path(), stop);
        const test::OldFile old(QStringLiteral("old.gif"));
        const auto done = exportNoiseOver(ffmpeg.tools(), old.path());
        EXPECT_TRUE(ffmpeg.wrote()) << stop;
        EXPECT_FALSE(done.ok) << stop;
        EXPECT_FALSE(done.cancelled) << stop;
        EXPECT_TRUE(old.untouched()) << stop;
        EXPECT_TRUE(old.alone()) << stop;
    }
}

TEST(GifOverAFile, FullDiskKeepsIt) {
    const auto& tools = test::systemFfmpeg();
    if (!tools)
        GTEST_SKIP() << "no FFmpeg on this machine";
    QTemporaryDir programs;
    const test::OldFile old(QStringLiteral("old.gif"));
    const auto done = exportNoiseOver(test::ffmpegOnAFullDisk(*tools, programs.path()), old.path());
    EXPECT_FALSE(done.ok);
    EXPECT_FALSE(done.error.isEmpty());
    EXPECT_TRUE(old.untouched());
    EXPECT_TRUE(old.alone());
}

TEST(GifOverAFile, ReadOnlyFileIsRefused) {
    if (::geteuid() == 0)
        GTEST_SKIP() << "root writes a read-only file";
    const auto& tools = test::systemFfmpeg();
    if (!tools)
        GTEST_SKIP() << "no FFmpeg on this machine";
    const test::OldFile old(QStringLiteral("old.gif"));
    ASSERT_TRUE(QFile::setPermissions(old.path(), QFile::ReadOwner));
    const auto done = exportNoiseOver(*tools, old.path());
    EXPECT_FALSE(done.ok);
    EXPECT_FALSE(done.error.isEmpty());
    EXPECT_TRUE(old.untouched());
    EXPECT_TRUE(old.alone());
}

TEST(GifOverAFile, LinkAndPermissionsStay) {
    const auto& tools = test::systemFfmpeg();
    if (!tools)
        GTEST_SKIP() << "no FFmpeg on this machine";
    const test::OldFile old(QStringLiteral("old.gif"));
    const QFile::Permissions chosen = QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup;
    ASSERT_TRUE(QFile::setPermissions(old.path(), chosen));
    QTemporaryDir links;
    const QString link = links.filePath(QStringLiteral("link.gif"));
    ASSERT_TRUE(QFile::link(old.path(), link));
    const auto done = exportNoiseOver(*tools, link);
    ASSERT_TRUE(done.ok) << done.error.toStdString();
    EXPECT_TRUE(QFileInfo(link).isSymLink());
    EXPECT_TRUE(readGifInfo(old.path())) << "the file the link names is the one written";
    EXPECT_EQ(QFile::permissions(old.path()) & ~(QFile::ReadUser | QFile::WriteUser | QFile::ExeUser), chosen);
    EXPECT_TRUE(old.alone());
}
#endif
