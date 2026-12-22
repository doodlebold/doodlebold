#include "core/stroke/ShrunkPictures.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <thread>
#include <vector>

using namespace doodlebold;

namespace {

QImage patterned(int width, int height, int seed = 0) {
    QImage picture(width, height, QImage::Format_Grayscale8);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            picture.scanLine(y)[x] = static_cast<uchar>((x * 37 + y * 91 + x * y + seed * 53) % 256);
    return picture;
}

// The mean of the part of the picture one target pixel covers, worked out the plain way.
double meanUnder(const QImage& grey, int width, int height, int tx, int ty) {
    const double across = double(grey.width()) / width, down = double(grey.height()) / height;
    double sum = 0.0;
    for (int y = 0; y < grey.height(); ++y)
        for (int x = 0; x < grey.width(); ++x) {
            const double w = std::min((tx + 1) * across, x + 1.0) - std::max(tx * across, double(x));
            const double h = std::min((ty + 1) * down, y + 1.0) - std::max(ty * down, double(y));
            if (w > 0.0 && h > 0.0)
                sum += w * h * grey.constScanLine(y)[x];
        }
    return sum / (across * down);
}

}

TEST(ShrunkPictures, EachPixelIsItsPartsMean) {
    const QImage grey = patterned(37, 23);
    for (const auto& [width, height] : {std::pair{9, 5}, std::pair{27, 16}, std::pair{1, 1}, std::pair{36, 23}}) {
        const QImage shrunk = averagedTo(grey, width, height);
        ASSERT_EQ(shrunk.size(), QSize(width, height));
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
                ASSERT_NEAR(shrunk.constScanLine(y)[x], meanUnder(grey, width, height, x, y), 0.5 + 1e-6) << x << ", " << y;
    }
}

TEST(ShrunkPictures, SameSizeIsThePicture) {
    const QImage grey = patterned(37, 23);
    EXPECT_EQ(averagedTo(grey, 37, 23), grey);
}

// The next stroke takes the picture the last one worked out; another picture or another size has one of its own.
TEST(ShrunkPictures, KeepsWhatItWorkedOut) {
    ShrunkPictures pictures;
    const QImage one = patterned(64, 64), other = patterned(64, 64, 1);
    const QImage first = pictures.of(one.cacheKey(), one, 16, 16);
    EXPECT_EQ(pictures.of(one.cacheKey(), one, 16, 16).constBits(), first.constBits()) << "the very same picture";
    EXPECT_EQ(pictures.of(other.cacheKey(), other, 16, 16), averagedTo(other, 16, 16));
    EXPECT_EQ(pictures.of(one.cacheKey(), one, 17, 16), averagedTo(one, 17, 16));
    EXPECT_EQ(pictures.of(one.cacheKey(), one, 16, 16).constBits(), first.constBits()) << "still kept";
}

TEST(ShrunkPictures, StaysWithinItsLimit) {
    ShrunkPictures pictures;
    const QImage grey = patterned(2048, 2048);
    for (int side = 2000; side < 2010; ++side) {  // about 4 MB each
        const QImage newest = pictures.of(grey.cacheKey(), grey, side, side);
        EXPECT_LE(pictures.bytes(), ShrunkPictures::kMostBytes);
        EXPECT_EQ(pictures.of(grey.cacheKey(), grey, side, side).constBits(), newest.constBits()) << "the newest is kept";
    }
}

// A picture past the limit by itself is still kept, or each stroke with it would work it out again.
TEST(ShrunkPictures, KeepsOneLargerThanLimit) {
    ShrunkPictures pictures;
    QImage grey(4500, 4000, QImage::Format_Grayscale8);
    grey.fill(100);
    const QImage kept = pictures.of(grey.cacheKey(), grey, 4400, 3960);
    ASSERT_GT(static_cast<std::size_t>(kept.sizeInBytes()), ShrunkPictures::kMostBytes);
    EXPECT_EQ(pictures.of(grey.cacheKey(), grey, 4400, 3960).constBits(), kept.constBits());
}

// Strokes on the canvas and in a replay ask at the same time.
TEST(ShrunkPictures, ManyThreadsGetTheSame) {
    constexpr int kThreads = 8, kRounds = 40, kSizes = 5;
    const QImage grey = patterned(200, 150);
    std::vector<QImage> expected;
    for (int s = 0; s < kSizes; ++s)
        expected.push_back(averagedTo(grey, 50 + s, 40 + s));
    ShrunkPictures pictures;
    std::vector<int> wrong(kThreads);
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t)
        threads.emplace_back([&, t] {
            for (int i = 0; i < kRounds; ++i) {
                const int s = (i + t) % kSizes;
                wrong[static_cast<std::size_t>(t)] +=
                    pictures.of(grey.cacheKey(), grey, 50 + s, 40 + s) != expected[static_cast<std::size_t>(s)];
            }
        });
    for (std::thread& thread : threads)
        thread.join();
    EXPECT_EQ(std::count(wrong.begin(), wrong.end(), 0), kThreads);
}
