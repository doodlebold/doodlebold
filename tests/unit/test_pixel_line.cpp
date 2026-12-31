#include "core/document/Document.h"
#include "core/paint/StrokeController.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <numbers>
#include <set>
#include <string>
#include <utility>
#include <vector>

// The Pixel Pen's line, pixel by pixel (PixelLine, StampWalk::walkPixels).
namespace doodlebold {
namespace {

const QSize kCanvas(400, 400);

using Pixels = std::set<std::pair<int, int>>;

InputSample at(QPointF pos, double pressure = 1.0, PointerKind kind = PointerKind::Pen) {
    InputSample sample;
    sample.pos = pos;
    sample.pressure = pressure;
    sample.kind = kind;
    return sample;
}

BrushSettings pixelPen(int px, bool sizePressure = false) {
    BrushSettings pen = defaultSettings(ToolType::PixelArtPen);
    pen.size = px * 10;
    pen.pressureSize = sizePressure;
    pen.minSize = 0;
    return pen;
}

Pixels paintedIn(const Document& doc) {
    Pixels painted;
    for (int y = 0; y < kCanvas.height(); ++y)
        for (int x = 0; x < kCanvas.width(); ++x)
            if (doc.currentLayer()->pixels.pixel(x, y)[3] > 0)
                painted.emplace(x, y);
    return painted;
}

Pixels drawn(const std::vector<InputSample>& samples, const BrushSettings& pen, int stabilizer = 0, bool inBackground = false) {
    Document doc(kCanvas, Qt::white);
    StrokeController stroke(&doc);
    if (inBackground)
        stroke.paintInBackground({}, {});
    EXPECT_TRUE(stroke.begin(samples.front(), Qt::black, pen, stabilizer));
    for (std::size_t i = 1; i < samples.size(); ++i)
        stroke.add(samples[i]);
    stroke.finish();
    return paintedIn(doc);
}

std::vector<InputSample> straight(QPointF from, QPointF to, int samples, double pressure = 1.0, PointerKind kind = PointerKind::Pen) {
    std::vector<InputSample> line;
    for (int i = 0; i <= samples; ++i)
        line.push_back(at(from + (to - from) * (double(i) / samples), pressure, kind));
    return line;
}

// A stroke that turns, crosses itself and presses unevenly.
std::vector<InputSample> scribble() {
    std::vector<InputSample> samples;
    for (int i = 0; i < 160; ++i) {
        const double t = i * 0.06;
        samples.push_back(at({200.0 + 120.0 * std::sin(t * 1.7), 200.0 + 110.0 * std::sin(t * 2.3 + 0.4)}, 0.5 + 0.48 * std::sin(t * 3.1)));
    }
    return samples;
}

// Pixels with a neighbour beside and one above or below, those two touching: the steps a clean line of single pixels has none of.
int doubledIn(const Pixels& pixels) {
    int doubled = 0;
    for (const auto& [x, y] : pixels)
        doubled +=
            (pixels.contains({x - 1, y}) || pixels.contains({x + 1, y})) && (pixels.contains({x, y - 1}) || pixels.contains({x, y + 1}));
    return doubled;
}

// How many pieces they fall into, touching sides or corners.
int piecesOf(Pixels pixels) {
    int pieces = 0;
    while (!pixels.empty()) {
        ++pieces;
        std::vector<std::pair<int, int>> open{*pixels.begin()};
        pixels.erase(pixels.begin());
        while (!open.empty()) {
            const auto [x, y] = open.back();
            open.pop_back();
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx)
                    if (pixels.erase({x + dx, y + dy}) > 0)
                        open.emplace_back(x + dx, y + dy);
        }
    }
    return pieces;
}

double distanceToSegment(QPointF p, QPointF a, QPointF b) {
    const QPointF way = b - a;
    const double t = std::clamp(QPointF::dotProduct(p - a, way) / QPointF::dotProduct(way, way), 0.0, 1.0);
    const QPointF off = p - a - way * t;
    return std::hypot(off.x(), off.y());
}

}

// One pixel for each step of the longer way, the one nearest the line, and at its end the one under the pen: with a pen, and with a mouse, as the Shift line's samples are.
TEST(PixelLine, SlantsTakeTheNearestPixel) {
    for (const PointerKind kind : {PointerKind::Pen, PointerKind::Mouse})
        for (int degrees = 0; degrees < 360; degrees += 7) {
            const double angle = degrees * std::numbers::pi / 180.0;
            const QPointF from(200.5, 200.5), way(150.0 * std::cos(angle), 150.0 * std::sin(angle));
            const Pixels line = drawn(straight(from, from + way, 30, 1.0, kind), pixelPen(1));
            const bool across = std::abs(way.x()) >= std::abs(way.y());
            const double longer = across ? std::abs(way.x()) : std::abs(way.y());
            EXPECT_NEAR(double(line.size()), longer + 1.0, 1.0) << degrees;
            const QPointF end = from + way;
            for (const auto& [x, y] : line) {
                if (x == int(end.x()) && y == int(end.y()))
                    continue;
                const QPointF off = QPointF(x + 0.5, y + 0.5) - from;
                const double t = across ? off.x() / way.x() : off.y() / way.y();
                const double aside = across ? off.y() - way.y() * t : off.x() - way.x() * t;
                EXPECT_LE(std::abs(aside), 0.51) << degrees << " at " << x << ", " << y;
            }
        }
}

TEST(PixelLine, CurvesNeverDoubleAStep) {
    for (const double radius : {6.0, 40.0, 150.0}) {
        std::vector<InputSample> arc;
        for (int i = 0; i <= 200; ++i) {
            const double angle = i * 1.5 * std::numbers::pi / 200.0;
            arc.push_back(at({200.3 + radius * std::cos(angle), 199.8 + radius * std::sin(angle)}, 0.7));
        }
        for (const bool pressure : {false, true})
            for (const int stabilizer : {0, 3}) {
                const Pixels line = drawn(arc, pixelPen(1, pressure), stabilizer);
                EXPECT_EQ(doubledIn(line), 0) << radius << ", Stabilizer " << stabilizer << ", size pressure " << pressure;
                EXPECT_EQ(piecesOf(line), 1) << radius;
            }
    }
}

TEST(PixelLine, SquareKeepsItsCorners) {
    const std::vector<QPointF> corners{{100.5, 100.5}, {160.5, 100.5}, {160.5, 160.5}, {100.5, 160.5}, {100.5, 100.5}};
    std::vector<InputSample> square{at(corners.front())};
    for (std::size_t i = 1; i < corners.size(); ++i)
        for (const InputSample& sample : straight(corners[i - 1], corners[i], 12))
            square.push_back(sample);
    const Pixels line = drawn(square, pixelPen(1));
    EXPECT_EQ(line.size(), 240u);
    for (const QPointF& corner : corners)
        EXPECT_TRUE(line.contains({int(corner.x()), int(corner.y())})) << corner.x() << ", " << corner.y();
}

// Wherever the pen lies in a pixel, 8 px sit round the corner of it that's nearest.
TEST(PixelLine, EvenWidthSitsNearestThePen) {
    for (const auto& [y, top] : {std::pair{200.2, 196}, std::pair{200.8, 197}}) {
        const Pixels line = drawn(straight({100.0, y}, {200.0, y}, 10), pixelPen(8));
        for (int row = 190; row < 210; ++row)
            EXPECT_EQ(line.contains({150, row}), row >= top && row < top + 8) << y << ", row " << row;
    }
}

// Every pixel whose middle is within half the size of the path, and no other, whatever the spacing of the tips along it.
TEST(PixelLine, WideLineIsWholeToItsRim) {
    constexpr double kRimPx = 0.03;  // how near the rim a pixel may fall either way
    const QPointF from(120.3, 130.6), to(285.1, 251.9);
    for (const int px : {5, 20, 60, 160}) {
        const Pixels line = drawn(straight(from, to, 6), pixelPen(px, true));
        for (int y = 0; y < kCanvas.height(); ++y)
            for (int x = 0; x < kCanvas.width(); ++x) {
                const double past = distanceToSegment(QPointF(x + 0.5, y + 0.5), from, to) - px / 2.0;
                if (std::abs(past) > kRimPx) {
                    ASSERT_EQ(line.contains({x, y}), past < 0.0) << px << " px at " << x << ", " << y;
                }
            }
    }
}

TEST(PixelLine, NoGapsAtAnyWidth) {
    for (const int px : {1, 2, 3, 8, 19, 60})
        for (const bool pressure : {false, true})
            for (const int stabilizer : {0, 3, 12})
                EXPECT_EQ(piecesOf(drawn(scribble(), pixelPen(px, pressure), stabilizer)), 1)
                    << px << " px, Stabilizer " << stabilizer << ", size pressure " << pressure;
}

// The Stabilizer never makes a dot smaller while the pen stays near where it landed, though the hand drifts a little.
TEST(PixelLine, DriftingDotStaysWhole) {
    const BrushSettings pen = pixelPen(19, true);
    const Pixels still = drawn({at({200.5, 200.5}, 1.0)}, pen);
    EXPECT_EQ(still.size(), 293u);
    for (const int stabilizer : {0, 3, 12})
        for (const double drift : {0.1, 0.6, 1.0, 1.4}) {
            std::vector<InputSample> dot = straight({200.5, 200.5}, {200.5 + drift, 200.5}, 8);
            dot.front().pressure = 0.02;
            const Pixels painted = drawn(dot, pen, stabilizer);
            EXPECT_TRUE(std::ranges::includes(painted, still)) << drift << ", Stabilizer " << stabilizer;
            EXPECT_LE(painted.size(), still.size() + 2 * 19) << drift << ", Stabilizer " << stabilizer;
        }
}

// The light event a pen can land with is where its line starts. The other pens leave it out.
TEST(PixelLine, StartsWhereThePenLands) {
    std::vector<InputSample> samples = straight({100.5, 200.5}, {180.5, 200.5}, 8);
    samples.front().pressure = 0.01;
    for (const bool pressure : {false, true})
        EXPECT_TRUE(drawn(samples, pixelPen(1, pressure)).contains({100, 200})) << "size pressure " << pressure;
}

// The newest pixel is held back until the next one is known: the lift lays it.
TEST(PixelLine, LiftLaysTheLastPixel) {
    for (const bool background : {false, true})
        for (const QPointF& end : {QPointF(160.5, 200.5), QPointF(160.5, 230.5), QPointF(150.5, 260.5)})
            EXPECT_TRUE(drawn(straight({100.5, 200.5}, end, 10), pixelPen(1), 0, background).contains({int(end.x()), int(end.y())}))
                << end.x() << ", " << end.y();
}

TEST(PixelLine, CancelLeavesNothing) {
    for (const bool background : {false, true}) {
        Document doc(kCanvas, Qt::white);
        StrokeController stroke(&doc);
        if (background)
            stroke.paintInBackground({}, {});
        const std::vector<InputSample> samples = scribble();
        ASSERT_TRUE(stroke.begin(samples.front(), Qt::black, pixelPen(3, true)));
        for (std::size_t i = 1; i < samples.size() / 2; ++i)
            stroke.add(samples[i]);
        stroke.cancel();
        EXPECT_TRUE(paintedIn(doc).empty());
        EXPECT_EQ(doc.undoStack()->count(), 0);
    }
}

// Painted one sample at a time, or as many at once as the stroke's own thread takes, and again after an undo.
TEST(PixelLine, SameHoweverTheSamplesCome) {
    for (const int px : {1, 8, 60})
        for (const bool pressure : {false, true})
            for (const int stabilizer : {0, 12}) {
                const Pixels one = drawn(scribble(), pixelPen(px, pressure), stabilizer);
                EXPECT_EQ(drawn(scribble(), pixelPen(px, pressure), stabilizer, true), one) << px << ", Stabilizer " << stabilizer;
            }
    Document doc(kCanvas, Qt::white);
    StrokeController stroke(&doc);
    const std::vector<InputSample> samples = scribble();
    ASSERT_TRUE(stroke.begin(samples.front(), Qt::black, pixelPen(3, true)));
    for (std::size_t i = 1; i < samples.size(); ++i)
        stroke.add(samples[i]);
    stroke.finish();
    const Pixels before = paintedIn(doc);
    ASSERT_TRUE(doc.undo().ok());
    EXPECT_TRUE(paintedIn(doc).empty());
    ASSERT_TRUE(doc.redo().ok());
    EXPECT_EQ(paintedIn(doc), before);
}

}
