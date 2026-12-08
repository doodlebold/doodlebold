#include "core/view/MipmapChain.h"

#include <QRandomGenerator>

#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <utility>
#include <vector>

using namespace doodlebold;

namespace {

QImage noise(const QSize& size, quint32 seed) {
    QImage img(size, QImage::Format_RGBA8888_Premultiplied);
    QRandomGenerator random(seed);
    for (int y = 0; y < size.height(); ++y)
        for (int x = 0; x < size.width(); ++x)
            img.setPixel(x, y, qPremultiply(random.generate()));
    return img;
}

// Written apart from MipmapChain, from its rule: on each side, pixel i of a level n long stands for [i, i + 1) x below / n of the
// level below; each pixel there counts by how much of it falls inside, and the average goes to the nearest, a half down.
QImage reduced(const QImage& below) {
    const QSize size = MipmapChain::levelSize(below.size(), 1);
    QImage out(size, QImage::Format_RGBA8888_Premultiplied);
    // How much of pixel k below falls in pixel i's stretch, in 1 / length of a pixel below.
    const auto share = [](int i, int k, int belowLength, int length) {
        const qint64 from = qint64(i) * belowLength, to = qint64(i + 1) * belowLength;
        return std::max<qint64>(0, std::min<qint64>(to, qint64(k + 1) * length) - std::max<qint64>(from, qint64(k) * length));
    };
    for (int y = 0; y < size.height(); ++y)
        for (int x = 0; x < size.width(); ++x)
            for (int c = 0; c < 4; ++c) {
                // The pixel below where pixel i's stretch starts and the next 3, more than a stretch reaches; share() gives 0 to
                // those outside it.
                const auto near = [](int i, int belowLength, int length) {
                    const int at = int(qint64(i) * belowLength / length);
                    return std::pair(at, std::min(belowLength - 1, at + 3));
                };
                const auto [y0, y1] = near(y, below.height(), size.height());
                const auto [x0, x1] = near(x, below.width(), size.width());
                qint64 sum = 0;
                for (int ky = y0; ky <= y1; ++ky)
                    for (int kx = x0; kx <= x1; ++kx)
                        sum += below.constScanLine(ky)[kx * 4 + c] * share(y, ky, below.height(), size.height()) *
                               share(x, kx, below.width(), size.width());
                const qint64 whole = qint64(below.width()) * below.height();
                // sum / whole to the nearest, an exact half down
                qint64 value = sum / whole;
                if (2 * (sum - value * whole) > whole)
                    ++value;
                out.scanLine(y)[x * 4 + c] = uchar(value);
            }
    return out;
}

std::vector<QImage> wholeChain(const QImage& base) {
    std::vector<QImage> levels{base};
    while (levels.back().width() > 1 || levels.back().height() > 1)
        levels.push_back(reduced(levels.back()));
    return levels;
}

// What a texture's levels hold after the chain's updates: [0] is the base, kept by the test.
struct Texture {
    std::vector<QImage> levels;

    explicit Texture(const QSize& base) {
        for (int level = 0; level <= MipmapChain::levelsAfter(base); ++level) {
            levels.emplace_back(MipmapChain::levelSize(base, level), QImage::Format_RGBA8888_Premultiplied);
            levels.back().fill(Qt::black);  // not what any level works out to from noise
        }
    }

    MipmapChain::Put put() {
        return [this](int level, const QRect& rect, const uchar* bits, qsizetype bytesPerLine) {
            ASSERT_GE(level, 1);
            ASSERT_LT(std::size_t(level), levels.size());
            QImage& to = levels[std::size_t(level)];
            ASSERT_TRUE(to.rect().contains(rect)) << level;
            for (int y = 0; y < rect.height(); ++y)
                std::memcpy(to.scanLine(rect.top() + y) + rect.left() * 4, bits + y * bytesPerLine, std::size_t(rect.width()) * 4);
        };
    }
};

void expectLevelsAre(const Texture& texture, const std::vector<QImage>& want, const char* when) {
    ASSERT_EQ(texture.levels.size(), want.size()) << when;
    for (std::size_t level = 1; level < want.size(); ++level)
        EXPECT_EQ(texture.levels[level], want[level])
            << when << ", level " << level << " of " << want.front().width() << " x " << want.front().height();
}

const QSize kSizes[] = {{1, 1}, {2, 1}, {1, 7}, {7, 1}, {2, 3}, {5, 5}, {13, 9}, {64, 64}, {130, 67}, {300, 257}, {1025, 3}, {129, 513}};

}

TEST(MipmapChain, LevelsHaveOpenGLsSizes) {
    EXPECT_EQ(MipmapChain::levelsAfter(QSize(1, 1)), 0);
    EXPECT_EQ(MipmapChain::levelsAfter(QSize(15000, 15000)), 13);
    EXPECT_EQ(MipmapChain::levelsAfter(QSize(1025, 3)), 10);
    EXPECT_EQ(MipmapChain::levelSize(QSize(15000, 15000), 3), QSize(1875, 1875));
    EXPECT_EQ(MipmapChain::levelSize(QSize(15000, 15000), 4), QSize(937, 937));
    EXPECT_EQ(MipmapChain::levelSize(QSize(1025, 3), 2), QSize(256, 1));
    EXPECT_EQ(MipmapChain::levelSize(QSize(1025, 3), 10), QSize(1, 1));
    EXPECT_TRUE(MipmapChain(QSize(1, 1)).isNull());
}

TEST(MipmapChain, TheWholeBaseGivesTheWholeReduction) {
    for (const QSize& size : kSizes) {
        const QImage base = noise(size, quint32(size.width() * 7919 + size.height()));
        Texture texture(size);
        MipmapChain chain(size);
        chain.update(QRegion(base.rect()), base.constBits(), base.bytesPerLine(), texture.put());
        expectLevelsAre(texture, wholeChain(base), "whole");
    }
}

// Changes anywhere, of any size, none aligned to a level's pixels: the levels stay what reducing the whole base again gives.
TEST(MipmapChain, ChangedAreasGiveWhatTheWholeWouldGive) {
    QRandomGenerator random(11);
    for (const QSize& size : kSizes) {
        QImage base = noise(size, 3);
        Texture texture(size);
        MipmapChain chain(size);
        chain.update(QRegion(base.rect()), base.constBits(), base.bytesPerLine(), texture.put());
        for (int change = 0; change < 12; ++change) {
            QRegion changed;
            for (int i = 0; i < 1 + change % 3; ++i) {
                const int x = random.bounded(size.width()), y = random.bounded(size.height());
                const QRect r(x, y, 1 + random.bounded(size.width() - x), 1 + random.bounded(std::min(size.height() - y, 40)));
                const QImage patch = noise(r.size(), random.generate());
                for (int py = 0; py < r.height(); ++py)
                    std::memcpy(base.scanLine(r.top() + py) + r.left() * 4, patch.constScanLine(py), std::size_t(r.width()) * 4);
                changed += r;
            }
            chain.update(changed, base.constBits(), base.bytesPerLine(), texture.put());
            expectLevelsAre(texture, wholeChain(base), "after a change");
        }
    }
}

// Single pixels at the edges and in the last row and column, where an odd side's pixels are spread over 2 + 1 / n below.
TEST(MipmapChain, APixelAtAnOddEdgeReachesTheLastLevelPixel) {
    for (const QSize size : {QSize(129, 513), QSize(15, 1), QSize(3, 3)}) {
        QImage base = noise(size, 5);
        Texture texture(size);
        MipmapChain chain(size);
        chain.update(QRegion(base.rect()), base.constBits(), base.bytesPerLine(), texture.put());
        for (const QPoint p : {QPoint(size.width() - 1, size.height() - 1), QPoint(size.width() - 1, 0), QPoint(0, size.height() - 1)}) {
            base.setPixel(p, qPremultiply(qRgba(255, 255, 255, 255)));
            chain.update(QRegion(QRect(p, QSize(1, 1))), base.constBits(), base.bytesPerLine(), texture.put());
            expectLevelsAre(texture, wholeChain(base), "after an edge pixel");
        }
    }
}

// Large enough that the levels below the kept one are worked out in more than one stripe.
TEST(MipmapChain, ALargeBaseInStripesGivesTheWholeReduction) {
    for (const QSize size : {QSize(2200, 2200), QSize(2201, 2203)}) {
        const QImage base = noise(size, 9);
        Texture texture(size);
        MipmapChain chain(size);
        chain.update(QRegion(base.rect()), base.constBits(), base.bytesPerLine(), texture.put());
        expectLevelsAre(texture, wholeChain(base), "whole, in stripes");
    }
}
