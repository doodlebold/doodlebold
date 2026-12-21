#include "core/raster/TiledImage.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <random>
#include <utility>
#include <vector>

using namespace doodlebold;

TEST(TiledImage, StartsClearAllocatesLate) {
    TiledImage img(QSize(200, 130));
    EXPECT_EQ(img.tilesX(), 4);
    EXPECT_EQ(img.tilesY(), 3);
    EXPECT_TRUE(img.isEmpty());
    EXPECT_EQ(toUnorm8(img.pixel(10, 10))[3], 0);
    img.fill(QRect(70, 70, 4, 4), Qt::red);
    EXPECT_EQ(img.tileCount(), 1u);
    EXPECT_EQ(toUnorm8(img.pixel(71, 71))[0], 255);
    EXPECT_EQ(toUnorm8(img.pixel(71, 71))[3], 255);
    EXPECT_EQ(img.contentBounds(true), QRect(70, 70, 4, 4));
}

// A picture written over a whole tile that leaves it transparent drops the tile, as every write does: no empty tile is kept (no
// test noticed when that was taken out). Written over part of a drawn tile, the tile stays.
TEST(TiledImage, WriteDropsClearTiles) {
    constexpr int kSide = Tile::kSize;
    TiledImage image(QSize(2 * kSide, kSide));
    QImage opaque(kSide, kSide, QImage::Format_RGBA8888_Premultiplied);
    opaque.fill(Qt::red);
    QImage clear(kSide, kSide, QImage::Format_RGBA8888_Premultiplied);
    clear.fill(Qt::transparent);
    image.writeImage(opaque, QPoint(0, 0));
    image.writeImage(opaque, QPoint(kSide, 0));
    ASSERT_EQ(image.tileCount(), 2);
    image.writeImage(clear, QPoint(0, 0));  // the first tile, all of it
    EXPECT_EQ(image.tileCount(), 1);
    EXPECT_EQ(image.tile(0, 0), nullptr);
    image.writeImage(clear.copy(0, 0, kSide / 2, kSide), QPoint(kSide, 0));  // half the second
    EXPECT_EQ(image.tileCount(), 1);
    EXPECT_NE(image.tile(1, 0), nullptr);
    image.writeImage(clear, QPoint(0, 0));  // over a tile that was never there
    EXPECT_EQ(image.tileCount(), 1);
}

TEST(TiledImage, CopiesShareTilesUntilWritten) {
    TiledImage a(QSize(128, 128));
    a.fill(Qt::blue);
    TiledImage b = a;
    EXPECT_EQ(a.tileShared(0, 0), b.tileShared(0, 0));
    b.fill(QRect(0, 0, 1, 1), Qt::red);
    EXPECT_NE(a.tileShared(0, 0), b.tileShared(0, 0));
    EXPECT_EQ(a.tileShared(1, 1), b.tileShared(1, 1));
    EXPECT_EQ(toUnorm8(a.pixel(0, 0))[2], 255);
    EXPECT_EQ(toUnorm8(b.pixel(0, 0))[0], 255);
}

namespace {

// Every tile's pixels by its place; a tile kept with no pixels counts as one.
std::map<std::pair<int, int>, std::array<Channel, Tile::kValues>> tilesOf(const TiledImage& img) {
    std::map<std::pair<int, int>, std::array<Channel, Tile::kValues>> out;
    for (const auto& [coord, tile] : img.tiles())
        out[{coord.x, coord.y}] = tile ? tile->px : std::array<Channel, Tile::kValues>{};
    return out;
}

// Painted over most of four tiles, with one tile kept that holds nothing (for squeeze to drop).
TiledImage paintedForCopies() {
    TiledImage img(QSize(200, 130));
    img.fill(QRect(10, 10, 100, 100), Qt::blue);
    img.setTile(3, 0, std::make_shared<Tile>());
    return img;
}

}

TEST(TiledImage, CopySharesUntilWritten) {
    TiledImage a = paintedForCopies();
    TiledImage b = a;
    EXPECT_EQ(&a.tiles(), &b.tiles());
    b.setTile(3, 1, nullptr);  // nothing there to remove: no write
    EXPECT_EQ(&a.tiles(), &b.tiles());
    b.fill(QRect(150, 100, 4, 4), Qt::red);
    EXPECT_NE(&a.tiles(), &b.tiles());
    EXPECT_EQ(a.tileShared(0, 0), b.tileShared(0, 0));
    EXPECT_EQ(a.tileShared(2, 1), nullptr);
}

TEST(TiledImage, EveryWriterLeavesACopyAsItWas) {
    const std::vector<std::pair<const char*, std::function<void(TiledImage&)>>> writers = {
        {"writableTile", [](TiledImage& t) { t.writableTile(0, 0)->px[0] = 1; }},
        {"writableTile, a new place", [](TiledImage& t) { t.writableTile(2, 1)->px[3] = 1; }},
        {"writableExistingTile", [](TiledImage& t) { t.writableExistingTile(1, 1)->px[0] = 1; }},
        {"freshExistingTile",
         [](TiledImage& t) {
             TilePtr from;
             Tile* fresh = t.freshExistingTile(1, 0, from);
             *fresh = *from;
             fresh->px[0] = 1;
         }},
        {"setTile", [](TiledImage& t) { t.setTile(0, 0, std::make_shared<Tile>()); }},
        {"setTile to nothing", [](TiledImage& t) { t.setTile(1, 1, nullptr); }},
        {"fill", [](TiledImage& t) { t.fill(QRect(5, 5, 90, 90), Qt::green); }},
        {"fill with transparency", [](TiledImage& t) { t.fill(Qt::transparent); }},
        {"writeImage",
         [](TiledImage& t) {
             QImage picture(70, 70, QImage::Format_RGBA8888_Premultiplied);
             picture.fill(Qt::yellow);
             t.writeImage(picture, {20, 20});
         }},
        {"squeeze", [](TiledImage& t) { t.squeeze(); }},
        {"clear", [](TiledImage& t) { t.clear(); }},
    };
    for (const auto& [name, write] : writers) {
        TiledImage written = paintedForCopies();
        const TiledImage kept = written;
        const auto before = tilesOf(kept);
        write(written);
        EXPECT_NE(tilesOf(written), before) << name;
        EXPECT_EQ(tilesOf(kept), before) << name;
    }
}

TEST(TiledImage, MovedFromIsEmpty) {
    TiledImage from = paintedForCopies();
    const TiledImage to = std::move(from);
    EXPECT_FALSE(to.isEmpty());
    EXPECT_TRUE(from.isEmpty());  // NOLINT(bugprone-use-after-move): what a moved-from image holds is the point
    EXPECT_EQ(from.writableExistingTile(0, 0), nullptr);
    from.fill(QRect(0, 0, 4, 4), Qt::red);
    EXPECT_EQ(toUnorm8(from.pixel(1, 1))[0], 255);
    EXPECT_EQ(toUnorm8(to.pixel(20, 20))[2], 255);
}

TEST(TiledImage, ImageRoundTripAndPartialEdges) {
    TiledImage img(QSize(100, 70));
    QImage src(30, 20, QImage::Format_RGBA8888_Premultiplied);
    src.fill(QColor(10, 20, 30));
    img.writeImage(src, QPoint(80, 60));
    const QImage out = img.toImage(QRect(80, 60, 30, 20));
    EXPECT_EQ(out.pixel(0, 0), qRgb(10, 20, 30));
    EXPECT_EQ(out.pixel(19, 9), qRgb(10, 20, 30));
    EXPECT_EQ(qAlpha(out.pixel(20, 0)), 255) << "past the canvas's right edge it stays";
    EXPECT_EQ(qAlpha(out.pixel(0, 10)), 255) << "past the bottom edge too";
    EXPECT_EQ(img.pixel(105, 60)[3], kChannelOne);
    EXPECT_EQ(img.contentBounds(true), QRect(80, 60, 30, 20));
}

TEST(TiledImage, KeepsNegativePixels) {
    EXPECT_EQ(TiledImage::tileOf(0), 0);
    EXPECT_EQ(TiledImage::tileOf(Tile::kSize - 1), 0);
    EXPECT_EQ(TiledImage::tileOf(Tile::kSize), 1);
    EXPECT_EQ(TiledImage::tileOf(-1), -1);
    EXPECT_EQ(TiledImage::tileOf(-Tile::kSize), -1);
    EXPECT_EQ(TiledImage::tileOf(-Tile::kSize - 1), -2);

    TiledImage img(QSize(100, 70));
    QImage src(10, 10, QImage::Format_RGBA8888_Premultiplied);
    src.fill(QColor(10, 20, 30));
    img.writeImage(src, QPoint(-5, -70));
    EXPECT_EQ(img.pixel(-5, -70)[3], kChannelOne);
    EXPECT_EQ(img.pixel(4, -61)[3], kChannelOne);
    EXPECT_EQ(img.pixel(-6, -70)[3], 0);
    EXPECT_EQ(img.pixel(5, -70)[3], 0);
    EXPECT_EQ(img.contentBounds(true), QRect(-5, -70, 10, 10));
    const QImage out = img.toImage(QRect(-5, -70, 10, 10));
    EXPECT_EQ(out.pixel(0, 0), qRgb(10, 20, 30));
    EXPECT_EQ(img.toImage().pixelColor(0, 0).alpha(), 0) << "the canvas's picture has none of it";

    img.clear();
    img.writeImage(src, QPoint(-TiledImage::kOffCanvas - 5, 0));
    EXPECT_EQ(img.contentBounds(true), QRect(-TiledImage::kOffCanvas, 0, 5, 10));
}

namespace {

// contentBounds(true) as it was worked out before tiles inside the bounds found so far were skipped: every pixel of every tile.
QRect boundsOfEveryPixel(const TiledImage& img) {
    QRect bounds;
    for (const auto& [coord, t] : img.tiles())
        if (t)
            for (int y = 0; y < Tile::kSize; ++y)
                for (int x = 0; x < Tile::kSize; ++x)
                    if (t->at(x, y)[3])
                        bounds |= QRect(coord.x * Tile::kSize + x, coord.y * Tile::kSize + y, 1, 1);
    return bounds;
}

}

// The exact bounds are those of every pixel's alpha, whichever order the tiles come in: filled rectangles of every size, single
// pixels on tiles' edges, a tile that is there but clear, and paint off the canvas.
TEST(TiledImage, ExactBoundsMatchEveryPixel) {
    constexpr int kLayouts = 40;
    constexpr int kMostShapes = 12;
    const QSize size(600, 400);
    for (int layout = 0; layout < kLayouts; ++layout) {
        std::mt19937 random(static_cast<unsigned>(layout));
        TiledImage img(size);
        const int shapes = std::uniform_int_distribution<int>(1, kMostShapes)(random);
        std::uniform_int_distribution<int> x(-Tile::kSize, size.width()), y(-Tile::kSize, size.height());
        std::uniform_int_distribution<int> side(1, size.width() / 2);
        for (int i = 0; i < shapes; ++i)
            img.fill(QRect(x(random), y(random), i % 3 == 0 ? 1 : side(random), i % 3 == 0 ? 1 : side(random)), QColor(200, 10, 10, 128));
        img.setTile(TiledImage::tileOf(x(random)), TiledImage::tileOf(y(random)), TiledImage::uniformTile({0, 0, 0, 0}));
        EXPECT_EQ(img.contentBounds(true), boundsOfEveryPixel(img)) << "layout " << layout;
    }
}

TEST(TiledImage, ClearingDropsTiles) {
    TiledImage img(QSize(128, 128));
    img.fill(Qt::green);
    EXPECT_EQ(img.tileCount(), 4u);
    img.fill(QRect(0, 0, 64, 64), Qt::transparent);
    EXPECT_EQ(img.tileCount(), 3u);
    img.clear();
    EXPECT_TRUE(img.isEmpty());
}

TEST(TiledImage, ThumbnailKeepsAspect) {
    TiledImage img(QSize(400, 200));
    img.fill(QRect(0, 0, 200, 200), Qt::white);
    const QImage t = img.thumbnail(100);
    EXPECT_EQ(t.size(), QSize(100, 50));
    EXPECT_EQ(t.pixel(10, 10), 0xffffffffu);
    EXPECT_EQ(qAlpha(t.pixel(90, 10)), 0);
    EXPECT_EQ(TiledImage(QSize(30, 20)).thumbnail(100).size(), QSize(30, 20));
}

namespace {

// The thumbnail as it was first made, a tile looked up for every sample.
QImage thumbnailSampleBySample(const TiledImage& img, int maxSide) {
    const QSize size = img.size();
    const double scale = std::min(1.0, double(maxSide) / std::max(size.width(), size.height()));
    const QSize out(std::max(1, int(std::lround(size.width() * scale))), std::max(1, int(std::lround(size.height() * scale))));
    QImage thumb(out, QImage::Format_RGBA8888_Premultiplied);
    const double sx = double(size.width()) / out.width(), sy = double(size.height()) / out.height();
    for (int y = 0; y < out.height(); ++y)
        for (int x = 0; x < out.width(); ++x) {
            int sum[4] = {0, 0, 0, 0};
            for (int j = 0; j < 4; ++j)
                for (int i = 0; i < 4; ++i) {
                    const int px = std::min(size.width() - 1, int((x + (i + 0.5) / 4) * sx));
                    const int py = std::min(size.height() - 1, int((y + (j + 0.5) / 4) * sy));
                    if (const Tile* t = img.tile(px / Tile::kSize, py / Tile::kSize))
                        for (int c = 0; c < 4; ++c)
                            sum[c] += t->at(px % Tile::kSize, py % Tile::kSize)[c];
                }
            for (int c = 0; c < 4; ++c)
                thumb.scanLine(y)[x * 4 + c] = toUnorm8((sum[c] + 8) / 16);
        }
    return thumb;
}

}

TEST(TiledImage, ThumbnailIsTheAverageOfItsSamples) {
    TiledImage img(QSize(3000, 1700));
    for (int n = 0; n < 40; ++n)
        img.fill(QRect((n * 677) % 2900, (n * 389) % 1600, 30 + n * 7, 20 + n * 5),
                 QColor::fromRgb(n * 6, 255 - n * 6, (n * 37) % 256, 40 + n * 5));
    for (const int side : {116, 40, 333, 5000})
        EXPECT_EQ(img.thumbnail(side), thumbnailSampleBySample(img, side)) << side;
    TiledImage smallImage(QSize(70, 130));
    smallImage.fill(QRect(3, 60, 50, 40), QColor(200, 10, 90, 128));
    for (const int side : {40, 130, 7})
        EXPECT_EQ(smallImage.thumbnail(side), thumbnailSampleBySample(smallImage, side)) << side;
}

TEST(Channel, EightBitValuesSurviveTheRoundTrip) {
    for (int c = 0; c <= 255; ++c)
        ASSERT_EQ(toUnorm8(fromUnorm8(c)), c) << c;
    EXPECT_EQ(fromUnorm8(0), 0);
    EXPECT_EQ(fromUnorm8(255), kChannelOne);
    EXPECT_EQ(fromUnit(1.0f), kChannelOne);
    EXPECT_EQ(fromUnit(-0.5), 0);
}

TEST(Channel, EightBitRoundTrips) {
    for (int c = 0; c <= 255; ++c)
        ASSERT_EQ(toUnorm8(fromUnorm8(c)), c);
    EXPECT_EQ(fromUnorm8(150), 150 * 257);
    EXPECT_EQ(kChannelOne, 65535);
}

// unitToUnorm8 gives std::lround's byte: for floats all over 0 to 2 and their negatives, and for each one near every half step,
// where a rounding would show first. NaN gives 0, as lround's byte did on Linux with GCC.
TEST(Channel, UnitToByteMatchesLround) {
    const auto lrounded = [](float v) { return static_cast<std::uint8_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
    constexpr std::uint32_t kStride = 997;  // float bit patterns between two looked at: a prime, so they land all over each binade
    for (std::uint32_t bits = 0; bits <= std::bit_cast<std::uint32_t>(2.0f); bits += kStride) {
        const float v = std::bit_cast<float>(bits);
        ASSERT_EQ(unitToUnorm8(v), lrounded(v)) << v;
        ASSERT_EQ(unitToUnorm8(-v), lrounded(-v)) << -v;
    }
    constexpr int kNeighbours = 256;  // floats looked at either side of each half step
    for (int k = 0; k < 255; ++k) {
        float v = (static_cast<float>(k) + 0.5f) / 255.0f;
        for (int i = 0; i < kNeighbours; ++i)
            v = std::nextafter(v, 0.0f);
        for (int i = 0; i <= 2 * kNeighbours; ++i, v = std::nextafter(v, 1.0f))
            ASSERT_EQ(unitToUnorm8(v), lrounded(v)) << v;
    }
    EXPECT_EQ(unitToUnorm8(std::numeric_limits<float>::infinity()), 255);
    EXPECT_EQ(unitToUnorm8(-std::numeric_limits<float>::infinity()), 0);
    EXPECT_EQ(unitToUnorm8(std::numeric_limits<float>::quiet_NaN()), 0);
}

TEST(Channel, ProductsDoNotOverflow) {
    EXPECT_EQ(mulChannel(kChannelOne, kChannelOne), kChannelOne);
    EXPECT_EQ(mulChannel(kChannelOne, 0), 0);
    EXPECT_EQ(lerpChannel(0, kChannelOne, kChannelOne), kChannelOne);
    EXPECT_EQ(lerpChannel(kChannelOne, 0, kChannelOne), 0);
}

TEST(TiledImage, FillKeepsColourInAlpha) {
    TiledImage img(QSize(4, 4));
    img.fill(QColor(255, 128, 3, 77));
    const auto p = img.pixel(0, 0);
    EXPECT_EQ(p[3], fromUnorm8(77));
    for (int c = 0; c < 3; ++c)
        EXPECT_LE(p[c], p[3]);
    const QImage out = img.toImage();
    EXPECT_EQ(qAlpha(out.pixel(0, 0)), 77);
    EXPECT_EQ(qRed(out.pixel(0, 0)), 77);
}

// A fill puts one tile at every place it covers whole; the canvas's edge tiles, covered in part, are their own. Every pixel is what a
// fill a pixel at a time gives: the colour on the canvas, nothing past its edge.
TEST(TiledImage, FillSharesWholeTiles) {
    TiledImage img(QSize(200, 130));  // 3 × 2 whole tiles; the right column and the bottom row in part
    const QColor colour(40, 90, 200, 128);
    img.fill(colour);
    const TilePtr shared = img.tileShared(0, 0);
    for (int ty = 0; ty < 2; ++ty)
        for (int tx = 0; tx < 3; ++tx)
            EXPECT_EQ(img.tileShared(tx, ty), shared);
    EXPECT_NE(img.tileShared(3, 0), shared);
    EXPECT_NE(img.tileShared(0, 2), shared);
    const std::array<Channel, 4> v = TiledImage::premultiplied(colour);
    for (int y = 0; y < img.tilesY() * Tile::kSize; ++y)
        for (int x = 0; x < img.tilesX() * Tile::kSize; ++x)
            ASSERT_EQ(img.pixel(x, y), (img.rect().contains(x, y) ? v : std::array<Channel, 4>{})) << x << "," << y;
}

// The tile a fill shares is never written in place: each way of making a tile writable gives that place its own.
TEST(TiledImage, FilledTileWriteIsLocal) {
    TiledImage img(QSize(256, 128));
    img.fill(Qt::blue);
    const TilePtr shared = img.tileShared(0, 0);
    const Tile before = *shared;
    img.writableTile(0, 0)->px[0] = 1;
    img.writableExistingTile(1, 0)->px[0] = 1;
    TilePtr from;
    Tile* fresh = img.freshExistingTile(2, 0, from);
    EXPECT_EQ(from, shared);
    *fresh = *from;
    fresh->px[0] = 1;
    EXPECT_EQ(shared->px, before.px);
    for (int tx = 0; tx < 3; ++tx)
        EXPECT_NE(img.tileShared(tx, 0), shared);
    for (int tx = 3; tx < 4; ++tx)
        EXPECT_EQ(img.tileShared(tx, 0), shared);
    for (int tx = 0; tx < 4; ++tx)
        EXPECT_EQ(img.tileShared(tx, 1), shared);
}
