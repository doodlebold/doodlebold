// How the Magic Wand and the Bucket find an area under soft lines and between gaps, and the worker that tunes a click.
#include "core/selection/MagicWand.h"
#include "core/selection/WandAreas.h"
#include "core/selection/WandWorker.h"
#include "core/util/CpuCores.h"

#include <gtest/gtest.h>

#include <QImage>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <numbers>
#include <optional>
#include <vector>

using namespace doodlebold;
using selection::WandMode;
using selection::WandOptions;

namespace {

constexpr int kSolidLine = 255;
constexpr int kGaps[] = {0, 1, 4, 8, 16, 32, 64, 100};  // Close Gaps, from its least to its most

// A layer of black, as solid at each pixel as `alpha(x, y)`.
template <typename Alpha> TiledImage layerOf(QSize size, const Alpha& alpha) {
    QImage pic(size, QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < size.height(); ++y)
        for (int x = 0; x < size.width(); ++x)
            pic.setPixel(x, y, qRgba(0, 0, 0, alpha(x, y)));
    TiledImage out(size);
    out.writeImage(pic, {0, 0});
    return out;
}

// Black all over but for `hole`, which is clear: a shape's inside, with hard edges.
TiledImage holeIn(QSize size, const QPainterPath& hole) {
    QImage pic(size, QImage::Format_ARGB32_Premultiplied);
    pic.fill(Qt::black);
    QPainter p(&pic);
    p.setCompositionMode(QPainter::CompositionMode_Clear);
    p.fillPath(hole, Qt::black);
    p.end();
    TiledImage out(size);
    out.writeImage(pic, {0, 0});
    return out;
}

WandOptions transparentArea(int limit = 0, int gap = 0) {
    WandOptions o;
    o.mode = WandMode::EnclosedTransparent;
    o.transparencyRange = limit;
    o.gapTolerance = gap;
    o.antialias = false;
    return o;
}

bool inside(const SelectionMask& m, int x, int y) {
    return m.at(x, y) == SelectionMask::kOne;
}

int pixelsIn(const SelectionMask& m, const QRect& within) {
    int n = 0;
    for (int y = within.top(); y <= within.bottom(); ++y)
        for (int x = within.left(); x <= within.right(); ++x)
            n += m.at(x, y) > 0;
    return n;
}

int pixelsIn(const SelectionMask& m) {
    return pixelsIn(m, QRect(QPoint(0, 0), m.size()));
}

bool same(const SelectionMask& a, const SelectionMask& b) {
    for (int y = 0; y < a.size().height(); ++y)
        for (int x = 0; x < a.size().width(); ++x)
            if (a.at(x, y) != b.at(x, y))
                return false;
    return true;
}

// A line down the canvas at x = 60, `darkest` in its middle and fading over 10 px to each side, from the top edge to the bottom one.
constexpr QSize kLineCanvas(120, 80);
constexpr int kMiddle = 60, kFade = 10;

int softLine(int x, int darkest) {
    return std::max(0, darkest - std::abs(x - kMiddle) * darkest / kFade);
}

}

TEST(MagicWand, SoftLineTakenToItsDarkest) {
    constexpr int kDarkest = 200;
    const TiledImage layer = layerOf(kLineCanvas, [](int x, int) { return softLine(x, kDarkest); });
    for (const int limit : {0, 50, 128, 199}) {
        const SelectionMask m = selection::magicWand(layer, {10, 40}, transparentArea(limit));
        for (int y = 0; y < kLineCanvas.height(); ++y) {
            EXPECT_TRUE(inside(m, kMiddle - 1, y)) << "a pale rim at limit " << limit;
            EXPECT_FALSE(inside(m, kMiddle + 1, y)) << "past the darkest at limit " << limit;
        }
    }
    EXPECT_TRUE(inside(selection::magicWand(layer, {10, 40}, transparentArea(kDarkest)), 110, 40)) << "a limit this high sees no line";
}

TEST(MagicWand, SolidPartIsNeverEntered) {
    const TiledImage layer = layerOf(kLineCanvas, [](int x, int) { return std::min(kSolidLine, 2 * softLine(x, 250)); });
    const SelectionMask m = selection::magicWand(layer, {10, 40}, transparentArea());
    for (int x = 0; x < kLineCanvas.width(); ++x)
        EXPECT_EQ(inside(m, x, 40), x < kMiddle && 2 * softLine(x, 250) < 252) << x;
}

// A break in the line, closed by Close Gaps: neither area runs through it, nor round the ends to the other side's soft edge.
TEST(MagicWand, NoCreepRoundALinesEnd) {
    constexpr int kBreakTop = 36, kBreakEnd = 42;
    const TiledImage layer = layerOf(kLineCanvas, [](int x, int y) { return y >= kBreakTop && y < kBreakEnd ? 0 : softLine(x, 200); });
    const SelectionMask left = selection::magicWand(layer, {10, 40}, transparentArea(0, 32));
    const SelectionMask right = selection::magicWand(layer, {110, 40}, transparentArea(0, 32));
    const QRect leftHalf(0, 0, kMiddle, kLineCanvas.height()), rightHalf(kMiddle + 1, 0, kMiddle - 1, kLineCanvas.height());
    EXPECT_EQ(pixelsIn(left, rightHalf), 0);
    EXPECT_EQ(pixelsIn(right, leftHalf), 0);
    EXPECT_EQ(pixelsIn(left, leftHalf), leftHalf.width() * leftHalf.height());
    EXPECT_EQ(pixelsIn(right, rightHalf), rightHalf.width() * rightHalf.height());
}

// The whole shape at every Close Gaps, its points included, and nothing outside it.
TEST(MagicWand, CornersStayFull) {
    constexpr QSize kCanvas(260, 260);
    constexpr int kPoints = 5;
    constexpr double kOuter = 120, kInner = 60;  // px from the star's middle to its points and to the notches between them
    QPainterPath star, wedge;
    for (int i = 0; i < 2 * kPoints; ++i) {
        const double turn = i * std::numbers::pi / kPoints, far = i % 2 ? kInner : kOuter;
        const QPointF at(130 + far * std::sin(turn), 130 - far * std::cos(turn));
        i ? star.lineTo(at) : star.moveTo(at);
    }
    wedge.addPolygon(QPolygonF({{20, 90}, {240, 130}, {20, 170}}));
    for (const QPainterPath& shape : {star, wedge}) {
        const TiledImage layer = holeIn(kCanvas, shape);
        const SelectionMask whole = selection::magicWand(layer, {100, 130}, transparentArea());
        ASSERT_GT(pixelsIn(whole), 0);
        for (const int gap : kGaps)
            EXPECT_TRUE(same(selection::magicWand(layer, {100, 130}, transparentArea(0, gap)), whole)) << "Close Gaps " << gap;
    }
}

// A shape wider than a line, soft or half solid all over: the area stops at its rim, and no ring is left inside it.
TEST(MagicWand, WideShapeKeepsNoRing) {
    constexpr QSize kCanvas(260, 260);
    static constexpr QRect kShape(60, 60, 140, 140);
    constexpr int kSoft = 4, kMostInto = 3;  // px its edge fades over; px the area may go into it past that
    const auto depth = [](int x, int y) {
        return 1 + std::min({x - kShape.left(), y - kShape.top(), kShape.right() - x, kShape.bottom() - y});
    };
    for (const int solid : {128, 240, kSolidLine})
        for (const int soft : {1, kSoft}) {
            const TiledImage layer = layerOf(kCanvas, [&](int x, int y) { return solid * std::clamp(depth(x, y), 0, soft) / soft; });
            const SelectionMask m = selection::magicWand(layer, {10, 10}, transparentArea());
            const int into = soft + kMostInto;
            EXPECT_EQ(pixelsIn(m, kShape.adjusted(into, into, -into, -into)), 0) << "solid " << solid << ", soft " << soft;
        }
}

// Two strokes side by side leave a slit too narrow for Close Gaps to go into: it opens into the clicked area alone, so it's part of it.
TEST(MagicWand, PocketIsPartOfItsArea) {
    constexpr QSize kCanvas(200, 200);
    static constexpr QRect kSlit(100, 60, 4, 50);
    const TiledImage layer = layerOf(kCanvas, [](int x, int y) {
        const bool strokes = QRect(94, 60, 16, 50).contains(x, y) && !kSlit.contains(x, y);
        return strokes || QRect(94, 110, 16, 6).contains(x, y) ? kSolidLine : 0;
    });
    for (const int gap : kGaps) {
        const SelectionMask m = selection::magicWand(layer, {20, 20}, transparentArea(0, gap));
        EXPECT_EQ(pixelsIn(m, kSlit), kSlit.width() * kSlit.height()) << "Close Gaps " << gap;
    }
}

// A gap beside the canvas's edge closes only up to half as wide as one between two lines.
TEST(MagicWand, CanvasEdgeIsNoLine) {
    constexpr int kGap = 32;
    for (const int opening : {14, 20}) {
        const TiledImage layer = layerOf(kLineCanvas, [&](int x, int y) { return x == kMiddle && y >= opening ? kSolidLine : 0; });
        EXPECT_EQ(inside(selection::magicWand(layer, {10, 40}, transparentArea(0, kGap)), 110, 40), opening > kGap / 2) << opening;
    }
}

TEST(MagicWand, AnyThreadCountSameMask) {
    constexpr QSize kCanvas(330, 270);  // several tiles and bands each way, neither side a multiple of them
    const TiledImage layer = layerOf(kCanvas, [](int x, int y) {
        const int ring = std::abs((x - 150) * (x - 150) + (y - 130) * (y - 130) - 100 * 100) / 100;
        const int wave = std::abs(y - 130 - (x % 80 - 40) / 2) * 30;
        const bool gap = x % 90 < 7;
        return gap ? 0 : std::clamp(240 - std::min(ring * 25, wave), 0, 255);
    });
    for (const WandMode mode : {WandMode::EnclosedTransparent, WandMode::SimilarColour})
        for (const int gap : kGaps) {
            WandOptions o = transparentArea(20, gap);
            o.mode = mode;
            o.colourThreshold = 20;
            cpu_cores::setLimit(1);
            const SelectionMask one = selection::magicWand(layer, {150, 90}, o);
            cpu_cores::setLimit(0);
            EXPECT_TRUE(same(selection::magicWand(layer, {150, 90}, o), one)) << "mode " << int(mode) << ", Close Gaps " << gap;
        }
}

namespace {

// Lines wherever a wave is high, over several bands and strips each way: thin and thick ones, and specks.
wand_areas::LineMap wavyLines(int limit) {
    wand_areas::LineMap lines(330, 270);
    for (int y = 0; y < lines.height(); ++y)
        for (int x = 0; x < lines.width(); ++x)
            lines.row(y)[x] =
                (x * x / 97 + y * 7 + x * y / 61) % 53 < 2 || (x / 90 + y / 70) % 3 == 2 ? std::uint8_t(limit + 1) : std::uint8_t(limit);
    return lines;
}

}

TEST(WandAreas, DistanceIsExactToTheCap) {
    constexpr int kLimit = 40, kCap = 9;
    const wand_areas::LineMap lines = wavyLines(kLimit);
    const auto distance2 = wand_areas::distanceToLines(lines, kCap, kLimit);
    for (int y = 0; y < lines.height(); ++y)
        for (int x = 0; x < lines.width(); ++x) {
            int nearest = kCap * kCap;
            for (int ly = std::max(0, y - kCap); ly < std::min(lines.height(), y + kCap); ++ly)
                for (int lx = std::max(0, x - kCap); lx < std::min(lines.width(), x + kCap); ++lx)
                    if (lines.row(ly)[lx] > kLimit)
                        nearest = std::min(nearest, (lx - x) * (lx - x) + (ly - y) * (ly - y));
            ASSERT_EQ(distance2.row(y)[x], nearest) << x << "," << y;
        }
}

// The short way to an area with no gap to close says what the long one does.
TEST(WandAreas, JoinedToIsAGapOfNone) {
    constexpr int kLimit = 40;
    const wand_areas::LineMap lines = wavyLines(kLimit);
    const std::atomic<bool> stop = false;
    const auto areas = wand_areas::partAreas(lines, 0, kLimit, stop);
    ASSERT_TRUE(areas);
    ASSERT_GT(areas->count(), 2);
    std::vector<std::uint8_t> joined(lines.size());
    for (std::size_t clicked = 0; clicked < lines.size(); clicked += 9973) {  // a prime, so the clicks are all over
        if (areas->area[clicked] < 0)
            continue;
        wand_areas::joinedTo(lines, kLimit, clicked, joined.data());
        for (std::size_t i = 0; i < lines.size(); ++i)
            ASSERT_EQ(joined[i], areas->area[i] < 0 ? 0 : areas->area[i] == areas->area[clicked] ? 1 : 2) << i << " from " << clicked;
    }
}

TEST(WandAreas, StoppedPartingGivesNothing) {
    constexpr int kLimit = 40, kGap = 8;
    const std::atomic<bool> stop = true;
    EXPECT_FALSE(wand_areas::partAreas(wavyLines(kLimit), kGap, kLimit, stop));
}

TEST(MagicWand, StoppedSearchGivesNothing) {
    const std::atomic<bool> stop = true;
    EXPECT_FALSE(selection::magicWand(TiledImage(kLineCanvas), {10, 40}, transparentArea(), stop));
}

namespace {

// Clear left of the line, half solid right of it, so the limit says how much a click takes in.
selection::WandWorker::Work workWith(int limit) {
    const auto alpha = [](int x, int) { return x == kMiddle ? kSolidLine : x > kMiddle ? 100 : x > 30 ? 50 : 0; };
    return {layerOf(kLineCanvas, alpha), {10, 40}, transparentArea(limit), std::nullopt, selection::CombineMode::Replace};
}

}

TEST(WandWorker, NewestSettingsWin) {
    std::atomic<int> landed = 0;
    selection::WandWorker worker([&landed] { ++landed; });
    constexpr int kWanted = 60;  // more values than searches could keep up with
    for (int limit = 0; limit <= kWanted; ++limit)
        worker.want(workWith(limit));
    worker.waitUntilDone();
    const auto done = worker.takeDone();
    ASSERT_FALSE(done.empty());
    ASSERT_TRUE(done.back().selection);
    EXPECT_EQ(done.back().work.options.transparencyRange, kWanted);
    EXPECT_TRUE(same(*done.back().selection, selection::magicWand(workWith(kWanted).source, {10, 40}, transparentArea(kWanted))));
    EXPECT_TRUE(worker.takeDone().empty()) << "each is handed over once";
}

TEST(WandWorker, DroppedClickLeavesNothing) {
    selection::WandWorker worker([] {});
    for (int limit = 0; limit < 20; ++limit)
        worker.want(workWith(limit));
    worker.drop();
    worker.waitUntilDone();
    for (const auto& done : worker.takeDone())
        EXPECT_FALSE(done.selection);
    worker.want(workWith(60));
    worker.waitUntilDone();
    const auto after = worker.takeDone();
    ASSERT_EQ(after.size(), 1U);
    EXPECT_TRUE(after.front().selection) << "the next click's is worked out";
}

TEST(WandWorker, CombinesWithWhatWasSelected) {
    selection::WandWorker worker([] {});
    auto work = workWith(0);
    work.before = selection::rectangle(kLineCanvas, QRectF(90, 10, 20, 20), false);
    work.combine = selection::CombineMode::Add;
    worker.want(std::move(work));
    worker.waitUntilDone();
    const auto done = worker.takeDone();
    ASSERT_EQ(done.size(), 1U);
    ASSERT_TRUE(done.front().selection);
    EXPECT_TRUE(inside(*done.front().selection, 100, 20));
    EXPECT_TRUE(inside(*done.front().selection, 10, 40));
}
