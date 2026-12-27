#include "IoTestSupport.h"
#include "core/brush/BrushSettings.h"
#include "core/document/Document.h"
#include "core/document/LayerOps.h"
#include "core/io/DoodleFormat.h"
#include "core/io/PsdFormat.h"
#include "core/paint/SelectionStrokeController.h"
#include "core/paint/StrokeController.h"
#include "core/selection/SelectionOps.h"
#include "core/stroke/RoundTip.h"

#include <QBuffer>

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <string_view>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace doodlebold;

namespace {

const QSize kCanvas(200, 150);
const QColor kInk(200, 30, 30);

InputSample at(double x, double y) {
    InputSample s;
    s.pos = QPointF(x, y);
    return s;
}

// A stroke from (x0, y0) to (x1, y1), a step at a time.
void stroke(Document& doc, ToolType tool, QPointF from, QPointF to) {
    BrushSettings settings = defaultSettings(tool);
    settings.size = 100;
    StrokeController sc(&doc);
    ASSERT_TRUE(sc.begin(at(from.x(), from.y()), kInk, settings).ok());
    constexpr int kSteps = 40;
    for (int i = 1; i <= kSteps; ++i) {
        const QPointF p = from + (to - from) * (double(i) / kSteps);
        sc.add(at(p.x(), p.y()));
    }
    sc.finish();
}

bool hasInk(const TiledImage& image, const QRect& area) {
    for (int y = area.top(); y <= area.bottom(); ++y)
        for (int x = area.left(); x <= area.right(); ++x)
            if (image.pixel(x, y)[3] != 0)
                return true;
    return false;
}

// A stroke across the canvas's middle, then the layer moved left by `shift`: paint stops at the canvas's edge, but a move takes
// a layer's content past it.
void paintAndMoveLeft(Document& doc, LayerId layer, double y, int shift) {
    stroke(doc, ToolType::Pencil, QPointF(20, y), QPointF(180, y));
    ASSERT_TRUE(doc.moveLayerExactly(layer, transform::Turn::None, QPoint(-shift, 0)).ok());
}

// px the layer is moved left by, so the stroke's left part lies well past the canvas's edge
constexpr int kShift = 150;

}

TEST(OffCanvas, StrokeStopsAtEdge) {
    Document doc(kCanvas, Qt::white);
    const LayerId layer = doc.currentLayerId();
    stroke(doc, ToolType::Pencil, QPointF(100, 75), QPointF(-120, 75));
    const TiledImage& pixels = doc.layer(layer)->pixels;
    EXPECT_TRUE(hasInk(pixels, QRect(0, 70, 20, 10))) << "up to the edge";
    EXPECT_FALSE(hasInk(pixels, QRect(-110, 70, 20, 10))) << "past its left edge";
    EXPECT_EQ(pixels.contentBounds(true).left(), 0);

    ASSERT_TRUE(doc.undo().ok());
    EXPECT_TRUE(doc.layer(layer)->pixels.isEmpty()) << "one undo step takes all of it";
    ASSERT_TRUE(doc.redo().ok());
    EXPECT_TRUE(hasInk(doc.layer(layer)->pixels, QRect(0, 70, 20, 10)));
}

// A wide stamp keeps a record of density for each tile it lays in: past the canvas's edge that was most of what its stroke held.
TEST(OffCanvas, AWideStampKeepsNoRecordPastTheEdge) {
    RoundTip tip;
    tip.radius = 500.0;
    tip.hard = true;
    const auto laid = [&tip](StrokeBuffer& buffer, bool within) {
        RoundTipEvaluator evaluator(tip);
        if (within)
            evaluator.stayWithin(QRect(QPoint(0, 0), kCanvas));
        evaluator.begin(at(20, 20), buffer);
        evaluator.add(at(180, 130), buffer);
        evaluator.end(buffer);
    };
    StrokeBuffer everywhere, within;
    laid(everywhere, false);
    laid(within, true);
    ASSERT_FALSE(within.tiles().empty());
    EXPECT_LT(within.tiles().size(), everywhere.tiles().size());
    for (const auto& [coord, tile] : within.tiles()) {
        EXPECT_TRUE(coord.pixelRect().intersects(QRect(QPoint(0, 0), kCanvas))) << coord.x << ", " << coord.y;
        EXPECT_EQ(tile->value, everywhere.tiles().at(coord)->value) << "and what it lays on the canvas is the same";
    }
}

TEST(OffCanvas, EveryToolPaintsPastEdges) {
    for (const ToolType tool : {ToolType::Pencil, ToolType::Eraser, ToolType::Brush, ToolType::WaterColor, ToolType::Marker,
                                ToolType::PixelArtPen, ToolType::Blur, ToolType::Smudge}) {
        Document doc(kCanvas, Qt::white);
        const LayerId layer = doc.currentLayerId();
        ASSERT_TRUE(doc.fillLayer(layer, QColor(20, 90, 200)).ok());
        stroke(doc, ToolType::Pencil, QPointF(100, 75), QPointF(-90, 75));  // paint there for the mixing tools to pick up
        stroke(doc, tool, QPointF(100, 75), QPointF(-90, -80));
        stroke(doc, tool, QPointF(100, 75), QPointF(300, 240));
        stroke(doc, tool, QPointF(150, 30), QPointF(290, -90));
        stroke(doc, tool, QPointF(30, 120), QPointF(-100, 250));
        const QImage shown = doc.projection();
        EXPECT_EQ(shown.size(), kCanvas) << toolTypeName(tool).toStdString();
    }
}

TEST(OffCanvas, OnlyWhatReachesTheCanvasShows) {
    Document doc(kCanvas, Qt::white);
    stroke(doc, ToolType::Pencil, QPointF(-50, 75), QPointF(-120, 75));
    EXPECT_EQ(doc.projection().pixelColor(0, 75), QColor(Qt::white)) << "nothing has reached the canvas";
}

TEST(OffCanvas, MovingTheLayerBringsItBack) {
    Document doc(kCanvas, Qt::white);
    const LayerId layer = doc.currentLayerId();
    paintAndMoveLeft(doc, layer, 75, kShift);
    const QRect bounds = doc.layer(layer)->pixels.contentBounds(true);
    ASSERT_LT(bounds.left(), -100);
    EXPECT_EQ(doc.projection().pixelColor(100, 75), QColor(Qt::white)) << "the stroke went left with the layer";

    ASSERT_TRUE(doc.moveLayerExactly(layer, transform::Turn::None, QPoint(kShift, 0)).ok());
    const TiledImage& moved = doc.layer(layer)->pixels;
    EXPECT_EQ(moved.contentBounds(true), bounds.translated(kShift, 0)) << "all of it moved";
    EXPECT_NE(doc.projection().pixelColor(40, 75), QColor(Qt::white)) << "what was past the edge shows now";
}

TEST(OffCanvas, MergingKeepsWhatIsPastTheCanvas) {
    Document doc(kCanvas, Qt::white);
    const LayerId low = doc.currentLayerId();
    paintAndMoveLeft(doc, low, 40, kShift);
    const LayerId high = doc.addLayer().value();
    paintAndMoveLeft(doc, high, 90, kShift);
    ASSERT_TRUE(doc.mergeDown(high).ok());
    EXPECT_TRUE(hasInk(doc.layer(low)->pixels, QRect(-110, 35, 20, 10)));
    EXPECT_TRUE(hasInk(doc.layer(low)->pixels, QRect(-110, 85, 20, 10)));
}

TEST(OffCanvas, ACopyTakesOnlyTheCanvas) {
    Document doc(kCanvas, Qt::white);
    paintAndMoveLeft(doc, doc.currentLayerId(), 75, kShift);
    const auto copied = doc.copy(doc.currentLayerId());
    ASSERT_TRUE(copied.ok());
    EXPECT_LE(copied.value().image.width(), kCanvas.width());
}

// A picture pasted from another program keeps all its pixels, past the canvas too, so a move brings them into view.
TEST(OffCanvas, PasteKeepsWhatIsPast) {
    Document doc(kCanvas, Qt::white);
    QImage picture(400, 300, QImage::Format_ARGB32);
    picture.fill(Qt::black);
    picture.setPixelColor(0, 0, QColor(0, 255, 0));
    picture.setPixelColor(399, 299, QColor(0, 0, 255));
    const auto pasted = doc.paste(ClipboardImage::centred(picture, kCanvas));
    ASSERT_TRUE(pasted.ok());
    const TiledImage& pixels = doc.layer(pasted.value())->pixels;
    EXPECT_EQ(pixels.contentBounds(true), QRect(-100, -75, 400, 300));
    EXPECT_EQ(pixels.pixel(-100, -75), TiledImage::premultiplied(QColor(0, 255, 0)));
    EXPECT_EQ(pixels.pixel(299, 224), TiledImage::premultiplied(QColor(0, 0, 255)));
    ASSERT_TRUE(doc.moveLayerExactly(pasted.value(), transform::Turn::None, QPoint(100, 75)).ok());
    EXPECT_EQ(doc.layer(pasted.value())->pixels.pixel(0, 0), TiledImage::premultiplied(QColor(0, 255, 0)));
}

TEST(OffCanvas, ASelectionKeepsTheStrokeInsideIt) {
    Document doc(kCanvas, Qt::white);
    const LayerId layer = doc.currentLayerId();
    ASSERT_TRUE(doc.setSelection(selection::marquee(kCanvas, QPoint(0, 0), QPoint(199, 149))).ok());
    stroke(doc, ToolType::Pencil, QPointF(60, 75), QPointF(-120, 75));
    EXPECT_FALSE(hasInk(doc.layer(layer)->pixels, QRect(-110, 70, 20, 10))) << "nothing is selected out there";
    EXPECT_TRUE(hasInk(doc.layer(layer)->pixels, QRect(20, 70, 20, 10)));
}

namespace {

using TilePixels = std::map<std::pair<int, int>, std::vector<Channel>>;

TilePixels pixelsOf(const TiledImage& image) {
    TilePixels out;
    for (const auto& [coord, tile] : image.tiles())
        if (tile)
            out[{coord.x, coord.y}] = std::vector<Channel>(tile->px.begin(), tile->px.end());
    return out;
}

// Only its tiles wholly past the canvas.
TilePixels pastCanvas(TilePixels pixels, QSize canvas) {
    std::erase_if(pixels, [&](const auto& tile) {
        return TileCoord{tile.first.first, tile.first.second}.pixelRect().intersects(QRect(QPoint(), canvas));
    });
    return pixels;
}

}

// From 500 px the Brush and Water Color lay the transparent colour and Preserve Opacity on a grid whose last points lie past the canvas.
// They leave no trace there: a layer with nothing past the edge gets no tile there, and a moved one keeps those it had as they were, also in
// undo, redo and a saved file. Up to the edge the stroke is as strong as further in.
TEST(OffCanvas, WideEdgeStrokeStaysOnIt) {
    constexpr std::array kCanvases{QSize(192, 128), QSize(203, 150)};  // whole tiles, and not
    constexpr int kMoved = 60;  // px a moved layer is moved right and down by, so that it holds pixels past the canvas
    constexpr int kFurtherIn = 12;  // px from the edge, past the widest cell
    constexpr double kLevels = 1.0;  // 8-bit levels
    for (const QSize canvas : kCanvases)
        for (const ToolType tool : {ToolType::Brush, ToolType::WaterColor})
            for (const int size : {7000, 15000, 35000})  // tenths of a px: points two, four and eight px apart
                for (const bool transparent : {true, false})
                    for (const auto& [selected, moved] : {std::pair{false, false}, std::pair{false, true}, std::pair{true, true}}) {
                        SCOPED_TRACE(::testing::Message()
                                     << toolTypeName(tool).toStdString() << ", " << size / 10 << " px, "
                                     << (transparent ? "transparent" : "Preserve Opacity") << (selected ? ", selected" : "")
                                     << (moved ? ", moved" : "") << ", canvas " << canvas.width() << " px wide");
                        Document doc(canvas, Qt::white);
                        const LayerId layer = doc.currentLayerId();
                        ASSERT_TRUE(doc.fillLayer(layer, QColor(20, 90, 200)).ok());
                        if (moved)
                            ASSERT_TRUE(doc.moveLayerExactly(layer, transform::Turn::None, QPoint(kMoved, kMoved)).ok());
                        if (!transparent) {
                            LayerProps props = doc.layer(layer)->props;
                            props.preserveOpacity = true;
                            ASSERT_TRUE(doc.setLayerProps(layer, props).ok());
                        }
                        const QPoint selectedFrom(canvas.width() / 2, canvas.height() / 2), last(canvas.width() - 1, canvas.height() - 1);
                        if (selected)
                            ASSERT_TRUE(doc.setSelection(selection::marquee(canvas, selectedFrom, last)).ok());
                        const TilePixels before = pixelsOf(doc.layer(layer)->pixels);
                        ASSERT_EQ(pastCanvas(before, canvas).empty(), !moved);

                        BrushSettings settings = defaultSettings(tool);
                        settings.size = size;
                        settings.edge = kEdgePresets - 1;
                        StrokeController sc(&doc);
                        const double w = canvas.width(), h = canvas.height();
                        ASSERT_TRUE(sc.begin(at(w * 2.0, h * 0.5), transparent ? QColor(Qt::transparent) : kInk, settings).ok());
                        for (const QPointF p : {QPointF(w * 0.8, h * 0.6), QPointF(w * 0.9, h * 0.9), QPointF(w * 2.0, h * 2.0)})
                            sc.add(at(p.x(), p.y()));
                        sc.finish();

                        const TiledImage& pixels = doc.layer(layer)->pixels;
                        const TilePixels after = pixelsOf(pixels);
                        EXPECT_NE(after, before);
                        EXPECT_EQ(pastCanvas(after, canvas), pastCanvas(before, canvas));
                        const auto apart = [&](QPoint a, QPoint b) {
                            double most = 0.0;
                            for (std::size_t c = 0; c < 4; ++c)
                                most = std::max(most, std::abs(double(pixels.pixel(a.x(), a.y())[c]) - pixels.pixel(b.x(), b.y())[c]));
                            return most * 255.0 / kChannelOne;
                        };
                        const QPoint in = last - QPoint(kFurtherIn, kFurtherIn);
                        EXPECT_LE(apart({last.x(), in.y()}, in), kLevels) << "right edge";
                        EXPECT_LE(apart({in.x(), last.y()}, in), kLevels) << "bottom edge";
                        EXPECT_LE(apart(last, in), kLevels) << "corner";
                        if (selected)
                            for (const QPoint p : {QPoint(last.x(), kMoved + 1), QPoint(kMoved + 1, last.y())})
                                EXPECT_EQ(pixels.pixel(p.x(), p.y())[2], pixels.pixel(kMoved + 1, kMoved + 1)[2]) << "not selected";

                        QBuffer file;
                        file.open(QIODevice::ReadWrite);
                        const DocumentContent content = doc.content();
                        ASSERT_TRUE(DoodleFormat().write(content, file, {}).ok());
                        file.seek(0);
                        const auto loaded = DoodleFormat().read(file);
                        ASSERT_TRUE(loaded.ok()) << qPrintable(loaded.error().describe());
                        EXPECT_EQ(pixelsOf(loaded.value().content.state.layers.root().children.front().pixels), after);

                        ASSERT_TRUE(doc.undo().ok());
                        EXPECT_EQ(pixelsOf(doc.layer(layer)->pixels), before);
                        ASSERT_TRUE(doc.redo().ok());
                        EXPECT_EQ(pixelsOf(doc.layer(layer)->pixels), after);
                    }
}

TEST(OffCanvas, MaskPastEdgeIsHarmless) {
    Document doc(kCanvas, Qt::white);
    const LayerId layer = doc.currentLayerId();
    ASSERT_TRUE(doc.addLayerMask(layer).ok());
    ASSERT_TRUE(doc.maskTarget());
    stroke(doc, ToolType::Pencil, QPointF(60, 75), QPointF(-120, 75));
    const SelectionMask& mask = *doc.layer(layer)->mask;
    EXPECT_EQ(mask.size(), kCanvas);
    EXPECT_TRUE(mask.bounds(false).intersected(QRect(QPoint(0, 0), kCanvas)) == mask.bounds(false)) << "a mask ends at the canvas";
}

TEST(OffCanvas, TheSelectionPenStopsAtTheCanvas) {
    Document doc(kCanvas, Qt::white);
    BrushSettings settings = defaultSettings(ToolType::Pencil);
    settings.size = 100;
    SelectionStrokeController sc(&doc);
    ASSERT_TRUE(sc.begin(at(40, 75), SelectionBrush::Pen, settings).ok());
    for (int i = 1; i <= 40; ++i)
        sc.add(at(40 - i * 4, 75));
    sc.finish();
    ASSERT_TRUE(doc.selection().has_value());
    EXPECT_GE(doc.selection()->bounds(true).left(), 0);
}

TEST(OffCanvas, ADoodleFileAndAPsdKeepIt) {
    Document doc(kCanvas, Qt::white);
    const LayerId layer = doc.currentLayerId();
    paintAndMoveLeft(doc, layer, 75, kShift);
    const QRect bounds = doc.layer(layer)->pixels.contentBounds(true);
    ASSERT_LT(bounds.left(), 0);
    DocumentContent content = doc.content();

    QBuffer doodle;
    doodle.open(QIODevice::ReadWrite);
    ASSERT_TRUE(DoodleFormat().write(content, doodle, {}).ok());
    doodle.seek(0);
    const auto loaded = DoodleFormat().read(doodle);
    ASSERT_TRUE(loaded.ok()) << qPrintable(loaded.error().describe());
    EXPECT_EQ(loaded.value().content.state.layers.root().children.front().pixels.contentBounds(true), bounds);

    QBuffer psd;
    psd.open(QIODevice::ReadWrite);
    ASSERT_TRUE(PsdFormat().write(content, psd, {}).ok());
    psd.seek(0);
    const auto opened = PsdFormat().read(psd);
    ASSERT_TRUE(opened.ok()) << qPrintable(opened.error().describe());
    EXPECT_EQ(opened.value().content.state.layers.root().children.front().pixels.contentBounds(true), bounds);
}

// A layer mask's part past the canvas stays in a .doodle file; a PSD gets the canvas's part, which is what it reads back.
TEST(OffCanvas, PsdGetsMaskOnCanvas) {
    Document doc(kCanvas, Qt::white);
    const LayerId layer = doc.currentLayerId();
    ASSERT_TRUE(doc.fillLayer(layer, kInk).ok());
    ASSERT_TRUE(doc.setSelection(selection::marquee(kCanvas, QPoint(0, 0), QPoint(49, 49))).ok());
    ASSERT_TRUE(doc.addLayerMask(layer).ok());
    ASSERT_TRUE(doc.moveLayerExactly(layer, transform::Turn::None, QPoint(-30, 0)).ok());  // the mask alone, its target
    const SelectionMask mask = *doc.layer(layer)->mask;
    ASSERT_TRUE(mask.holdsOffCanvas());

    QBuffer psd;
    psd.open(QIODevice::ReadWrite);
    ASSERT_TRUE(PsdFormat().write(doc.content(), psd, {}).ok());
    psd.seek(0);
    const auto opened = PsdFormat().read(psd);
    ASSERT_TRUE(opened.ok()) << qPrintable(opened.error().describe());
    const LayerNode& back = opened.value().content.state.layers.root().children.front();
    ASSERT_TRUE(back.mask);
    EXPECT_EQ(*back.mask, mask.onCanvas());
}

namespace {

// A stroke moved past the canvas's left edge with no mask, and what the canvas shows when it is brought back without one.
struct PaintPast {
    Document doc{kCanvas, Qt::white};
    LayerId layer = kNoLayer;
    QImage back;  // the canvas with the stroke brought back, no mask

    PaintPast() {
        layer = doc.currentLayerId();
        paintAndMoveLeft(doc, layer, 75, kShift);
        EXPECT_TRUE(doc.moveLayerExactly(layer, transform::Turn::None, QPoint(kShift, 0)).ok());
        back = doc.projection();
        EXPECT_TRUE(doc.undo());
    }
    void bringBack() { EXPECT_TRUE(doc.moveLayerExactly(layer, transform::Turn::None, QPoint(kShift, 0)).ok()); }
};

constexpr QPoint kOnceOffCanvas(40, 75);  // on the stroke, which lay past the canvas before it was brought back

}

// New Layer Mask shows all the layer's paint, past the canvas too; made from a selection, which ends at the canvas, it hides there.
TEST(OffCanvas, NewMaskShowsPaintPast) {
    PaintPast all;
    ASSERT_TRUE(all.doc.addLayerMask(all.layer).ok());
    all.doc.setMaskTarget(false);
    all.bringBack();
    EXPECT_EQ(all.doc.projection(), all.back) << "the paint past the canvas shows when brought back";

    PaintPast selected;
    ASSERT_TRUE(selected.doc.setSelection(selection::all(kCanvas)).ok());
    ASSERT_TRUE(selected.doc.addLayerMask(selected.layer).ok());
    selected.doc.setMaskTarget(false);
    selected.bringBack();
    EXPECT_EQ(selected.doc.projection().pixelColor(kOnceOffCanvas), QColor(Qt::white)) << "past the selection it hides";
}

// A pasted mask shows the layer's paint past the canvas, unless it brings values of its own there.
TEST(OffCanvas, PastedMaskShowsPaintPast) {
    PaintPast p;
    const SelectionMask onCanvasOnly = [] {
        SelectionMask m = selection::all(kCanvas);
        m.keepOffCanvas();
        return m;
    }();
    ASSERT_TRUE(p.doc.pasteLayerMask(p.layer, onCanvasOnly).ok());
    p.doc.setMaskTarget(false);
    p.bringBack();
    EXPECT_EQ(p.doc.projection(), p.back);

    PaintPast own;
    SelectionMask hidesPast = onCanvasOnly;
    hidesPast.fillRect(QRect(-1000, 0, 1, 1), SelectionMask::kOne);  // a value of its own past the canvas, far from the paint
    hidesPast.squeeze();
    ASSERT_TRUE(hidesPast.holdsOffCanvas());
    ASSERT_TRUE(own.doc.pasteLayerMask(own.layer, hidesPast).ok());
    own.doc.setMaskTarget(false);
    own.bringBack();
    EXPECT_EQ(own.doc.projection().pixelColor(kOnceOffCanvas), QColor(Qt::white)) << "the pasted mask's own values say hidden";
}

// A file from before masks kept their part past the canvas: each mask shows its layer's paint there, as it showed then.
TEST(OffCanvas, OlderFileMaskShowsPaintPast) {
    const doodlebold::testing::EarlierTileCodecs earlier;  // an earlier version's files
    PaintPast p;
    ASSERT_TRUE(p.doc.addLayerMask(p.layer).ok());
    ASSERT_TRUE(p.doc.clearLayer(p.layer).ok());  // the mask forgets what it showed past the canvas
    ASSERT_TRUE(p.doc.fillLayer(p.layer, Qt::white).ok());  // and shows all the canvas: as an earlier build wrote it
    ASSERT_FALSE(p.doc.layer(p.layer)->mask->holdsOffCanvas());

    QBuffer file;
    file.open(QIODevice::ReadWrite);
    ASSERT_TRUE(DoodleFormat().write(p.doc.content(), file, {}).ok());
    QByteArray bytes = file.data();
    EXPECT_EQ(quint8(bytes[8]), DoodleFormat::kOffCanvasMaskVersion) << "the layer paints past the canvas";
    bytes[8] = static_cast<char>(DoodleFormat::kVersion);  // the same canvas as an earlier build wrote it
    QBuffer older(&bytes);
    older.open(QIODevice::ReadOnly);
    auto loaded = DoodleFormat().read(older);
    ASSERT_TRUE(loaded.ok()) << qPrintable(loaded.error().describe());
    Document opened(std::move(loaded.value().content));
    ASSERT_TRUE(opened.moveLayerExactly(p.layer, transform::Turn::None, QPoint(kShift, 0)).ok());
    EXPECT_EQ(opened.projection(), p.back) << "as an earlier build showed it";

    file.seek(0);
    auto asWritten = DoodleFormat().read(file);
    ASSERT_TRUE(asWritten.ok());
    Document kept(std::move(asWritten.value().content));
    ASSERT_TRUE(kept.moveLayerExactly(p.layer, transform::Turn::None, QPoint(kShift, 0)).ok());
    EXPECT_EQ(kept.projection().pixelColor(kOnceOffCanvas), QColor(Qt::white)) << "in this version the mask hides past the canvas";
}

namespace {

const QRect kTallBlob(20, 10, 40, 130);  // on the canvas, from near its top to near its bottom
constexpr int kPastLeft = -1;            // the tile column just past the canvas's left edge
constexpr int kPatchRow = 1;             // a short patch there, a tile high, beside the blob's middle

// A layer painting a tall blob on the canvas and a short patch past its left edge.
LayerId blobAndPatch(Document& doc) {
    const LayerId id = doc.currentLayerId();
    TiledImage* pixels = doc.paintTarget(id).value();
    pixels->fill(kTallBlob, kInk);
    std::ranges::fill(pixels->writableTile(kPastLeft, kPatchRow)->px, kChannelOne);
    doc.notifyPixelsChanged(id, kTallBlob | TiledImage::tileRect(kPastLeft, kPatchRow));
    return id;
}

// The canvas saved as an earlier build would have written it (version 10, no mask past the canvas), and opened.
std::unique_ptr<Document> asOlderFile(const Document& doc) {
    QBuffer file;
    file.open(QIODevice::ReadWrite);
    EXPECT_TRUE(DoodleFormat().write(doc.content(), file, {}).ok());
    QByteArray bytes = file.data();
    bytes[8] = static_cast<char>(DoodleFormat::kVersion);
    QBuffer older(&bytes);
    older.open(QIODevice::ReadOnly);
    auto loaded = DoodleFormat().read(older);
    EXPECT_TRUE(loaded.ok());
    return std::make_unique<Document>(std::move(loaded.value().content));
}

}

// However a mask comes into being, it shows past the canvas over all the layer's painted box: moved with the layer, the box's
// strips above and below the patch past the edge come onto the canvas shown, as the mask beside them on the canvas is.
TEST(OffCanvas, PaintedBoxShowsPastCanvas) {
    const doodlebold::testing::EarlierTileCodecs earlier;  // an earlier version's files
    for (const char* origin : {"New Layer Mask", "Paste Layer Mask", "an older file"}) {
        SCOPED_TRACE(origin);
        auto doc = std::make_unique<Document>(kCanvas, Qt::white);
        const LayerId id = blobAndPatch(*doc);
        if (origin == std::string_view("Paste Layer Mask")) {
            SelectionMask shown = selection::all(kCanvas);
            shown.keepOffCanvas();
            ASSERT_TRUE(doc->pasteLayerMask(id, shown).ok());
        } else {
            ASSERT_TRUE(doc->addLayerMask(id).ok());
        }
        if (origin == std::string_view("an older file")) {
            ASSERT_TRUE(doc->clearLayer(id).ok());  // nothing past the canvas
            ASSERT_TRUE(doc->fillLayer(id, Qt::white).ok());
            doc = asOlderFile(*doc);
        }
        doc->setMaskTarget(false);
        ASSERT_TRUE(doc->moveLayerExactly(id, transform::Turn::None, QPoint(Tile::kSize, 0)).ok());
        const SelectionMask& mask = *doc->layer(id)->mask;
        EXPECT_EQ(mask.at(10, kTallBlob.top() + 5), SelectionMask::kOne) << "above the patch";
        EXPECT_EQ(mask.at(10, Tile::kSize + 5), SelectionMask::kOne) << "the patch";
        EXPECT_EQ(mask.onCanvas(), selection::all(kCanvas)) << "the whole canvas shows";
    }
}

// Paint added on the canvas after a mask was made widens the layer's box; past the canvas the mask never reached that far, so the
// part of the box there comes onto the canvas hidden. (Before masks kept their part past the canvas, the mask there stayed shown.)
TEST(OffCanvas, PaintAddedLaterMovesHiddenIn) {
    Document doc(kCanvas, Qt::white);
    const LayerId id = doc.currentLayerId();
    TiledImage* pixels = doc.paintTarget(id).value();
    std::ranges::fill(pixels->writableTile(kPastLeft, kPatchRow)->px, kChannelOne);
    doc.notifyPixelsChanged(id, TiledImage::tileRect(kPastLeft, kPatchRow));
    ASSERT_TRUE(doc.addLayerMask(id).ok());
    doc.setMaskTarget(false);
    const QRect later(100, 0, 10, 10);  // above the patch's rows
    doc.paintTarget(id).value()->fill(later, kInk);
    doc.notifyPixelsChanged(id, later);
    ASSERT_TRUE(doc.moveLayerExactly(id, transform::Turn::None, QPoint(Tile::kSize, 0)).ok());
    EXPECT_EQ(doc.layer(id)->mask->at(10, 5), 0) << "the strip past the canvas the mask never covered";
    EXPECT_EQ(doc.layer(id)->mask->at(10, Tile::kSize + 5), SelectionMask::kOne) << "the patch it did";
}
