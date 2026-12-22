#include "core/document/Document.h"
#include "core/transform/Lift.h"
#include "core/transform/Warp.h"
#include "core/util/CpuCores.h"

#include <gtest/gtest.h>

#include <QPolygonF>
#include <QTransform>

#include <algorithm>
#include <cmath>
#include <cstdlib>

using namespace doodlebold;
using namespace doodlebold::transform;

namespace {

const QSize kCanvas(260, 220);

const Interpolation kAllModes[] = {Interpolation::Nearest, Interpolation::Bilinear, Interpolation::Bicubic, Interpolation::Lanczos2,
                                   Interpolation::Lanczos3};

// Every pixel of r a colour of its own, partly see-through.
TiledImage pattern(const QRect& r) {
    TiledImage img(kCanvas);
    for (int y = r.top(); y <= r.bottom(); ++y)
        for (int x = r.left(); x <= r.right(); ++x) {
            Channel* p = img.writableTile(x / Tile::kSize, y / Tile::kSize)->at(x % Tile::kSize, y % Tile::kSize);
            const int a = 6000 + ((x * 37 + y * 91) % 10000);
            p[3] = static_cast<Channel>(a);
            p[0] = static_cast<Channel>(a * ((x * 5) % 100) / 100);
            p[1] = static_cast<Channel>(a * ((y * 7) % 100) / 100);
            p[2] = static_cast<Channel>(a * ((x + y) % 100) / 100);
        }
    return img;
}

const QRect kBox(40, 30, 85, 51);

// Every tile the same, past the canvas too.
void expectSameTiles(const TiledImage& a, const TiledImage& b) {
    std::size_t held = 0, others = 0;
    for (const auto& [c, t] : a.tiles()) {
        if (!t)
            continue;
        ++held;
        const Tile* o = b.tile(c.x, c.y);
        ASSERT_TRUE(o) << "tile " << c.x << "," << c.y;
        ASSERT_EQ(t->px, o->px) << "tile " << c.x << "," << c.y;
    }
    for (const auto& [c, t] : b.tiles())
        others += t ? 1 : 0;
    EXPECT_EQ(held, others);
}

bool same(const TiledImage& a, const TiledImage& b) {
    for (int y = 0; y < a.size().height(); ++y)
        for (int x = 0; x < a.size().width(); ++x)
            if (a.pixel(x, y) != b.pixel(x, y))
                return false;
    return true;
}

Warp fresh(const QRect& box, int cells) {
    return Warp::over(box, Quad::of(QRectF(box)), 0.0, cells);
}

// A warp of three cells with its two inner columns pulled up and out, as a label wrapped round a cylinder is seen from above.
Warp wrapped(const QRect& box) {
    Warp w = fresh(box, 3);
    for (int j = 0; j <= 3; ++j) {
        w.at(1, j) += QPointF(-9, -6 + 2.0 * j);
        w.at(2, j) += QPointF(9, -6 + 2.0 * j);
    }
    return w;
}

}

// A grid left as it was laid gives the picture back exactly, whatever its cells, in every quality: also where the mesh's pieces
// meet on pixel centres (85 px over 20 pieces puts every other seam on one).
TEST(Warp, FreshGridIsExact) {
    for (const QRect& box : {kBox, QRect(41, 33, 64, 40), QRect(40, 30, 7, 5)}) {
        const TiledImage src = pattern(box);
        for (const int cells : {1, 2, 3, 10})
            for (const Interpolation q : kAllModes)
                EXPECT_TRUE(same(resample(src, box, fresh(box, cells), q), src)) << cells << " cells, quality " << int(q);
    }
}

// The surface through a grid laid over a box with no perspective is that box's bilinear mapping, at any place.
TEST(Warp, SurfaceReproducesTheQuad) {
    const Quad quad{{QPointF(30, 40), QPointF(150, 20), QPointF(170, 120), QPointF(50, 100)}};
    const auto land = pointLanding(kBox, quad, 0.0);
    for (const int cells : {1, 3, 7}) {
        const auto warped = pointLanding(kBox, Warp::over(kBox, quad, 0.0, cells));
        for (int j = 0; j <= 10; ++j)
            for (int i = 0; i <= 10; ++i) {
                const QPointF p(kBox.left() + kBox.width() * i / 10.0, kBox.top() + kBox.height() * j / 10.0);
                const QPointF d = warped(p) - land(p);
                EXPECT_LT(std::abs(d.x()) + std::abs(d.y()), 1e-9) << cells << " cells at " << i << "," << j;
            }
    }
}

// And its pixels are the box's, but for a level of rounding, inside the box. In Nearest a few pixels read the source pixel beside
// the box's: their place falls on the line between two, where the two mappings' last bits decide (3 of about 9000 here).
TEST(Warp, PixelsMatchTheQuad) {
    constexpr int kMostTies = 10;
    const TiledImage src = pattern(kBox);
    const Quad quad{{QPointF(30, 40), QPointF(150, 20), QPointF(170, 120), QPointF(50, 100)}};
    const QPolygonF inner = QPolygonF({quad.corner[0], quad.corner[1], quad.corner[2], quad.corner[3]});
    for (const Interpolation q : kAllModes) {
        const TiledImage a = resample(src, kBox, quad, q), b = resample(src, kBox, Warp::over(kBox, quad, 0.0, 3), q);
        int most = 0, ties = 0;
        for (int y = 0; y < kCanvas.height(); ++y)
            for (int x = 0; x < kCanvas.width(); ++x) {
                // Pixels well inside: the soft edge past the box's outline is weighed out to a different reach.
                if (!inner.containsPoint(QPointF(x + 0.5, y + 0.5), Qt::OddEvenFill) ||
                    inner.containsPoint(QPointF(x - 3, y), Qt::OddEvenFill) != inner.containsPoint(QPointF(x + 4, y), Qt::OddEvenFill) ||
                    inner.containsPoint(QPointF(x, y - 3), Qt::OddEvenFill) != inner.containsPoint(QPointF(x, y + 4), Qt::OddEvenFill))
                    continue;
                if (q == Interpolation::Nearest) {
                    ties += a.pixel(x, y) != b.pixel(x, y) ? 1 : 0;
                    continue;
                }
                for (int c = 0; c < 4; ++c)
                    most = std::max(most, std::abs(int(a.pixel(x, y)[c]) - int(b.pixel(x, y)[c])));
            }
        if (q == Interpolation::Nearest)
            EXPECT_LE(ties, kMostTies);
        else
            EXPECT_LE(most, 1) << int(q);
    }
}

// Dragging one point moves the picture through it: the source's pixel there lands under the point, and a cell no spline reaches
// from it (the far corner's, two cells away) stays exactly as it was.
TEST(Warp, PointPullsThePicture) {
    const QRect box(40, 30, 80, 80);
    const TiledImage src = pattern(box);
    Warp w = fresh(box, 4);
    const QPointF from = w.at(1, 1), by(13, -7);
    w.at(1, 1) += by;
    for (const Interpolation q : kAllModes) {
        const TiledImage out = resample(src, box, w, q);
        if (q == Interpolation::Nearest) {
            const QPoint source = from.toPoint(), lands = (from + by).toPoint();
            EXPECT_EQ(out.pixel(lands.x(), lands.y()), src.pixel(source.x(), source.y()));
        }
        for (int y = 90; y < 110; ++y)
            for (int x = 100; x < 120; ++x)
                ASSERT_EQ(out.pixel(x, y), src.pixel(x, y)) << int(q) << " at " << x << "," << y;
    }
    // The surface still passes through the corners.
    const auto land = pointLanding(box, w);
    EXPECT_EQ(land(QPointF(box.topLeft())), QPointF(box.topLeft()));
    EXPECT_EQ(land(QPointF(120, 110)), QPointF(120, 110));
}

// Each pixel reads where the surface itself takes it from, not the mesh's straight-sided estimate: a picture whose red rises
// evenly across and green down, weighed by Bilinear (which keeps an even rise), says where each pixel read, and the surface puts
// that place within a fiftieth of a pixel of the pixel's centre.
TEST(Warp, PixelsReadOnTheSurface) {
    const QRect box(20, 10, 100, 80);
    TiledImage src(kCanvas);
    for (int y = box.top(); y <= box.bottom(); ++y)
        for (int x = box.left(); x <= box.right(); ++x) {
            Channel* p = src.writableTile(x / Tile::kSize, y / Tile::kSize)->at(x % Tile::kSize, y % Tile::kSize);
            p[0] = static_cast<Channel>((x - box.left()) * 200);
            p[1] = static_cast<Channel>((y - box.top()) * 200);
            p[2] = 0;
            p[3] = kChannelOne;
        }
    // Laid over a box half as large again, so the picture is enlarged everywhere and the kernel never widens.
    Warp w = Warp::over(box, Quad::of(QRectF(box.left(), box.top(), box.width() * 2.0, box.height() * 2.0)), 0.0, 2);
    w.at(1, 1) += QPointF(25, -20);
    w.at(1, 0) += QPointF(0, -15);
    const TiledImage out = resample(src, box, w, Interpolation::Bilinear);
    const WarpSurface surface(w);
    double worst = 0.0;
    int checked = 0;
    for (int y = 0; y < kCanvas.height(); ++y)
        for (int x = 0; x < kCanvas.width(); ++x) {
            const auto p = out.pixel(x, y);
            if (p[3] != kChannelOne || p[0] < 200 || p[1] < 200 || p[0] > (box.width() - 2) * 200 || p[1] > (box.height() - 2) * 200)
                continue;  // only where all four pixels Bilinear weighs lie inside the box
            const double u = (p[0] / 200.0 + 0.5) / box.width(), v = (p[1] / 200.0 + 0.5) / box.height();
            const QPointF d = surface.at(u, v) - QPointF(x + 0.5, y + 0.5);
            worst = std::max(worst, std::sqrt(d.x() * d.x() + d.y() * d.y()));
            ++checked;
        }
    EXPECT_GT(checked, 5000);
    EXPECT_LT(worst, 0.02);
}

// A point dragged past its neighbours folds the surface over: nothing lands outside the warped outline, and nothing crashes.
TEST(Warp, ClipsAFoldToItsOutline) {
    const TiledImage src = pattern(kBox);
    Warp w = fresh(kBox, 3);
    w.at(1, 1) += QPointF(90, 40);
    w.at(2, 2) += QPointF(-70, -30);
    const QPolygonF outline = WarpMesh::of(WarpSurface(w), 1.0).outline();
    for (const Interpolation q : kAllModes) {
        const TiledImage out = resample(src, kBox, w, q);
        int held = 0;
        for (int y = 0; y < kCanvas.height(); ++y)
            for (int x = 0; x < kCanvas.width(); ++x)
                if (out.pixel(x, y)[3] != 0) {
                    ++held;
                    // Within a pixel of the outline: the mesh's own is a little coarser than this one.
                    bool nearby = false;
                    for (const QPointF& d : {QPointF(0, 0), QPointF(1, 0), QPointF(-1, 0), QPointF(0, 1), QPointF(0, -1)})
                        nearby = nearby || outline.containsPoint(QPointF(x + 0.5, y + 0.5) + d, Qt::WindingFill);
                    ASSERT_TRUE(nearby) << int(q) << " at " << x << "," << y;
                }
        EXPECT_GT(held, 1000) << int(q);
    }
}

// Without a fold the result reaches past the outline only as far as the smooth qualities' soft edge, and not at all in Nearest.
TEST(Warp, NothingPastTheOutline) {
    const TiledImage src = pattern(kBox);
    const Warp w = wrapped(kBox);
    const QPolygonF outline = WarpMesh::of(WarpSurface(w), 1.0).outline();
    for (const Interpolation q : kAllModes) {
        const TiledImage out = resample(src, kBox, w, q);
        // Lanczos 3 reaches 3 source pixels past the edge, at most 1.3 destination pixels each here, and a pixel more.
        const double reach = q == Interpolation::Nearest ? 1.0 : 5.0;
        for (int y = 0; y < kCanvas.height(); ++y)
            for (int x = 0; x < kCanvas.width(); ++x) {
                if (out.pixel(x, y)[3] == 0)
                    continue;
                const QPointF c(x + 0.5, y + 0.5);
                bool nearby = outline.containsPoint(c, Qt::WindingFill);
                for (qsizetype i = 0; !nearby && i < outline.size(); ++i) {
                    const QPointF a = outline[i], ab = outline[(i + 1) % outline.size()] - a, ac = c - a;
                    const double t = std::clamp(QPointF::dotProduct(ac, ab) / std::max(1e-12, QPointF::dotProduct(ab, ab)), 0.0, 1.0);
                    const QPointF off = ac - t * ab;
                    nearby = std::sqrt(QPointF::dotProduct(off, off)) <= reach;
                }
                ASSERT_TRUE(nearby) << int(q) << " at " << x << "," << y;
            }
    }
}

// Paint just past the source box changes nothing.
TEST(Warp, NothingReadFromOutside) {
    const TiledImage src = pattern(kBox);
    TiledImage beside = src;
    beside.fill(QRect(kBox.right() + 1, kBox.top(), 5, kBox.height()), Qt::red);
    beside.fill(QRect(kBox.left(), kBox.top() - 3, kBox.width(), 3), Qt::green);
    const Warp w = wrapped(kBox);
    for (const Interpolation q : kAllModes)
        EXPECT_TRUE(same(resample(beside, kBox, w, q), resample(src, kBox, w, q))) << int(q);
}

// The same pixels on any number of threads.
TEST(Warp, SameOnAnyThreadCount) {
    const QRect box(20, 20, 180, 130);  // over several tiles
    const TiledImage src = pattern(box);
    Warp w = fresh(box, 4);
    w.at(2, 2) += QPointF(30, 25);
    w.at(1, 3) += QPointF(-20, 10);
    w.at(3, 0) += QPointF(15, -12);
    std::vector<TiledImage> onAll;
    for (const Interpolation q : kAllModes)
        onAll.push_back(resample(src, box, w, q));
    for (const int cores : {1, 3}) {
        cpu_cores::setLimit(cores);
        for (std::size_t i = 0; i < std::size(kAllModes); ++i)
            EXPECT_TRUE(same(onAll[i], resample(src, box, w, kAllModes[i]))) << cores << " cores, quality " << i;
    }
    cpu_cores::setLimit(0);
}

// A selection follows the warp as the pixels do: its coverage is the alpha of an opaque layer warped alike.
TEST(Warp, SelectionFollowsThePixels) {
    const SelectionMask m = selection::marquee(kCanvas, kBox.topLeft(), kBox.bottomRight());
    TiledImage layer(kCanvas);
    layer.fill(kBox, Qt::black);
    const Warp w = wrapped(kBox);
    for (const Interpolation q : kAllModes)
        EXPECT_TRUE(selection::fromLayerAlpha(resample(layer, kBox, w, q)) == resample(m, kBox, w, q)) << int(q);
}

// landingOf marks where a carried full mask holds coverage: everywhere resampleCarried writes, and nowhere else.
TEST(Warp, LandingMatchesTheCarry) {
    const SelectionMask full = selection::marquee(kCanvas, kBox.topLeft(), kBox.bottomRight());
    const Warp w = wrapped(kBox);
    std::vector<TileCoord> tiles;
    for (int ty = 0; ty * Tile::kSize < kCanvas.height(); ++ty)
        for (int tx = 0; tx * Tile::kSize < kCanvas.width(); ++tx)
            tiles.push_back({tx, ty});
    for (const Interpolation q : kAllModes) {
        const SelectionMask carried = resampleCarried(full, kBox, w, q), landing = landingOf(full, kBox, w, q, tiles);
        for (int y = 0; y < kCanvas.height(); ++y)
            for (int x = 0; x < kCanvas.width(); ++x)
                ASSERT_EQ(carried.at(x, y) != 0, landing.at(x, y) != 0) << int(q) << " at " << x << "," << y;
    }
}

// Content far apart makes a box millions of pixels wide: the warp fills the tiles its content lands on, not the box's, as a quad
// does. A fresh grid gives it back exactly, and one with a corner moved carries the content near it.
TEST(Warp, FarContentWarpsWhatItHolds) {
    constexpr int kFar = 3'000'000;  // as Transform.FarContentComesBack: two billion tiles' box
    const TiledImage original = pattern(kBox);
    const TiledImage apart = composeOver(original, moveExactly(original, kBox, Turn::None, QPoint(kFar, -kFar)));
    const QRect box = apart.contentBounds(true);
    for (const Interpolation q : {Interpolation::Nearest, Interpolation::Bicubic})
        expectSameTiles(apart, resample(apart, box, fresh(box, 3), q));
    Warp moved = fresh(box, 3);
    moved.at(0, 3) += QPointF(40, 30);  // the bottom-left corner, by the content on the canvas
    const TiledImage out = resample(apart, box, moved, Interpolation::Bicubic);
    const QRect landed = out.contentBounds(true) & QRect(QPoint(0, 0), kCanvas);
    EXPECT_LE(std::abs(landed.left() - (kBox.left() + 40)), 4);
    EXPECT_LE(std::abs(landed.bottom() - (kBox.bottom() + 30)), 4);
}

// Filling only the tiles the source's tiles land on gives the same pixels as filling every tile of the warp's box.
TEST(Warp, ListedTilesMatch) {
    const TiledImage original = pattern(kBox);
    const TiledImage twice = composeOver(original, moveExactly(original, kBox, Turn::None, QPoint(-700, -400)));
    const QRect box = twice.contentBounds(true);
    Warp w = fresh(box, 3);
    w.at(1, 1) += QPointF(60, -40);
    w.at(3, 3) += QPointF(-30, 25);
    for (const Interpolation q : kAllModes) {
        const TiledImage every = resample(twice, box, w, q);
        visitOnlyLandingTiles() = true;
        const TiledImage listed = resample(twice, box, w, q);
        visitOnlyLandingTiles() = false;
        SCOPED_TRACE(int(q));
        expectSameTiles(every, listed);
    }
}
