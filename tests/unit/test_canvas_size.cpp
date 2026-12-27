#include "core/document/Document.h"
#include "core/document/LayerOps.h"
#include "core/io/DoodleFormat.h"
#include "core/io/FileLimits.h"
#include "core/io/ImageConvert.h"
#include "core/selection/SelectionOps.h"

#include <QFile>
#include <QTemporaryDir>

#include <gtest/gtest.h>

using namespace doodlebold;
using transform::ScaleFilter;

namespace {

void must(const EditResult<>& r) {
    ASSERT_TRUE(r.ok()) << qPrintable(describe(r.error()));
}

// Paints `color` over `area` of the current layer and records it as one undo step, as a brush stroke would.
void paint(Document& doc, const QRect& area, const QColor& color) {
    const LayerId id = doc.currentLayerId();
    auto target = doc.paintTarget(id);
    ASSERT_TRUE(target);
    TiledImage* image = target.value();
    TileMap before;
    const QRect tiles = image->tileRange(area);
    for (int ty = tiles.top(); ty <= tiles.bottom(); ++ty)
        for (int tx = tiles.left(); tx <= tiles.right(); ++tx)
            before[TileCoord{tx, ty}] = image->tileShared(tx, ty);
    image->fill(area, color);
    doc.notifyPixelsChanged(id, area);
    doc.commitPixelEdit(id, before, QStringLiteral("Paint"));
}

std::array<Channel, 4> at(const Document& doc, int x, int y) {
    return doc.currentLayer()->pixels.pixel(x, y);
}

const std::array<Channel, 4> kRed = TiledImage::premultiplied(Qt::red);
const std::array<Channel, 4> kBlue = TiledImage::premultiplied(Qt::blue);
const std::array<Channel, 4> kNone{};

}

TEST(CanvasSize, EachAnchorKeepsItsSideOrCorner) {
    const QSize from(10, 10), to(15, 20);
    EXPECT_EQ(layer_ops::canvasOffset(from, to, Qt::AlignLeft | Qt::AlignTop), QPoint(0, 0));
    EXPECT_EQ(layer_ops::canvasOffset(from, to, Qt::AlignHCenter | Qt::AlignTop), QPoint(2, 0)) << "an odd difference leans left";
    EXPECT_EQ(layer_ops::canvasOffset(from, to, Qt::AlignRight | Qt::AlignTop), QPoint(5, 0));
    EXPECT_EQ(layer_ops::canvasOffset(from, to, Qt::AlignLeft | Qt::AlignVCenter), QPoint(0, 5));
    EXPECT_EQ(layer_ops::canvasOffset(from, to, Qt::AlignCenter), QPoint(2, 5));
    EXPECT_EQ(layer_ops::canvasOffset(from, to, Qt::AlignRight | Qt::AlignBottom), QPoint(5, 10));
    EXPECT_EQ(layer_ops::canvasOffset(to, from, Qt::AlignCenter), QPoint(-3, -5)) << "shrinking, centred: half a pixel up and left";
    EXPECT_EQ(layer_ops::canvasOffset(to, from, Qt::AlignRight | Qt::AlignBottom), QPoint(-5, -10));
}

TEST(CanvasSize, GrowingKeepsTheAnchor) {
    Document doc(QSize(200, 150), Qt::white);
    must(doc.fillLayer(doc.currentLayerId(), Qt::red));
    QSize resized;
    QObject::connect(&doc, &Document::canvasResized, [&](const QSize& s) { resized = s; });
    must(doc.resizeCanvas(QSize(300, 200), Qt::AlignRight | Qt::AlignBottom));
    EXPECT_EQ(doc.size(), QSize(300, 200));
    EXPECT_EQ(resized, QSize(300, 200));
    EXPECT_EQ(at(doc, 100, 50), kRed);
    EXPECT_EQ(at(doc, 299, 199), kRed);
    EXPECT_EQ(at(doc, 99, 50), kNone) << "the room added is empty on the layer";
    EXPECT_EQ(at(doc, 100, 49), kNone);
    EXPECT_EQ(doc.currentLayer()->pixels.contentBounds(true), QRect(100, 50, 200, 150));
    EXPECT_EQ(doc.projection().pixel(0, 0), QColor(Qt::white).rgba()) << "where the background shows";
}

TEST(CanvasSize, ShrinkingCutsEdges) {
    Document doc(QSize(200, 150), Qt::white);
    paint(doc, QRect(5, 5, 1, 1), Qt::red);
    paint(doc, QRect(150, 100, 1, 1), Qt::blue);
    must(doc.resizeCanvas(QSize(100, 100), Qt::AlignLeft | Qt::AlignTop));
    EXPECT_EQ(at(doc, 5, 5), kRed);
    EXPECT_EQ(doc.currentLayer()->pixels.contentBounds(true), QRect(5, 5, 1, 1));
    // Grown back as a new edit (not undone), the cut part doesn't come back: it isn't kept past the edge.
    must(doc.resizeCanvas(QSize(200, 150), Qt::AlignLeft | Qt::AlignTop));
    EXPECT_EQ(at(doc, 150, 100), kNone);
}

TEST(CanvasSize, SelectionFollowsAnchor) {
    Document doc(QSize(200, 150), Qt::white);
    must(doc.setSelection(selection::rectangle(doc.size(), QRectF(10, 10, 20, 20), false)));
    must(doc.resizeCanvas(QSize(300, 250), Qt::AlignCenter));
    ASSERT_TRUE(doc.selection());
    EXPECT_EQ(doc.selection()->bounds(true), QRect(60, 60, 20, 20));
    must(doc.resizeCanvas(QSize(100, 100), Qt::AlignRight | Qt::AlignBottom));
    EXPECT_FALSE(doc.selection()) << "nothing selected is left";
}

TEST(CanvasSize, ALayerMaskShowsTheRoomAdded) {
    Document doc(QSize(64, 64), Qt::white);
    const LayerId id = doc.currentLayerId();
    must(doc.addLayerMask(id));
    must(doc.setSelection(selection::rectangle(doc.size(), QRectF(0, 0, 10, 10), false)));
    must(doc.fillLayer(id, Qt::black));  // the mask is the target: black hides the corner
    must(doc.deselect());
    ASSERT_EQ(doc.layer(id)->mask->at(5, 5), 0);
    must(doc.resizeCanvas(QSize(100, 80), Qt::AlignRight | Qt::AlignBottom));
    const SelectionMask& mask = *doc.layer(id)->mask;
    EXPECT_EQ(mask.at(36 + 5, 16 + 5), 0) << "the hidden corner moved along";
    EXPECT_EQ(mask.at(36 + 20, 16 + 20), SelectionMask::kOne);
    EXPECT_EQ(mask.at(0, 0), SelectionMask::kOne) << "the room added shows, as a new mask does";
}

TEST(CanvasSize, RefusesLimitsAndNoChange) {
    Document doc(QSize(64, 64), Qt::white);
    const int steps = doc.undoStack()->count();
    EXPECT_EQ(doc.resizeCanvas(QSize(0, 64), Qt::AlignCenter).error(), EditError::CanvasSizeOutOfRange);
    EXPECT_EQ(doc.resizeCanvas(QSize(kMaxCanvasSide + 1, 64), Qt::AlignCenter).error(), EditError::CanvasSizeOutOfRange);
    EXPECT_EQ(doc.resizeCanvas(QSize(64, 64), Qt::AlignCenter).error(), EditError::NoChange);
    EXPECT_EQ(doc.scaleImage(QSize(64, kMaxCanvasSide + 1), ScaleFilter::Nearest).error(), EditError::CanvasSizeOutOfRange);
    EXPECT_EQ(doc.scaleImage(QSize(64, 64), ScaleFilter::Bicubic).error(), EditError::NoChange);
    EXPECT_EQ(doc.undoStack()->count(), steps);
    EXPECT_EQ(doc.size(), QSize(64, 64));
}

TEST(CanvasSize, ChangesEveryFrameAsOneUndoStep) {
    Document doc(QSize(64, 32), Qt::white);
    paint(doc, QRect(0, 0, 8, 8), Qt::red);
    must(doc.setSelection(selection::rectangle(doc.size(), QRectF(0, 0, 8, 8), false)));
    ASSERT_TRUE(doc.duplicateFrames({0}));
    const QImage frame = doc.framePicture(1);
    const int steps = doc.undoStack()->count();
    must(doc.resizeCanvas(QSize(80, 48), Qt::AlignRight | Qt::AlignBottom));
    EXPECT_EQ(doc.undoStack()->count(), steps + 1);
    EXPECT_EQ(doc.framePicture(1).size(), QSize(80, 48));
    EXPECT_EQ(doc.framePicture(1).pixel(16 + 4, 16 + 4), QColor(Qt::red).rgba()) << "the other frame moved too";
    EXPECT_EQ(doc.framePicture(1).pixel(4, 4), QColor(Qt::white).rgba());
    EXPECT_EQ(doc.selection()->bounds(true), QRect(16, 16, 8, 8));
    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(doc.size(), QSize(64, 32));
    EXPECT_EQ(doc.framePicture(1), frame);
    EXPECT_EQ(doc.selection()->bounds(true), QRect(0, 0, 8, 8));
    ASSERT_TRUE(doc.redo());
    EXPECT_EQ(doc.size(), QSize(80, 48));
    EXPECT_EQ(doc.framePicture(1).pixel(16 + 4, 16 + 4), QColor(Qt::red).rgba());
}

TEST(ImageSize, NearestKeepsEveryValueWhole) {
    Document doc(QSize(4, 2), Qt::white);
    paint(doc, QRect(0, 0, 1, 1), Qt::red);
    paint(doc, QRect(3, 1, 1, 1), Qt::blue);
    must(doc.scaleImage(QSize(8, 4), ScaleFilter::Nearest));
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 2; ++x) {
            EXPECT_EQ(at(doc, x, y), kRed);
            EXPECT_EQ(at(doc, 6 + x, 2 + y), kBlue);
        }
    EXPECT_EQ(at(doc, 2, 0), kNone);
    EXPECT_EQ(doc.currentLayer()->pixels.contentBounds(true), QRect(0, 0, 8, 4));
    must(doc.scaleImage(QSize(4, 2), ScaleFilter::Nearest));
    EXPECT_EQ(at(doc, 0, 0), kRed) << "halved again: the pixel under each one's centre";
    EXPECT_EQ(at(doc, 3, 1), kBlue);
    EXPECT_EQ(at(doc, 1, 0), kNone);
}

TEST(ImageSize, SmoothKeepsFlatEdges) {
    for (const ScaleFilter filter : {ScaleFilter::Bilinear, ScaleFilter::Bicubic}) {
        Document doc(QSize(200, 150), Qt::white);
        must(doc.fillLayer(doc.currentLayerId(), Qt::red));
        must(doc.scaleImage(QSize(333, 97), filter));
        const TiledImage& pixels = doc.currentLayer()->pixels;
        for (const QPoint p : {QPoint(0, 0), QPoint(332, 96), QPoint(166, 48), QPoint(0, 96)})
            EXPECT_EQ(pixels.pixel(p.x(), p.y()), kRed) << p.x() << ", " << p.y();
        EXPECT_EQ(pixels.contentBounds(true), QRect(0, 0, 333, 97)) << "nothing past the edge";
    }
}

TEST(ImageSize, UndoBringsBackTheResolution) {
    Document doc(QSize(40, 20), CanvasBackground{}, 72.0);
    paint(doc, QRect(0, 0, 4, 4), Qt::red);
    const int steps = doc.undoStack()->count();
    must(doc.scaleImage(QSize(80, 40), ScaleFilter::Nearest, 350.0));
    EXPECT_EQ(doc.undoStack()->count(), steps + 1) << "one step for both";
    EXPECT_EQ(doc.size(), QSize(80, 40));
    EXPECT_EQ(doc.resolution(), 350.0);
    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(doc.size(), QSize(40, 20));
    EXPECT_EQ(doc.resolution(), 72.0);
    EXPECT_EQ(at(doc, 3, 3), kRed);
    ASSERT_TRUE(doc.redo());
    EXPECT_EQ(doc.size(), QSize(80, 40));
    EXPECT_EQ(doc.resolution(), 350.0);
    must(doc.scaleImage(QSize(40, 20), ScaleFilter::Nearest));
    EXPECT_EQ(doc.resolution(), 350.0) << "kept unless a new one is asked for";
}

// Without resampling only the resolution changes: every tile of every layer and mask, and every frame, is the one there was.
TEST(ImageSize, ResolutionAloneTouchesNoTile) {
    Document doc(QSize(200, 150), CanvasBackground{}, 72.0);
    paint(doc, QRect(10, 10, 150, 100), Qt::red);
    must(doc.addLayerMask(doc.currentLayerId()));
    must(doc.setSelection(selection::rectangle(doc.size(), QRectF(10, 10, 100, 50), false)));
    ASSERT_TRUE(doc.duplicateFrames({0}));
    ASSERT_EQ(doc.animation().currentFrame(), 1) << "the second frame is current";
    must(doc.setBackground(CanvasBackground{BackgroundMode::Black}));  // so the frames are sealed: a second edit makes no new handles
    const LayerId id = doc.currentLayerId();
    const TileMap tiles = doc.layer(id)->pixels.tiles();
    ASSERT_FALSE(tiles.empty());
    const auto maskTiles = doc.layer(id)->mask->tiles();
    const auto framesOf = [&doc] {
        std::vector<FrameHandle> frames;
        for (const AnimationTrack& t : doc.animation().tracks)
            for (const AnimationFrame& f : t.frames)
                frames.push_back(f.layers);
        return frames;
    };
    const std::vector<FrameHandle> frames = framesOf();
    doc.undoStack()->setClean();
    int drawn = 0, resized = 0, told = 0;
    QObject::connect(&doc, &Document::imageChanged, [&] { ++drawn; });
    QObject::connect(&doc, &Document::canvasResized, [&] { ++resized; });
    QObject::connect(&doc, &Document::resolutionChanged, [&] { ++told; });
    const int steps = doc.undoStack()->count();
    const auto unchanged = [&](const char* when) {
        EXPECT_EQ(doc.size(), QSize(200, 150)) << when;
        EXPECT_EQ(doc.layer(id)->pixels.tiles(), tiles) << when;
        EXPECT_EQ(doc.layer(id)->mask->tiles(), maskTiles) << when;
        EXPECT_EQ(framesOf(), frames) << when;
    };

    must(doc.scaleImage(doc.size(), ScaleFilter::Bicubic, 300.0));
    EXPECT_EQ(doc.resolution(), 300.0);
    EXPECT_EQ(doc.undoStack()->count(), steps + 1);
    EXPECT_TRUE(doc.isModified());
    unchanged("changed");
    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(doc.resolution(), 72.0);
    EXPECT_FALSE(doc.isModified()) << "back to what was saved";
    unchanged("undone");
    EXPECT_EQ(told, 2);
    EXPECT_EQ(drawn, 0) << "nothing to draw again";
    EXPECT_EQ(resized, 0);
    EXPECT_EQ(doc.scaleImage(doc.size(), ScaleFilter::Bicubic, 72.0).error(), EditError::NoChange);
}

TEST(ImageSize, ResolutionStaysWithinAFiles) {
    Document doc(QSize(8, 8), Qt::white);
    must(doc.scaleImage(doc.size(), ScaleFilter::Nearest, 1e9));
    EXPECT_EQ(doc.resolution(), file_limits::kMostResolution);
    must(doc.scaleImage(doc.size(), ScaleFilter::Nearest, 0.01));
    EXPECT_EQ(doc.resolution(), file_limits::kLeastResolution);
}

// A .doodle and a picture file get the new resolution, and the old one again after its undo. The .doodle is saved as File › Save
// does it, which reads the file back and keeps the old one unless all of it is what was meant.
TEST(ImageSize, FilesFollowTheResolution) {
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("canvas.doodle"));
    Document doc(QSize(20, 10), CanvasBackground{}, 72.0);
    const auto saved = [&] {
        const auto written = DoodleFormat::saveKeepingFrames(doc.content(), path);
        EXPECT_TRUE(written.ok()) << qPrintable(written.ok() ? QString() : written.error().describe());
        QFile file(path);
        EXPECT_TRUE(file.open(QIODevice::ReadOnly));
        const FileResult<LoadedDocument> back = DoodleFormat().read(file);
        return back.ok() ? Document(back.value().content).resolution() : 0.0;
    };
    must(doc.scaleImage(doc.size(), ScaleFilter::Nearest, 350.25));
    EXPECT_EQ(saved(), 350.25) << "as typed";
    EXPECT_EQ(io::flattenedPicture(doc.content(), false).dotsPerMeterX(), io::dotsPerMeter(350.25));
    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(saved(), 72.0) << "over the file saved before";
    EXPECT_EQ(io::flattenedPicture(doc.content(), false).dotsPerMeterX(), io::dotsPerMeter(72.0));
}

TEST(ImageSize, BicubicKeepsColoursWithinTheirAlpha) {
    Document doc(QSize(16, 16), Qt::white);
    for (int i = 0; i < 16; i += 2)
        paint(doc, QRect(i, 0, 1, 16), Qt::red);  // opaque red beside transparent: the kernel's lobes overshoot here
    must(doc.scaleImage(QSize(53, 41), ScaleFilter::Bicubic));
    const TiledImage& pixels = doc.currentLayer()->pixels;
    for (int y = 0; y < 41; ++y)
        for (int x = 0; x < 53; ++x) {
            const auto p = pixels.pixel(x, y);
            ASSERT_LE(p[0], p[3]) << x << ", " << y;
            ASSERT_LE(p[1], p[3]);
            ASSERT_LE(p[2], p[3]);
        }
}

TEST(ImageSize, ShrinkingSmoothlyCountsEveryPixel) {
    Document doc(QSize(64, 64), Qt::white);
    paint(doc, QRect(37, 21, 1, 1), Qt::red);  // one dot, between the pixels nearest would pick
    must(doc.scaleImage(QSize(8, 8), ScaleFilter::Nearest));
    EXPECT_TRUE(doc.currentLayer()->pixels.contentBounds(true).isEmpty()) << "nearest skips it";
    ASSERT_TRUE(doc.undo());
    must(doc.scaleImage(QSize(8, 8), ScaleFilter::Bilinear));
    EXPECT_GT(doc.currentLayer()->pixels.pixel(4, 2)[3], 0) << "a smooth filter keeps some of it";
}

TEST(ImageSize, ScalesAllInOneStep) {
    Document doc(QSize(40, 20), Qt::white);
    const LayerId id = doc.currentLayerId();
    paint(doc, QRect(0, 0, 4, 4), Qt::red);
    must(doc.addLayerMask(id));
    must(doc.setSelection(selection::rectangle(doc.size(), QRectF(10, 10, 10, 5), false)));
    ASSERT_TRUE(doc.duplicateFrames({0}));
    const int steps = doc.undoStack()->count();
    must(doc.scaleImage(QSize(80, 60), ScaleFilter::Nearest));
    EXPECT_EQ(doc.undoStack()->count(), steps + 1);
    ASSERT_TRUE(doc.selection());
    EXPECT_EQ(doc.selection()->bounds(true), QRect(20, 30, 20, 15));
    ASSERT_TRUE(doc.currentLayer()->mask) << "the duplicated frame's layer, current now, has the mask too";
    EXPECT_EQ(doc.currentLayer()->mask->size(), QSize(80, 60));
    EXPECT_EQ(doc.currentLayer()->mask->bounds(true), QRect(0, 0, 80, 60));
    EXPECT_EQ(doc.framePicture(1).size(), QSize(80, 60));
    EXPECT_EQ(doc.framePicture(1).pixel(7, 11), QColor(Qt::red).rgba()) << "the other frame scaled too";
    EXPECT_EQ(doc.framePicture(1).pixel(8, 12), QColor(Qt::white).rgba());
    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(doc.size(), QSize(40, 20));
    EXPECT_EQ(doc.selection()->bounds(true), QRect(10, 10, 10, 5));
    ASSERT_TRUE(doc.redo());
    EXPECT_EQ(doc.size(), QSize(80, 60));
}

TEST(ImageSize, TextScalesByMeanFactor) {
    DocumentState s;
    s.layers = LayerStack(QSize(100, 100));
    LayerNode text = s.layers.makeRaster(QStringLiteral("Text"));
    text.props.kind = LayerKind::Text;
    text.pixels = TiledImage(QSize(100, 100));
    text.text = TextContent{};
    text.text->origin = QPointF(10, 20);
    TextStyle style;
    style.sizePx = 20.0;
    text.text->insert(0, QStringLiteral("A"), style);
    s.layers.insert(std::move(text), kNoLayer, -1);
    must(layer_ops::scaleCanvas(s, QSize(400, 100), ScaleFilter::Bilinear));
    const TextContent& scaled = *s.layers.root().children.front().text;
    EXPECT_EQ(scaled.origin, QPointF(40, 20));
    EXPECT_DOUBLE_EQ(scaled.runs.front().style.sizePx, 40.0) << "√(4 × 1) = 2";
    EXPECT_EQ(scaled.plainText(), QStringLiteral("A"));
}

TEST(ImageSize, VisitsOnlyTheTilesItsContentLandsOn) {
    Document doc(QSize(4000, 4000), Qt::white);
    paint(doc, QRect(10, 10, 2, 2), Qt::red);
    must(doc.scaleImage(QSize(8000, 8000), ScaleFilter::Bicubic));
    EXPECT_LE(doc.currentLayer()->pixels.tileCount(), 4u) << "a dot in a corner stays a few tiles";
    EXPECT_GT(at(doc, 22, 22)[3], 0);
}
