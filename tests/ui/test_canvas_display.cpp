#include "core/document/Document.h"
#include "core/input/TabletStats.h"
#include "core/raster/TiledImage.h"
#include "ui/CanvasView.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QImage>
#include <QPainter>
#include <QRandomGenerator>

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdlib>
#include <memory>

using namespace doodlebold;

namespace {

// Each side of `canvas` is covered by the parts' shown rectangles exactly once, and each holds its shown part with the margin.
void expectCovers(const std::vector<CanvasView::TexturePart>& parts, const QSize& canvas, int largest) {
    const QRect whole(QPoint(0, 0), canvas);
    QRegion covered;
    qint64 area = 0;
    for (const CanvasView::TexturePart& part : parts) {
        EXPECT_LE(part.held.width(), largest);
        EXPECT_LE(part.held.height(), largest);
        EXPECT_EQ(part.held, part.shown.adjusted(-CanvasView::kTextureMargin, -CanvasView::kTextureMargin, CanvasView::kTextureMargin,
                                                 CanvasView::kTextureMargin) &
                                 whole);
        EXPECT_EQ(part.shown.left() % CanvasView::kTextureAlign, 0);
        EXPECT_EQ(part.shown.top() % CanvasView::kTextureAlign, 0);
        covered += part.shown;
        area += qint64(part.shown.width()) * part.shown.height();
    }
    EXPECT_EQ(covered, QRegion(whole));
    EXPECT_EQ(area, qint64(canvas.width()) * canvas.height());
}

// Noise with lines through it, so every way of sampling shows.
QImage pattern(const QSize& size) {
    QImage img(size, QImage::Format_ARGB32_Premultiplied);
    QRandomGenerator random(7);
    for (int y = 0; y < size.height(); ++y) {
        auto* row = reinterpret_cast<QRgb*>(img.scanLine(y));
        for (int x = 0; x < size.width(); ++x)
            row[x] = qPremultiply(QRgb(random.generate() | 0xff000000u));
    }
    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing);
    for (int i = 0; i < 40; ++i) {
        p.setPen(QPen(QColor::fromHsv(i * 9, 255, 200), 1 + i % 7));
        p.drawLine(QPointF(i * 53.0, 0), QPointF(size.width() - i * 31.0, size.height()));
    }
    return img;
}

struct View {
    TabletStats stats;
    Document doc;
    std::unique_ptr<CanvasView> canvas;

    View(const QImage& picture, int largestTexture) : doc(picture.size(), Qt::white) {
        doc.paintTarget(doc.currentLayerId()).value()->writeImage(picture, {0, 0});
        CanvasView::setLargestTextureForTesting(largestTexture);
        canvas = std::make_unique<CanvasView>(&doc, &stats);
        canvas->resize(640, 400);
        canvas->show();
        QElapsedTimer shown;
        shown.start();
        while (!canvas->isValid() && shown.elapsed() < 5000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        CanvasView::setLargestTextureForTesting(0);
        canvas->resetView();
    }

    QImage shot(double zoom, double degrees, bool fast, const QPointF& focus) {
        canvas->setFastZoomedOut(fast);
        canvas->resetView();
        canvas->setZoom(zoom, canvas->rect().center());
        canvas->centreOn(focus);
        canvas->setRotation(degrees);
        QCoreApplication::processEvents();
        return canvas->grabFramebuffer();
    }
};

int largestDifference(const QImage& a, const QImage& b) {
    int most = 0;
    for (int y = 0; y < a.height(); ++y)
        for (int x = 0; x < a.width(); ++x) {
            const QRgb p = a.pixel(x, y), q = b.pixel(x, y);
            most = std::max({most, std::abs(qRed(p) - qRed(q)), std::abs(qGreen(p) - qGreen(q)), std::abs(qBlue(p) - qBlue(q))});
        }
    return most;
}

}

TEST(CanvasDisplay, ACanvasThatFitsIsOneTexture) {
    const auto parts = CanvasView::textureLayout(QSize(3000, 2000), 16384);
    ASSERT_EQ(parts.size(), 1u);
    EXPECT_EQ(parts[0].shown, QRect(0, 0, 3000, 2000));
    EXPECT_EQ(parts[0].held, QRect(0, 0, 3000, 2000));
    EXPECT_EQ(CanvasView::textureLayout(QSize(16384, 16384), 16384).size(), 1u);
}

TEST(CanvasDisplay, ALargerCanvasIsCutWithinTheLimit) {
    for (const auto& [canvas, largest] : {std::pair{QSize(16384, 16384), 8192}, std::pair{QSize(20000, 300), 16384},
                                          std::pair{QSize(3000, 2000), 1024}, std::pair{QSize(2048, 1024), 1024}}) {
        SCOPED_TRACE(QStringLiteral("%1x%2 in %3").arg(canvas.width()).arg(canvas.height()).arg(largest).toStdString());
        const auto parts = CanvasView::textureLayout(canvas, largest);
        EXPECT_GT(parts.size(), 1u);
        expectCovers(parts, canvas, largest);
    }
    // As few cuts as fit: 16384 in 8192 takes three a side, each 5632 shown (11 × 512).
    const auto parts = CanvasView::textureLayout(QSize(16384, 16384), 8192);
    EXPECT_EQ(parts.size(), 9u);
    EXPECT_EQ(parts[0].shown, QRect(0, 0, 5632, 5632));
    EXPECT_EQ(parts[4].held, QRect(5632 - 256, 5632 - 256, 5632 + 512, 5632 + 512));
}

// A canvas cut into textures looks as it would in one, magnified, at its pixels, zoomed out with and without mipmaps and
// turned, right across the cuts.
TEST(CanvasDisplay, CutCanvasMatchesOneTexture) {
    const QImage picture = pattern(QSize(2048, 1024));
    View whole(picture, 0);
    if (!whole.canvas->isValid() || whole.canvas->grabFramebuffer().isNull())
        GTEST_SKIP() << "no OpenGL on this platform";
    View cut(picture, 1024);
    const QPointF onACut(1024, 512);
    struct Shot {
        double zoom, degrees;
        bool fast;
        int tolerance;  // texture coordinates are rounded a little differently in a part than in the whole
    };
    for (const Shot& s : {Shot{2.5, 0, false, 1}, Shot{2.5, 30, false, 1}, Shot{1, 0, false, 1}, Shot{0.7, 0, false, 1},
                          Shot{0.4, 30, false, 1}, Shot{0.4, 0, true, 1}, Shot{0.1, 0, false, 1}, Shot{0.1, 0, true, 1}}) {
        SCOPED_TRACE(QStringLiteral("zoom %1, %2°%3").arg(s.zoom).arg(s.degrees).arg(s.fast ? ", fast" : "").toStdString());
        const QImage a = whole.shot(s.zoom, s.degrees, s.fast, onACut), b = cut.shot(s.zoom, s.degrees, s.fast, onACut);
        ASSERT_EQ(a.size(), b.size());
        EXPECT_LE(largestDifference(a, b), s.tolerance);
    }
}

// Zoomed out far enough for the reduced picture (kReducedFromZoom), the view looks as it does from the full texture's mipmaps, its
// last row and column too, on a canvas whose last blocks are part off it, as 12033 x 12021 is at 16: the reduced picture's last
// pixels are the average of the canvas pixels in their block, and each of its pixels lies over its own block, not stretched over the
// canvas. The teal's white right part starts on a block's edge far from the left, where a stretch moves it most.
TEST(CanvasDisplay, ReducedViewMatchesMipmaps) {
    constexpr int kBlock = 16;  // the reduced picture's blocks at kZoom
    constexpr double kZoom = 1.0 / kBlock;
    // Levels a channel may differ by. The mipmaps' level-4 pixels are 1601 / 100 canvas pixels across, not 16, so at the white's edge
    // they're 0.8 canvas pixels off a block's: 5 levels at most here (llvmpipe), so 16 leaves room for other graphics. With the reduced
    // picture stretched over the canvas it was 185, and 218 with its last row and column averaged with the paper as well.
    constexpr int kTolerance = 16;
    const QSize size(kBlock * 100 + 1, kBlock * 60 + 5);
    QImage picture(size, QImage::Format_ARGB32_Premultiplied);
    picture.fill(QColor(0, 68, 71));
    QPainter(&picture).fillRect(QRect(QPoint(kBlock * 80, 0), size), Qt::white);
    View view(picture, 0);
    if (!view.canvas->isValid() || view.canvas->grabFramebuffer().isNull())
        GTEST_SKIP() << "no OpenGL on this platform";
    const QPointF middle(size.width() / 2.0, size.height() / 2.0);
    const QImage reduced = view.shot(kZoom, 0, false, middle);
    CanvasView::setReducedViewForTesting(false);
    const QImage mipmapped = view.shot(kZoom, 0, false, middle);
    CanvasView::setReducedViewForTesting(true);
    ASSERT_EQ(reduced.size(), mipmapped.size());
    EXPECT_LE(largestDifference(reduced, mipmapped), kTolerance);
}

// A canvas with styles is never drawn from less than its half-size picture, where a stroke or bevel of a few pixels still has its shape:
// zoomed far out it looks as it does from the full texture, shown Fast too, whose picture would otherwise be sampled without mipmaps.
// Without that stop it was 96 levels off here (llvmpipe), and Fast without them 149.
TEST(CanvasDisplay, StylesStopAtHalfSize) {
    constexpr double kZoom = 1.0 / 16;
    constexpr int kTolerance = 16;  // ReducedViewMatchesMipmaps'
    QImage picture(1600, 960, QImage::Format_ARGB32_Premultiplied);
    picture.fill(Qt::transparent);
    QPainter(&picture).fillRect(QRect(300, 200, 900, 500), QColor(200, 90, 40));
    View view(picture, 0);
    if (!view.canvas->isValid() || view.canvas->grabFramebuffer().isNull())
        GTEST_SKIP() << "no OpenGL on this platform";
    LayerProps props = view.doc.currentLayer()->props;
    LayerStyles styles;
    styles.stroke.on = styles.bevel.on = true;
    styles.stroke.size = 6;
    styles.stroke.paint.colour = 0xff000000;
    props.styles = styles;
    ASSERT_TRUE(view.doc.setLayerProps(view.doc.currentLayerId(), props).ok());
    const QPointF middle(800, 480);
    const QImage reduced = view.shot(kZoom, 0, false, middle);
    CanvasView::setReducedViewForTesting(false);
    const QImage mipmapped = view.shot(kZoom, 0, false, middle);
    CanvasView::setReducedViewForTesting(true);
    EXPECT_LE(largestDifference(reduced, mipmapped), kTolerance);
    EXPECT_EQ(largestDifference(view.shot(kZoom, 0, true, middle), reduced), 0) << "Fast";
}

// After showInViewFirst a frame draws only what is in view, and the rest once the view rests or is moved to it, always as if all of it
// had been drawn. Without it a change goes up whole, as ever.
TEST(CanvasDisplay, InViewFirstThenTheRest) {
    constexpr int kSettleMs = 5000;
    QImage picture(3000, 2000, QImage::Format_ARGB32_Premultiplied);
    picture.fill(Qt::transparent);
    {
        QPainter p(&picture);
        for (int x = 100; x < picture.width(); x += 400)
            p.fillRect(QRect(x, 100, 200, 1700), QColor(200, 90, 40));
    }
    View view(picture, 0);
    if (!view.canvas->isValid() || view.canvas->grabFramebuffer().isNull())
        GTEST_SKIP() << "no OpenGL on this platform";
    const LayerId layer = view.doc.currentLayerId();
    LayerStyles styles;
    styles.stroke.on = styles.dropShadow.on = true;
    const auto settle = [&] {
        QElapsedTimer waited;
        waited.start();
        while (view.canvas->isBehindForTesting() && waited.elapsed() < kSettleMs)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        return !view.canvas->isBehindForTesting();
    };
    const QPointF left(300, 500), right(2700, 1500);
    for (const double zoom : {1.0, 0.4}) {
        SCOPED_TRACE(zoom);
        view.shot(zoom, 0, false, left);
        EXPECT_TRUE(settle());

        ++styles.stroke.size;
        view.canvas->showInViewFirst();
        view.doc.previewLayerStyles({layer}, {}, styles, styles.dropShadow.light.angle);
        const QImage seen = view.shot(zoom, 0, false, left);
        EXPECT_TRUE(view.canvas->isBehindForTesting()) << "the part out of view waits";
        const QImage moved = view.shot(zoom, 0, false, right);
        EXPECT_TRUE(settle());
        const QImage rested = view.shot(zoom, 0, false, right);

        // The same values again, all drawn at once.
        view.doc.endStylesPreview();
        view.shot(zoom, 0, false, left);
        EXPECT_TRUE(settle());
        view.doc.previewLayerStyles({layer}, {}, styles, styles.dropShadow.light.angle);
        EXPECT_EQ(largestDifference(view.shot(zoom, 0, false, left), seen), 0);
        EXPECT_EQ(largestDifference(view.shot(zoom, 0, false, right), moved), 0);
        EXPECT_EQ(largestDifference(moved, rested), 0);
    }
}
