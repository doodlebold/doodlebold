#include "IoTestSupport.h"
#include "core/document/Document.h"
#include "core/document/LayerOps.h"
#include "core/document/TransformSession.h"
#include "core/io/DoodleFormat.h"
#include "core/paint/StrokeController.h"
#include "core/selection/SelectionOps.h"

#include <QBuffer>

#include <gtest/gtest.h>

using namespace doodlebold;

namespace {

// A mouse, so the two-event strokes here are at full pressure from end to end.
InputSample at(double x, double y) {
    InputSample s;
    s.pos = QPointF(x, y);
    s.kind = PointerKind::Mouse;
    return s;
}

constexpr int kHalfLevel = SelectionMask::kOne / 255 / 2;

void stroke(Document& doc, ToolType tool, const QColor& colour, double y = 40) {
    StrokeController sc(&doc);
    BrushSettings st = defaultSettings(tool);
    st.size = 200;
    ASSERT_TRUE(sc.begin(at(10, y), colour, st));
    sc.add(at(110, y));
    sc.finish();
}

std::unique_ptr<Document> maskedDocument() {
    auto doc = std::make_unique<Document>(QSize(120, 80), Qt::white);
    const LayerId id = doc->currentLayerId();
    EXPECT_TRUE(doc->fillLayer(id, Qt::black));
    EXPECT_TRUE(doc->addLayerMask(id));
    return doc;
}

}

TEST(LayerMasks, MaskValueIsTheColoursLuma) {
    EXPECT_EQ(layer_ops::maskValueOf(QColor(0, 0, 0)), 0);
    EXPECT_EQ(layer_ops::maskValueOf(QColor(255, 0, 0)), 76);
    EXPECT_EQ(layer_ops::maskValueOf(QColor(0, 255, 0)), 150);
    EXPECT_EQ(layer_ops::maskValueOf(QColor(0, 0, 255)), 29);
    EXPECT_EQ(layer_ops::maskValueOf(QColor(128, 128, 128)), 128);
    EXPECT_EQ(layer_ops::maskValueOf(QColor(255, 255, 0)), 226);
    EXPECT_EQ(layer_ops::maskValueOf(QColor(40, 120, 200)), 105);
}

TEST(LayerMasks, NewMaskShowsAll) {
    auto doc = maskedDocument();
    const LayerNode* layer = doc->currentLayer();
    ASSERT_TRUE(layer->mask);
    EXPECT_EQ(layer->mask->at(60, 40), SelectionMask::kOne);
    EXPECT_TRUE(layer->props.maskEnabled);
    EXPECT_TRUE(layer->props.maskLinked);
    EXPECT_TRUE(doc->maskTarget());
    EXPECT_EQ(doc->projection().pixel(60, 40), 0xff000000u) << "a white mask changes nothing";
    const auto again = doc->addLayerMask(doc->currentLayerId());
    ASSERT_FALSE(again);
    EXPECT_EQ(again.error(), EditError::HasLayerMask);
    ASSERT_TRUE(doc->undo());
    EXPECT_FALSE(doc->currentLayer()->mask);
    EXPECT_FALSE(doc->maskTarget()) << "a layer without a mask is its own target";
}

TEST(LayerMasks, PaintingTheMaskHidesAndUndoRestores) {
    auto doc = maskedDocument();
    const TiledImage pixels = doc->currentLayer()->pixels;
    stroke(*doc, ToolType::Pencil, Qt::black);
    const LayerNode* layer = doc->currentLayer();
    EXPECT_LE(layer->mask->at(60, 40), kHalfLevel) << "black paint hides";
    EXPECT_EQ(layer->mask->at(60, 75), SelectionMask::kOne) << "away from the stroke";
    EXPECT_EQ(layer->pixels.tiles(), pixels.tiles()) << "the layer's pixels are not touched";
    EXPECT_EQ(doc->projection().pixel(60, 40), 0xffffffffu) << "the paper shows through";
    ASSERT_TRUE(doc->undo());
    EXPECT_EQ(doc->currentLayer()->mask->at(60, 40), SelectionMask::kOne);
    EXPECT_TRUE(doc->maskTarget()) << "undo keeps the mask as the target";
    ASSERT_TRUE(doc->redo());
    EXPECT_LE(doc->currentLayer()->mask->at(60, 40), kHalfLevel);
}

TEST(LayerMasks, ColourPaintsLuma) {
    auto doc = maskedDocument();
    stroke(*doc, ToolType::Pencil, QColor(255, 0, 0), 20);
    stroke(*doc, ToolType::Eraser, Qt::black, 60);
    const SelectionMask& mask = *doc->currentLayer()->mask;
    EXPECT_NEAR(mask.at(60, 20), fromUnorm8(76), kHalfLevel) << "red paints 76 of 255";
    EXPECT_LE(mask.at(60, 60), kHalfLevel) << "the Eraser hides, as black paint does";
}

TEST(LayerMasks, InactiveMasksUnpainted) {
    auto doc = maskedDocument();
    LayerProps p = doc->currentLayer()->props;
    p.maskEnabled = false;
    ASSERT_TRUE(doc->setLayerProps(p.id, p));
    EXPECT_EQ(doc->projection().pixel(60, 40), 0xff000000u);
    StrokeController sc(doc.get());
    const auto refused = sc.begin(at(10, 40), Qt::black, defaultSettings(ToolType::Pencil));
    ASSERT_FALSE(refused);
    EXPECT_EQ(refused.error(), EditError::MaskDisabled);
}

TEST(LayerMasks, TargetSkipsFolders) {
    auto doc = maskedDocument();
    const LayerId first = doc->currentLayerId();
    ASSERT_TRUE(doc->addLayer());
    EXPECT_FALSE(doc->maskTarget()) << "the new layer has no mask";
    const LayerId second = doc->currentLayerId();
    ASSERT_TRUE(doc->addLayerMask(second));
    doc->setCurrentLayer(first);
    EXPECT_TRUE(doc->maskTarget()) << "the mask stays chosen on another layer with a mask";
    doc->setMaskTarget(false);
    doc->setCurrentLayer(second);
    EXPECT_FALSE(doc->maskTarget());
    ASSERT_TRUE(doc->addFolder());
    const LayerId folder = doc->currentLayerId();
    ASSERT_TRUE(doc->addLayerMask(folder)) << "folders take masks";
    doc->setCurrentLayer(second);
    doc->setMaskTarget(true);
    doc->setCurrentLayer(folder);
    EXPECT_FALSE(doc->maskTarget()) << "a folder's mask is not chosen on the way";
}

TEST(LayerMasks, DeleteApplyEraseAndFillActOnTheMask) {
    auto doc = maskedDocument();
    const LayerId id = doc->currentLayerId();
    ASSERT_TRUE(doc->fillLayer(id, QColor(128, 128, 128)));
    EXPECT_EQ(doc->currentLayer()->mask->at(5, 5), fromUnorm8(128)) << "Fill sets the colour's luma";
    EXPECT_EQ(doc->currentLayer()->pixels.pixel(5, 5)[3], kChannelOne) << "the layer is not filled";

    ASSERT_TRUE(doc->applyLayerMask(id));
    EXPECT_FALSE(doc->currentLayer()->mask);
    EXPECT_FALSE(doc->maskTarget());
    EXPECT_EQ(doc->currentLayer()->pixels.pixel(5, 5)[3], fromUnorm8(128)) << "the mask is multiplied into the pixels";
    ASSERT_TRUE(doc->undo());

    ASSERT_TRUE(doc->clearLayer(id));
    EXPECT_EQ(doc->currentLayer()->mask->at(5, 5), 0) << "Erase hides everything";
    EXPECT_FALSE(doc->currentLayer()->pixels.isEmpty());

    ASSERT_TRUE(doc->deleteLayerMask(id));
    EXPECT_FALSE(doc->currentLayer()->mask);
    EXPECT_FALSE(doc->maskTarget());
    EXPECT_EQ(doc->projection().pixel(5, 5), 0xff000000u);
}

TEST(LayerMasks, EraseOnTheMaskFollowsTheSelection) {
    auto doc = maskedDocument();
    ASSERT_TRUE(doc->setSelection(selection::rectangle(doc->size(), QRectF(0, 0, 60, 80), false)));
    ASSERT_TRUE(doc->clearLayer(doc->currentLayerId()));
    EXPECT_EQ(doc->currentLayer()->mask->at(10, 10), 0);
    EXPECT_EQ(doc->currentLayer()->mask->at(100, 10), SelectionMask::kOne);
}

TEST(LayerMasks, ApplyKeepsOffMaskLook) {
    auto doc = maskedDocument();
    const LayerId id = doc->currentLayerId();
    ASSERT_TRUE(doc->clearLayer(id));
    LayerProps p = doc->currentLayer()->props;
    p.maskEnabled = false;
    ASSERT_TRUE(doc->setLayerProps(id, p));
    ASSERT_TRUE(doc->applyLayerMask(id));
    EXPECT_EQ(doc->currentLayer()->pixels.pixel(5, 5)[3], kChannelOne);
    ASSERT_TRUE(doc->addFolder());
    ASSERT_TRUE(doc->addLayerMask(doc->currentLayerId()));
    const auto folder = doc->applyLayerMask(doc->currentLayerId());
    ASSERT_FALSE(folder);
    EXPECT_EQ(folder.error(), EditError::NotARasterLayer);
}

TEST(LayerMasks, OnlyALinkedMaskMovesWithTheLayer) {
    auto doc = maskedDocument();
    const LayerId id = doc->currentLayerId();
    ASSERT_TRUE(doc->setSelection(selection::rectangle(doc->size(), QRectF(0, 0, 20, 80), false)));
    ASSERT_TRUE(doc->clearLayer(id));
    ASSERT_TRUE(doc->deselect());
    doc->setMaskTarget(false);  // the layer moves, not its mask alone
    ASSERT_TRUE(doc->moveLayerExactly(id, transform::Turn::None, QPoint(30, 0)));
    EXPECT_EQ(doc->currentLayer()->mask->at(40, 10), 0) << "linked: the hidden band moved too";
    ASSERT_TRUE(doc->undo());
    LayerProps p = doc->currentLayer()->props;
    p.maskLinked = false;
    ASSERT_TRUE(doc->setLayerProps(id, p));
    ASSERT_TRUE(doc->moveLayerExactly(id, transform::Turn::None, QPoint(30, 0)));
    EXPECT_EQ(doc->currentLayer()->mask->at(10, 10), 0) << "unlinked: the mask stayed";
    EXPECT_EQ(doc->currentLayer()->mask->at(40, 10), SelectionMask::kOne);
}

// A linked mask goes with the painting, and away from it stays as it was: moved over the painting's box alone, it came out
// hidden everywhere else, so anything painted there later didn't show.
TEST(LayerMasks, UnlinkedMaskStays) {
    Document doc(QSize(120, 80), Qt::white);
    const LayerId id = doc.currentLayerId();
    doc.paintTarget(id).value()->fill(QRect(10, 10, 20, 20), Qt::black);
    ASSERT_TRUE(doc.addLayerMask(id));
    ASSERT_TRUE(doc.setSelection(selection::rectangle(doc.size(), QRectF(80, 0, 20, 80), false)));
    ASSERT_TRUE(doc.clearLayer(id));  // a hidden band on the mask, away from the painting
    ASSERT_TRUE(doc.deselect());
    doc.setMaskTarget(false);  // the layer moves, not its mask alone
    const auto expectTheMaskAsItWas = [&](const char* how) {
        const SelectionMask& mask = *doc.currentLayer()->mask;
        EXPECT_EQ(mask.at(5, 5), SelectionMask::kOne) << how << ": where the painting was";
        EXPECT_EQ(mask.at(50, 60), SelectionMask::kOne) << how << ": away from it";
        EXPECT_EQ(mask.at(90, 40), 0) << how << ": the hidden band";
        EXPECT_EQ(mask.at(110, 40), SelectionMask::kOne) << how;
    };
    ASSERT_TRUE(doc.moveLayerExactly(id, transform::Turn::None, QPoint(30, 20)));
    expectTheMaskAsItWas("moved");
    EXPECT_EQ(doc.currentLayer()->mask->at(45, 35), SelectionMask::kOne) << "where the painting went";
    ASSERT_TRUE(doc.undo());
    ASSERT_TRUE(doc.moveLayerExactly(id, transform::Turn::Clockwise));
    expectTheMaskAsItWas("turned");
    ASSERT_TRUE(doc.undo());
    ASSERT_TRUE(doc.transformLayer(id, transform::Quad::of(QRectF(40, 30, 30, 30)), transform::Interpolation::Bilinear));
    expectTheMaskAsItWas("transformed");
    ASSERT_TRUE(doc.undo());
    ASSERT_TRUE(doc.moveLayersExactly({id}, QPoint(30, 20)));
    expectTheMaskAsItWas("moved with others");
}

// A linked mask carried through a smooth transform keeps its value out to the painting's soft edge, so the painting fades there
// once, as it does with no mask, and not twice (the mask fading with it).
TEST(LayerMasks, CarriedMaskFadesOnce) {
    const QRect box(50, 40, 40, 30);
    const auto shownAfterTurning = [&](bool masked) {
        Document doc(QSize(160, 120), Qt::white);
        const LayerId id = doc.currentLayerId();
        doc.paintTarget(id).value()->fill(box, Qt::black);
        if (masked) {
            EXPECT_TRUE(doc.addLayerMask(id));  // shows everything
            doc.setMaskTarget(false);           // the layer moves, not its mask alone
        }
        const QPointF centre = QRectF(box).center();
        const auto turned = transform::Quad::of(QRectF(box))
                                .transformed(QTransform().translate(centre.x(), centre.y()).rotate(30).translate(-centre.x(), -centre.y()));
        EXPECT_TRUE(doc.transformLayer(id, turned, transform::Interpolation::Bilinear));
        QImage shown(doc.size(), QImage::Format_Grayscale16);  // the painting's alpha as the mask lets it show
        for (int y = 0; y < shown.height(); ++y)
            for (int x = 0; x < shown.width(); ++x) {
                const int alpha = doc.currentLayer()->pixels.pixel(x, y)[3];
                const int through = masked ? mulChannel(alpha, doc.currentLayer()->mask->at(x, y)) : alpha;
                reinterpret_cast<quint16*>(shown.scanLine(y))[x] = static_cast<quint16>(through);
            }
        return shown;
    };
    const QImage plain = shownAfterTurning(false), masked = shownAfterTurning(true);
    int soft = 0;
    for (int y = 0; y < plain.height(); ++y)
        for (int x = 0; x < plain.width(); ++x) {
            const int a = reinterpret_cast<const quint16*>(plain.constScanLine(y))[x];
            soft += a > 0 && a < SelectionMask::kOne ? 1 : 0;
            ASSERT_EQ(reinterpret_cast<const quint16*>(masked.constScanLine(y))[x], a) << x << "," << y;
        }
    EXPECT_GT(soft, 0) << "the painting's edge is soft";
}

// A warp carries a linked mask as a transform does: full, it keeps its value out to the painting's soft edge, so the painting
// shows exactly as with no mask; and away from the painting the mask stays as it was.
TEST(LayerMasks, WarpedMaskFadesOnce) {
    const QRect box(50, 40, 40, 30);
    const auto shownAfterWarping = [&](bool masked) {
        Document doc(QSize(160, 120), Qt::white);
        const LayerId id = doc.currentLayerId();
        doc.paintTarget(id).value()->fill(box, Qt::black);
        if (masked) {
            EXPECT_TRUE(doc.addLayerMask(id));
            doc.setMaskTarget(false);  // the layer moves, not its mask alone
        }
        transform::Warp warp = transform::Warp::over(box, transform::Quad::of(QRectF(box)), 0.0, 3);
        warp.at(1, 1) += QPointF(8, -6);
        warp.at(3, 0) += QPointF(15, -10);
        EXPECT_TRUE(doc.warpLayer(id, warp, transform::Interpolation::Bicubic));
        if (masked) {
            EXPECT_EQ(doc.currentLayer()->mask->at(5, 5), SelectionMask::kOne) << "away from the painting";
            EXPECT_EQ(doc.currentLayer()->mask->at(150, 110), SelectionMask::kOne);
        }
        QImage shown(doc.size(), QImage::Format_Grayscale16);
        for (int y = 0; y < shown.height(); ++y)
            for (int x = 0; x < shown.width(); ++x) {
                const int alpha = doc.currentLayer()->pixels.pixel(x, y)[3];
                const int through = masked ? mulChannel(alpha, doc.currentLayer()->mask->at(x, y)) : alpha;
                reinterpret_cast<quint16*>(shown.scanLine(y))[x] = static_cast<quint16>(through);
            }
        return shown;
    };
    const QImage plain = shownAfterWarping(false), masked = shownAfterWarping(true);
    int soft = 0;
    for (int y = 0; y < plain.height(); ++y)
        for (int x = 0; x < plain.width(); ++x) {
            const int a = reinterpret_cast<const quint16*>(plain.constScanLine(y))[x];
            soft += a > 0 && a < SelectionMask::kOne ? 1 : 0;
            ASSERT_EQ(reinterpret_cast<const quint16*>(masked.constScanLine(y))[x], a) << x << "," << y;
        }
    EXPECT_GT(soft, 0) << "the painting's edge is soft";
}

TEST(LayerMasks, FolderMasksRoundTrip) {
    auto doc = maskedDocument();
    LayerProps p = doc->currentLayer()->props;
    p.maskLinked = false;
    ASSERT_TRUE(doc->setLayerProps(p.id, p));
    ASSERT_TRUE(doc->addFolder());
    const LayerId folder = doc->currentLayerId();
    ASSERT_TRUE(doc->addLayerMask(folder));
    ASSERT_TRUE(doc->setSelection(selection::rectangle(doc->size(), QRectF(10, 10, 30, 30), false)));
    ASSERT_TRUE(doc->clearLayer(folder));
    ASSERT_TRUE(doc->deselect());

    QByteArray bytes;
    QBuffer out(&bytes);
    out.open(QIODevice::WriteOnly);
    ASSERT_TRUE(DoodleFormat().write(doc->content(), out, {}));
    QBuffer in(&bytes);
    in.open(QIODevice::ReadOnly);
    const auto loaded = DoodleFormat().read(in);
    ASSERT_TRUE(loaded) << qPrintable(loaded.error().describe());
    doodlebold::testing::expectSavesSafely(loaded.value().content);
    const LayerStack& layers = loaded.value().content.state.layers;
    const LayerNode* f = layers.find(folder);
    ASSERT_TRUE(f && f->mask);
    EXPECT_EQ(f->mask->at(20, 20), 0);
    EXPECT_EQ(f->mask->at(60, 60), SelectionMask::kOne);
    const LayerNode* layer = layers.find(p.id);
    ASSERT_TRUE(layer && layer->mask);
    EXPECT_FALSE(layer->props.maskLinked);
}

namespace {

// Zoomed out by half (view level 1), a stroke's frames come as the view's reduced blocks, as on a canvas shown at 28.8 %, where the
// mask painting was seen to go wrong.
constexpr int kZoomedOut = 1;
// A red layer over its left half only, on blue paper, with a mask that hides it all but a revealed patch: any grey or white
// that shows is the mask's own paint, as a mix of the red and the blue has no green.
const QRect kRedHalf(0, 0, 320, 256);
const QRect kRevealed(100, 70, 30, 20);  // in the tiles the stroke crosses, outside its line
constexpr double kStrokeY = 128;

std::unique_ptr<Document> hiddenRedDocument() {
    auto doc = std::make_unique<Document>(QSize(640, 256), Qt::blue);
    const LayerId id = doc->currentLayerId();
    doc->paintTarget(id).value()->fill(kRedHalf, Qt::red);
    EXPECT_TRUE(doc->addLayerMask(id));
    EXPECT_TRUE(doc->clearLayer(id));  // the mask hides everything
    EXPECT_TRUE(doc->setSelection(selection::rectangle(doc->size(), QRectF(kRevealed), false)));
    EXPECT_TRUE(doc->fillLayer(id, Qt::white));
    EXPECT_TRUE(doc->deselect());
    return doc;
}

// Paints across the canvas on the stroke's own thread, as the canvas does, its frames taken at `level`, and stops before the pen
// lifts. The caller finishes it.
void paintMidway(StrokeController& stroke, const QColor& colour, int level) {
    stroke.paintInBackground([] {}, [&] { stroke.showPaint(); });
    BrushSettings st = defaultSettings(ToolType::Pencil);
    st.size = 400;  // 40 px
    ASSERT_TRUE(stroke.begin(at(20, kStrokeY), colour, st));
    stroke.setViewLevel(level);
    constexpr int kSegments = 6;
    for (int i = 1; i <= kSegments; ++i) {
        stroke.add(at(20 + i * 600.0 / kSegments, kStrokeY));
        stroke.waitUntilCaughtUp();
        stroke.showPaint();
    }
}

void finishPainting(StrokeController& stroke) {
    stroke.finishInBackground();
    while (stroke.isFinishing() && !stroke.isPainted())
        stroke.showPaint();
    stroke.finish();
}

}

// Painting a mask zoomed out showed, until the pen lifted, the mask's own stroke on the canvas in the layer's place: the tiles it
// crossed came as grey or white paint, and the red the mask revealed came only in whole tiles, in steps. Midway, the zoomed-out
// canvas must be what a view at full size shows of the same stroke, which is what the stroke leaves.
TEST(LayerMasks, ZoomedOutMaskStrokeMatchesEnd) {
    auto zoomed = hiddenRedDocument();
    auto full = hiddenRedDocument();
    StrokeController zoomedStroke(zoomed.get()), fullStroke(full.get());
    paintMidway(zoomedStroke, Qt::white, kZoomedOut);
    paintMidway(fullStroke, Qt::white, 0);
    const QImage midway = zoomed->reducedDisplayImage(kZoomedOut).copy();
    EXPECT_EQ(midway, full->reducedDisplayImage(kZoomedOut)) << "midway, zoomed out, as at full size";
    EXPECT_EQ(midway.pixel(kRevealed.center() / 2), qRgb(255, 0, 0)) << "a patch the mask revealed before stays red";
    EXPECT_EQ(midway.pixel(QPoint(150, int(kStrokeY)) / 2), qRgb(255, 0, 0)) << "the stroke reveals the red as it goes";
    finishPainting(zoomedStroke);
    finishPainting(fullStroke);
    EXPECT_EQ(zoomed->reducedDisplayImage(kZoomedOut), full->reducedDisplayImage(kZoomedOut)) << "and after";
}

// Mid-stroke, a mask's paint only reveals or hides the layer: no grey of it shows, over the layer or where the layer is empty.
TEST(LayerMasks, MaskStrokeNeverShowsItsGrey) {
    auto doc = hiddenRedDocument();
    StrokeController stroke(doc.get());
    paintMidway(stroke, QColor(128, 128, 128), kZoomedOut);
    const QImage midway = doc->reducedDisplayImage(kZoomedOut).copy();
    finishPainting(stroke);
    const QImage after = doc->reducedDisplayImage(kZoomedOut);
    int greyPixels = 0, paperChanged = 0;
    for (int y = 0; y < midway.height(); ++y)
        for (int x = 0; x < midway.width(); ++x) {
            greyPixels += qGreen(midway.pixel(x, y)) > 0;
            paperChanged += x * 2 >= kRedHalf.right() + 1 && midway.pixel(x, y) != qRgb(0, 0, 255);
        }
    EXPECT_EQ(greyPixels, 0) << "the red, the blue and their mixes have no green";
    EXPECT_EQ(paperChanged, 0) << "where the layer is empty, the paper shows";
    const QPoint onStroke = QPoint(150, int(kStrokeY)) / 2;
    EXPECT_EQ(midway.pixel(onStroke), after.pixel(onStroke)) << "half the red, midway as after";
}

namespace {

// A folder whose mask hides its left half, holding a red layer and a folder with a green layer of its own, over white paper.
constexpr QSize kFolderCanvas(256, 128);
const QRect kHiddenHalf(0, 0, 128, 128);
const QPoint kHiddenRed(40, 30), kHiddenGreen(40, 90), kShownRed(200, 30), kShownGreen(200, 90);

struct MaskedFolder {
    std::unique_ptr<Document> doc;
    LayerId outer, inner;
};

MaskedFolder maskedFolderOverNesting(BlendMode outerMode) {
    MaskedFolder m{std::make_unique<Document>(kFolderCanvas, Qt::white), kNoLayer, kNoLayer};
    Document& doc = *m.doc;
    m.outer = doc.addFolder().value();
    const LayerId red = doc.addLayer().value();
    EXPECT_TRUE(doc.moveLayer(red, m.outer, 0));
    m.inner = doc.addFolder().value();  // above the red layer, in the outer folder
    EXPECT_EQ(doc.layers().parentOf(m.inner)->props.id, m.outer);
    const LayerId green = doc.addLayer().value();
    EXPECT_TRUE(doc.moveLayer(green, m.inner, 0));
    doc.paintTarget(red).value()->fill(QRect(QPoint(0, 0), QSize(kFolderCanvas.width(), kFolderCanvas.height() / 2)), Qt::red);
    doc.paintTarget(green).value()->fill(QRect(0, kFolderCanvas.height() / 2, kFolderCanvas.width(), kFolderCanvas.height() / 2),
                                         Qt::green);
    LayerProps p = doc.layers().find(m.outer)->props;
    if (p.mode != outerMode) {
        p.mode = outerMode;
        EXPECT_TRUE(doc.setLayerProps(m.outer, p));
    }
    EXPECT_TRUE(doc.addLayerMask(m.outer));
    EXPECT_TRUE(doc.setSelection(selection::rectangle(doc.size(), QRectF(kHiddenHalf), false)));
    EXPECT_TRUE(doc.clearLayer(m.outer));
    EXPECT_TRUE(doc.deselect());
    return m;
}

void expectFolderMaskHides(Document& doc, const char* mode) {
    SCOPED_TRACE(mode);
    const QImage& full = doc.projection();
    EXPECT_EQ(full.pixel(kHiddenRed), qRgb(255, 255, 255)) << "the folder's own layer is hidden";
    EXPECT_EQ(full.pixel(kHiddenGreen), qRgb(255, 255, 255)) << "the layer in the folder inside is hidden too";
    EXPECT_EQ(full.pixel(kShownRed), qRgb(255, 0, 0));
    EXPECT_EQ(full.pixel(kShownGreen), qRgb(0, 255, 0));
    const QImage& half = doc.reducedDisplayImage(kZoomedOut);
    EXPECT_EQ(half.pixel(kHiddenRed / 2), qRgb(255, 255, 255)) << "zoomed out";
    EXPECT_EQ(half.pixel(kHiddenGreen / 2), qRgb(255, 255, 255)) << "zoomed out, inside the folder inside";
    EXPECT_EQ(half.pixel(kShownGreen / 2), qRgb(0, 255, 0)) << "zoomed out";
}

}

// A folder's mask hides what is inside it at every depth, whether the folder is Normal or Pass Through.
TEST(LayerMasks, FolderMaskHidesNestedLayers) {
    for (const auto& [mode, name] : {std::pair{BlendMode::Normal, "Normal"}, std::pair{BlendMode::PassThrough, "Pass Through"}}) {
        MaskedFolder m = maskedFolderOverNesting(mode);
        expectFolderMaskHides(*m.doc, name);
    }
}

// With a selection, New Layer Mask shows what is selected, soft edges as they are, hides the rest, and deselects: one undo step.
TEST(LayerMasks, NewMaskFromSelection) {
    auto doc = std::make_unique<Document>(QSize(120, 80), Qt::white);
    const LayerId id = doc->currentLayerId();
    ASSERT_TRUE(doc->fillLayer(id, Qt::black));
    const SelectionMask soft = selection::rectangle(doc->size(), QRectF(10.5, 10, 30, 30), true);
    ASSERT_GT(soft.at(10, 20), 0);
    ASSERT_LT(soft.at(10, 20), SelectionMask::kOne) << "the left edge is half covered";
    ASSERT_TRUE(doc->setSelection(soft));
    const int steps = doc->undoStack()->count();
    ASSERT_TRUE(doc->addLayerMask(id));
    const LayerNode* layer = doc->currentLayer();
    ASSERT_TRUE(layer->mask);
    EXPECT_EQ(*layer->mask, soft) << "the selection, soft edge and all, is what shows";
    EXPECT_FALSE(doc->selection()) << "and it is deselected";
    EXPECT_TRUE(doc->maskTarget());
    EXPECT_EQ(doc->projection().pixel(60, 60), 0xffffffffu) << "outside the selection the layer is hidden";
    EXPECT_EQ(doc->projection().pixel(20, 20), 0xff000000u);
    EXPECT_EQ(doc->undoStack()->count(), steps + 1) << "one undo step";
    ASSERT_TRUE(doc->undo());
    EXPECT_FALSE(doc->currentLayer()->mask);
    ASSERT_TRUE(doc->selection()) << "undo brings the selection back";
    EXPECT_EQ(*doc->selection(), soft);
}

namespace {

// A layer whose mask hides a square, and a second layer above it.
struct TwoLayers {
    std::unique_ptr<Document> doc;
    LayerId masked, other;
};

const QRect kMaskHole(10, 10, 20, 20);

TwoLayers twoLayers(const QSize& size = QSize(120, 80)) {
    TwoLayers t{std::make_unique<Document>(size, Qt::white), kNoLayer, kNoLayer};
    t.masked = t.doc->currentLayerId();
    EXPECT_TRUE(t.doc->addLayerMask(t.masked));
    EXPECT_TRUE(t.doc->setSelection(selection::rectangle(t.doc->size(), QRectF(kMaskHole), false)));
    EXPECT_TRUE(t.doc->clearLayer(t.masked));
    EXPECT_TRUE(t.doc->deselect());
    t.other = t.doc->addLayer().value();
    return t;
}

}

// Copy Layer Mask keeps the whole mask; Paste Layer Mask gives it to another layer as one undo step, or replaces its mask.
TEST(LayerMasks, PasteMaskOntoAnotherLayer) {
    TwoLayers t = twoLayers();
    Document& doc = *t.doc;
    const auto none = doc.layerMask(t.other);
    ASSERT_FALSE(none);
    EXPECT_EQ(none.error(), EditError::NoLayerMask);
    const auto copied = doc.layerMask(t.masked);
    ASSERT_TRUE(copied);
    const int steps = doc.undoStack()->count();
    ASSERT_TRUE(doc.pasteLayerMask(t.other, copied.value()));
    EXPECT_EQ(doc.undoStack()->count(), steps + 1);
    EXPECT_EQ(doc.undoStack()->undoText(), QStringLiteral("Paste Layer Mask"));
    const LayerNode* other = doc.layer(t.other);
    ASSERT_TRUE(other->mask);
    EXPECT_EQ(*other->mask, copied.value());
    EXPECT_TRUE(other->props.maskEnabled);
    EXPECT_TRUE(other->props.maskLinked);
    EXPECT_EQ(doc.currentLayerId(), t.other);
    EXPECT_TRUE(doc.maskTarget()) << "the pasted mask is the target, as a new one is";
    const auto again = doc.pasteLayerMask(t.other, copied.value());
    ASSERT_FALSE(again);
    EXPECT_EQ(again.error(), EditError::NoChange);
    ASSERT_TRUE(doc.undo());
    EXPECT_FALSE(doc.layer(t.other)->mask);

    ASSERT_TRUE(doc.addLayerMask(t.other));  // shows everything
    ASSERT_TRUE(doc.pasteLayerMask(t.other, copied.value()));
    EXPECT_EQ(doc.layer(t.other)->mask->at(kMaskHole.center().x(), kMaskHole.center().y()), 0) << "the mask there is replaced";

    LayerProps p = doc.layer(t.masked)->props;
    p.locked = true;
    ASSERT_TRUE(doc.setLayerProps(t.masked, p));
    const auto locked = doc.pasteLayerMask(t.masked, selection::all(doc.size()));
    ASSERT_FALSE(locked);
    EXPECT_EQ(locked.error(), EditError::LayerLocked) << "as Fill and Clear on a mask";
}

// A folder's mask is copied and pasted as a layer's is.
TEST(LayerMasks, PasteMaskOntoAFolder) {
    TwoLayers t = twoLayers();
    Document& doc = *t.doc;
    const LayerId folder = doc.addFolder().value();
    ASSERT_TRUE(doc.pasteLayerMask(folder, doc.layerMask(t.masked).value()));
    ASSERT_TRUE(doc.layer(folder)->mask);
    EXPECT_EQ(doc.layerMask(folder).value(), doc.layerMask(t.masked).value());
}

// A mask from a canvas of another size is laid from the top-left: cropped, and the room past its edges shows, as Canvas Size
// leaves a mask in the room it adds.
TEST(LayerMasks, PasteMaskFromOtherCanvasSize) {
    TwoLayers smallCanvas = twoLayers(QSize(60, 40));
    TwoLayers big = twoLayers(QSize(200, 100));
    const QRect bigOnlyHole(90, 50, 20, 20);  // on the smaller canvas too
    big.doc->setCurrentLayer(big.masked);
    big.doc->setMaskTarget(true);
    ASSERT_TRUE(big.doc->setSelection(selection::rectangle(big.doc->size(), QRectF(bigOnlyHole), false)));
    ASSERT_TRUE(big.doc->clearLayer(big.masked));
    const SelectionMask fromSmall = smallCanvas.doc->layerMask(smallCanvas.masked).value();
    const SelectionMask fromBig = big.doc->layerMask(big.masked).value();

    TwoLayers t = twoLayers();
    Document& doc = *t.doc;
    ASSERT_TRUE(doc.pasteLayerMask(t.other, fromSmall));
    const SelectionMask& padded = *doc.layer(t.other)->mask;
    EXPECT_EQ(padded.size(), doc.size());
    EXPECT_EQ(padded.at(20, 20), 0) << "the hole, where it was";
    EXPECT_EQ(padded.at(50, 30), SelectionMask::kOne) << "inside the small canvas";
    EXPECT_EQ(padded.at(100, 70), SelectionMask::kOne) << "past the small canvas's edge, shown";

    ASSERT_TRUE(doc.pasteLayerMask(t.other, fromBig));
    const SelectionMask& cropped = *doc.layer(t.other)->mask;
    EXPECT_EQ(cropped.size(), doc.size());
    EXPECT_EQ(cropped.at(20, 20), 0);
    EXPECT_EQ(cropped.at(100, 60), 0) << "the big canvas's second hole, kept where it lands";
    EXPECT_EQ(cropped.at(115, 75), SelectionMask::kOne);
}

// The green layer hidden over white paper: red and blue within a level of white. The pencil leaves the mask a hair above 0 at
// the stroke's middle, so the white comes out a level short; where green shows, they are 0.
constexpr int kOneLevel = 1;
bool greenHidden(QRgb p) {
    return qRed(p) >= 255 - kOneLevel && qBlue(p) >= 255 - kOneLevel;
}

// A brush stroke on a folder's mask hides the folder's layers as it goes and after, zoomed out as at full size. Zoomed out, the
// stroke's frames came as reduced blocks in the folder's place, which a folder's composite never reads, and the mask waited for
// the pen to lift (fixed by 58640d9: a stroke on a mask always comes in whole tiles).
TEST(LayerMasks, FolderMaskStrokeHidesLayers) {
    const QPoint onStroke(200, 90);  // the green layer, in the folder inside
    for (const int level : {0, kZoomedOut}) {
        SCOPED_TRACE(level);
        MaskedFolder m = maskedFolderOverNesting(BlendMode::Normal);
        Document& doc = *m.doc;
        doc.setCurrentLayer(m.outer);
        doc.setMaskTarget(true);
        ASSERT_TRUE(doc.maskTarget());
        StrokeController stroke(&doc);
        stroke.paintInBackground([] {}, [&] { stroke.showPaint(); });
        BrushSettings st = defaultSettings(ToolType::Pencil);
        st.size = 200;  // 20 px
        ASSERT_TRUE(stroke.begin(at(140, onStroke.y()), Qt::black, st));
        stroke.setViewLevel(level);
        constexpr int kSegments = 6;
        for (int i = 1; i <= kSegments; ++i) {
            stroke.add(at(140 + i * 100.0 / kSegments, onStroke.y()));
            stroke.waitUntilCaughtUp();
            stroke.showPaint();
        }
        EXPECT_TRUE(greenHidden(doc.reducedDisplayImage(level).pixel(onStroke / (1 << level)))) << "midway";
        stroke.finishInBackground();
        while (stroke.isFinishing() && !stroke.isPainted())
            stroke.showPaint();
        stroke.finish();
        EXPECT_TRUE(greenHidden(doc.reducedDisplayImage(level).pixel(onStroke / (1 << level)))) << "after";
    }
}

namespace {

// A black layer on white paper whose mask shows only a square in its middle, the mask chosen as the target.
const QRectF kShownSquare(50, 30, 20, 20);
const QPoint kSquareStep(30, 10);  // still inside the canvas
const QPoint kInSquare(55, 35), kInMovedSquare(85, 45);
constexpr QRgb kPaper = 0xffffffff, kBlack = 0xff000000;

std::unique_ptr<Document> squareShown() {
    auto doc = std::make_unique<Document>(QSize(120, 80), Qt::white);
    const LayerId id = doc->currentLayerId();
    EXPECT_TRUE(doc->fillLayer(id, Qt::black));
    EXPECT_TRUE(doc->setSelection(selection::rectangle(doc->size(), kShownSquare, false)));
    EXPECT_TRUE(doc->addLayerMask(id));
    EXPECT_TRUE(doc->maskTarget());
    return doc;
}

SelectionMask squareAt(const Document& doc, const QPoint& offset) {
    return selection::rectangle(doc.size(), kShownSquare.translated(offset), false);
}

// The square moved by kSquareStep, where it was hidden, the layer's own pixels untouched: at full size and zoomed out.
void expectSquareMoved(Document& doc, const TiledImage& pixels) {
    ASSERT_TRUE(doc.currentLayer()->mask);
    EXPECT_EQ(doc.currentLayer()->pixels.tiles(), pixels.tiles()) << "the layer's pixels stay";
    EXPECT_EQ(*doc.currentLayer()->mask, squareAt(doc, kSquareStep)) << "the mask moved, and where it was is hidden";
    EXPECT_EQ(doc.projection().pixel(kInSquare), kPaper);
    EXPECT_EQ(doc.projection().pixel(kInMovedSquare), kBlack);
    const QImage& half = doc.reducedDisplayImage(kZoomedOut);
    EXPECT_EQ(half.pixel(kInSquare / 2), kPaper) << "zoomed out";
    EXPECT_EQ(half.pixel(kInMovedSquare / 2), kBlack) << "zoomed out";
}

}

// With the mask as the target, moving moves the mask alone, linked or not; the layer's pixels stay.
TEST(LayerMasks, MaskTargetMovesMaskAlone) {
    for (const bool linked : {true, false}) {
        SCOPED_TRACE(linked ? "linked" : "unlinked");
        auto doc = squareShown();
        const LayerId id = doc->currentLayerId();
        if (!linked) {
            LayerProps p = doc->currentLayer()->props;
            p.maskLinked = false;
            ASSERT_TRUE(doc->setLayerProps(id, p));
        }
        const TiledImage pixels = doc->currentLayer()->pixels;
        ASSERT_TRUE(doc->moveLayerExactly(id, transform::Turn::None, kSquareStep));
        expectSquareMoved(*doc, pixels);
        EXPECT_TRUE(doc->maskTarget());
        ASSERT_TRUE(doc->undo());
        EXPECT_EQ(*doc->currentLayer()->mask, squareAt(*doc, {}));
    }
}

// Transform Layer on a mask target transforms the mask alone.
TEST(LayerMasks, MaskTargetTransformsMaskAlone) {
    auto doc = squareShown();
    const LayerId id = doc->currentLayerId();
    const TiledImage pixels = doc->currentLayer()->pixels;
    const QRect box = doc->transformBounds(id);
    EXPECT_EQ(box, kShownSquare.toRect()) << "the box is the mask's, not the layer's";
    ASSERT_TRUE(doc->transformLayer(id, transform::Quad::of(QRectF(box.translated(kSquareStep))), transform::Interpolation::Nearest));
    expectSquareMoved(*doc, pixels);
}

// While the mask is the target, a warp bends the mask alone: a grid moved whole moves the shown square as a transform does, and one
// with its right edge pulled out stretches it; the layer's pixels stay.
TEST(LayerMasks, MaskTargetWarpsAlone) {
    auto doc = squareShown();
    const LayerId id = doc->currentLayerId();
    const TiledImage pixels = doc->currentLayer()->pixels;
    const QRect box = doc->transformBounds(id);
    transform::Warp moved = transform::Warp::over(box, transform::Quad::of(QRectF(box)), 0.0, 3);
    for (QPointF& p : moved.point)
        p += kSquareStep;
    ASSERT_TRUE(doc->warpLayer(id, moved, transform::Interpolation::Nearest));
    expectSquareMoved(*doc, pixels);
    ASSERT_TRUE(doc->undo());

    transform::Warp stretched = transform::Warp::over(box, transform::Quad::of(QRectF(box)), 0.0, 3);
    for (int j = 0; j <= 3; ++j)
        stretched.at(3, j) += QPointF(20, 0);
    ASSERT_TRUE(doc->warpLayer(id, stretched, transform::Interpolation::Nearest));
    EXPECT_EQ(doc->currentLayer()->pixels.tiles(), pixels.tiles()) << "the layer's pixels stay";
    EXPECT_EQ(doc->currentLayer()->mask->at(85, 40), SelectionMask::kOne) << "shown where the edge went";
    EXPECT_EQ(doc->currentLayer()->mask->at(95, 40), 0);
    EXPECT_EQ(doc->currentLayer()->mask->at(55, 35), SelectionMask::kOne);
}

// With a selection, only the selected part of the mask moves, as Fill and Clear on a mask act only inside the selection.
TEST(LayerMasks, MaskTargetMovesSelectedPart) {
    auto doc = squareShown();
    const LayerId id = doc->currentLayerId();
    const QRectF leftHalf(kShownSquare.left(), kShownSquare.top(), kShownSquare.width() / 2, kShownSquare.height());
    ASSERT_TRUE(doc->setSelection(selection::rectangle(doc->size(), leftHalf, false)));
    ASSERT_TRUE(doc->currentLayer()->mask);
    ASSERT_TRUE(doc->moveLayerExactly(id, transform::Turn::None, kSquareStep));
    ASSERT_TRUE(doc->currentLayer()->mask);
    const SelectionMask rightHalf = selection::rectangle(doc->size(), leftHalf.translated(leftHalf.width(), 0), false);
    const SelectionMask moved = selection::rectangle(doc->size(), leftHalf.translated(kSquareStep), false);
    EXPECT_EQ(*doc->currentLayer()->mask, selection::combine(rightHalf, moved, selection::CombineMode::Add));
    ASSERT_TRUE(doc->selection());
    EXPECT_EQ(*doc->selection(), moved) << "the selection goes with it";
}

// The flips and turns follow the target as the Move tool does: on a mask target they flip the mask alone, in the mask's box.
TEST(LayerMasks, MaskTargetFlipsMaskAlone) {
    Document doc(QSize(120, 80), Qt::white);
    const LayerId id = doc.currentLayerId();
    ASSERT_TRUE(doc.fillLayer(id, Qt::black));
    const QRectF dot(10, 10, 10, 10);  // with kShownSquare, a mask from x 10 to 70 that is not the same flipped
    const auto shown = [&](const QRectF& a, const QRectF& b) {
        return selection::combine(selection::rectangle(doc.size(), a, false), selection::rectangle(doc.size(), b, false),
                                  selection::CombineMode::Add);
    };
    ASSERT_TRUE(doc.setSelection(shown(dot, kShownSquare)));
    ASSERT_TRUE(doc.addLayerMask(id));
    const TiledImage pixels = doc.currentLayer()->pixels;
    ASSERT_TRUE(doc.moveLayerExactly(id, transform::Turn::FlipHorizontal));
    const double left = dot.left(), right = kShownSquare.right();
    const auto mirrored = [&](const QRectF& r) { return QRectF(left + right - r.right(), r.top(), r.width(), r.height()); };
    EXPECT_EQ(*doc.currentLayer()->mask, shown(mirrored(dot), mirrored(kShownSquare)));
    EXPECT_EQ(doc.currentLayer()->pixels.tiles(), pixels.tiles()) << "the layer's pixels stay";
}

// A folder's mask as the target moves alone too; the layers in the folder stay.
TEST(LayerMasks, FolderMaskTargetMoves) {
    MaskedFolder m = maskedFolderOverNesting(BlendMode::Normal);
    Document& doc = *m.doc;
    doc.setCurrentLayer(m.outer);
    doc.setMaskTarget(true);
    ASSERT_TRUE(doc.maskTarget());
    const QPoint step(kFolderCanvas.width() / 4, 0);
    const QPoint nowHidden(kHiddenHalf.right() + step.x() / 2, kShownRed.y());
    ASSERT_TRUE(doc.moveLayerExactly(m.outer, transform::Turn::None, step));
    EXPECT_EQ(doc.projection().pixel(nowHidden), kPaper) << "the hidden half moved over";
    EXPECT_EQ(doc.projection().pixel(kShownRed), qRgb(255, 0, 0));
    EXPECT_EQ(doc.reducedDisplayImage(kZoomedOut).pixel(nowHidden / 2), kPaper) << "zoomed out";
    EXPECT_EQ(doc.layers().find(m.outer)->children.front().pixels.pixel(nowHidden.x(), nowHidden.y())[3], kChannelOne)
        << "the folder's layer did not move";
}

// The Move tool's session on a mask target previews what it commits: the mask alone, drawn by the CPU.
TEST(LayerMasks, MaskMoveSessionMatchesCommit) {
    auto doc = squareShown();
    const TiledImage pixels = doc->currentLayer()->pixels;
    auto made = TransformSession::beginMove(*doc, doc->currentLayerId(), MarqueeOptions{});
    ASSERT_TRUE(made);
    TransformSession& s = *made.value();
    s.setGpuPreview(true);
    EXPECT_FALSE(s.gpuPreview()) << "the GPU would draw the layer's pixels moving";
    s.beginDrag(TransformSession::Handle::Inside, QPointF(kInSquare));
    s.dragTo(QPointF(kInSquare + kSquareStep), {});
    s.endDrag();
    const QImage preview = s.image();
    EXPECT_EQ(preview.pixel(kInSquare), kPaper);
    EXPECT_EQ(preview.pixel(kInMovedSquare), kBlack);
    ASSERT_TRUE(s.commit());
    expectSquareMoved(*doc, pixels);
    EXPECT_EQ(doc->projection(), preview) << "the preview was the result";
}

// Feedback (2026-12-17): "Moving a mask layer with the link button ticked off causes a visual bug on the canvas, showing the
// entire layer when moving it". The GPU draws a moving layer's pixels with a linked mask multiplied in; a mask that stays where
// it is it can't draw, so it showed the layer unmasked until the drop. The session draws such a move itself, as it ends.
TEST(LayerMasks, UnlinkedMovePreviewIsResult) {
    auto doc = squareShown();
    const LayerId id = doc->currentLayerId();
    LayerProps p = doc->currentLayer()->props;
    p.maskLinked = false;
    ASSERT_TRUE(doc->setLayerProps(id, p));
    doc->setMaskTarget(false);  // the layer moves, its mask stays
    auto made = TransformSession::beginMove(*doc, id, MarqueeOptions{});
    ASSERT_TRUE(made);
    TransformSession& s = *made.value();
    s.setGpuPreview(true);
    EXPECT_FALSE(s.gpuPreview()) << "the GPU would draw the layer moving without its mask";
    s.beginDrag(TransformSession::Handle::Inside, QPointF(kInSquare));
    s.dragTo(QPointF(kInSquare + kSquareStep), {});
    const QImage preview = s.image();
    EXPECT_EQ(preview.pixel(kInSquare), kBlack) << "the mask stays, over the layer moved";
    EXPECT_EQ(preview.pixel(kInSquare - kSquareStep), kPaper) << "outside the mask";
    s.endDrag();
    ASSERT_TRUE(s.commit());
    EXPECT_EQ(doc->projection(), preview) << "the preview was the result";
}

// A layer dragged with its linked mask keeps the GPU preview: each drag step only moves what the GPU draws, and the session
// composites nothing until the drag ends, as before the mask moved with it (the per-step cost the owner would feel as lag).
TEST(LayerMasks, LinkedDragStaysOnGpu) {
    constexpr int kSteps = 8;
    auto doc = squareShown();
    doc->setMaskTarget(false);  // the layer moves, its linked mask with it
    auto made = TransformSession::beginMove(*doc, doc->currentLayerId(), MarqueeOptions{});
    ASSERT_TRUE(made);
    TransformSession& s = *made.value();
    s.setGpuPreview(true);
    ASSERT_TRUE(s.gpuPreview());
    const std::uint64_t composited = s.cpuPreviewCount();
    s.beginDrag(TransformSession::Handle::Inside, QPointF(kInSquare));
    for (int i = 1; i <= kSteps; ++i)
        s.dragTo(QPointF(kInSquare + kSquareStep * i / kSteps), {});
    EXPECT_EQ(s.gpuPreviewSteps(), std::uint64_t(kSteps));
    EXPECT_EQ(s.cpuPreviewCount(), composited) << "no step composited the layer";
    s.endDrag();
    ASSERT_TRUE(s.commit());
}

// Transform Layer on a folder whose mask is the target takes that mask alone; with the folder itself chosen, the layers inside it.
TEST(LayerMasks, FolderMaskTransforms) {
    MaskedFolder m = maskedFolderOverNesting(BlendMode::Normal);
    m.doc->setCurrentLayer(m.outer);
    for (const bool mask : {true, false}) {
        SCOPED_TRACE(mask ? "the mask" : "the folder");
        m.doc->setMaskTarget(mask);
        const TiledImage before = m.doc->layers().find(m.outer)->children.front().pixels;
        const auto made = TransformSession::beginTransform(*m.doc, m.outer, TransformMode::Freeform, MarqueeOptions{});
        ASSERT_TRUE(made);
        TransformSession& s = *made.value();
        s.beginDrag(TransformSession::Handle::Inside, QPointF(kShownRed));
        s.dragTo(QPointF(kShownRed + QPoint(-10, 0)), {});
        s.endDrag();
        ASSERT_TRUE(s.commit());
        EXPECT_EQ(m.doc->layers().find(m.outer)->children.front().pixels.tiles() == before.tiles(), mask);
    }
}

namespace {

// The canvas saved as a .doodle file and opened again.
std::unique_ptr<Document> reopened(const Document& doc) {
    QByteArray bytes;
    QBuffer out(&bytes);
    out.open(QIODevice::WriteOnly);
    EXPECT_TRUE(DoodleFormat().write(doc.content(), out, {}));
    QBuffer in(&bytes);
    in.open(QIODevice::ReadOnly);
    auto loaded = DoodleFormat().read(in);
    EXPECT_TRUE(loaded) << qPrintable(loaded.error().describe());
    return std::make_unique<Document>(std::move(loaded.value().content));
}

// To each edge, partly past it, wholly past it, and back.
const std::vector<QPoint> kEdgeSteps = {{10, 0}, {50, 0}, {60, 0}, {-60, 0}, {0, -40}, {0, 40}, {60, 40}, {200, 0}, {0, -200}};

// Moved by step and back, each move one undo step as each drag of the Move tool is, in memory and with the canvas saved and
// opened between, by both of moveExactly's ways: the mask, the layer's pixels and the canvas at full size and zoomed out are as
// they started, the mask to the last byte.
void expectRoundTripsExact(bool maskTarget) {
    for (const bool landing : {false, true})
        for (const bool reopen : {false, true})
            for (const QPoint step : kEdgeSteps) {
                SCOPED_TRACE(::testing::Message() << (maskTarget ? "mask" : "layer") << " moved by " << step.x() << "," << step.y()
                                                  << (reopen ? ", saved and opened between" : "") << (landing ? ", landing tiles" : ""));
                const bool was = transform::visitOnlyLandingTiles().exchange(landing);
                auto doc = squareShown();
                doc->setMaskTarget(maskTarget);
                const LayerId id = doc->currentLayerId();
                const SelectionMask mask = *doc->currentLayer()->mask;
                const TiledImage pixels = doc->currentLayer()->pixels;
                const QImage full = doc->projection(), half = doc->reducedDisplayImage(kZoomedOut);
                ASSERT_TRUE(doc->moveLayerExactly(id, transform::Turn::None, step));
                if (reopen) {
                    doc = reopened(*doc);
                    doc->setCurrentLayer(id);
                    doc->setMaskTarget(maskTarget);
                }
                ASSERT_TRUE(doc->moveLayerExactly(id, transform::Turn::None, -step));
                transform::visitOnlyLandingTiles() = was;
                const LayerNode* layer = doc->layers().find(id);
                ASSERT_TRUE(layer->mask);
                EXPECT_TRUE(layer->mask->keepsOffCanvas());
                EXPECT_EQ(*layer->mask, mask);
                EXPECT_EQ(layer->pixels.contentBounds(true), pixels.contentBounds(true));
                EXPECT_EQ(doc->projection(), full);
                EXPECT_EQ(doc->reducedDisplayImage(kZoomedOut), half) << "zoomed out";
            }
}

}

// Moved alone to each edge, past it and back, a mask is as it started: what went past the canvas was kept, as a layer's pixels are.
TEST(LayerMasks, MaskAloneOffEdgeAndBack) {
    expectRoundTripsExact(true);
}

// The same for a linked mask moved with its layer.
TEST(LayerMasks, LinkedMaskOffEdgeAndBack) {
    expectRoundTripsExact(false);
}

namespace {

// The canvas zoomed out by 2 and by 4 is the canvas's blocks averaged, to within rounding.
void expectReducedMatches(Document& doc) {
    const QImage full = doc.projection();
    for (const int level : {1, 2}) {
        const int block = 1 << level;
        const QImage reduced = doc.reducedDisplayImage(level);
        int worst = 0;
        for (int y = 0; y < reduced.height(); ++y)
            for (int x = 0; x < reduced.width(); ++x) {
                int green = 0;
                for (int j = 0; j < block; ++j)
                    for (int i = 0; i < block; ++i)
                        green += qGreen(full.pixel(x * block + i, y * block + j));
                worst = std::max(worst, std::abs(green / (block * block) - qGreen(reduced.pixel(x, y))));
            }
        EXPECT_LE(worst, 1) << "zoomed out by " << block << ": no line along the painting's edges";
    }
}

}

// Feedback (2026-12-17): "Moving the layer seems to change the mask when moving the layer to the corners and back". A layer filled
// over the canvas with a linked square mask, moved in steps partly off the canvas and left away from the start: the mask is the
// square moved, and left nothing where the painting went from. What it left showed in the mask's thumbnail, and zoomed out as
// faint lines along the painting's edges, where a block holds both the painting's edge and what was left beside it. Moved back,
// all is as it started.
TEST(LayerMasks, LinkedMoveLeavesNothingBehind) {
    const QRect square(100, 120, 400, 380);
    const std::vector<QPoint> steps = {{-250, -200}, {300, 500}, {11, -259}};  // past the top left, the bottom, then on the canvas
    Document doc(QSize(600, 600), Qt::white);
    const LayerId id = doc.currentLayerId();
    ASSERT_TRUE(doc.fillLayer(id, Qt::red));
    ASSERT_TRUE(doc.setSelection(selection::rectangle(doc.size(), QRectF(square), false)));
    ASSERT_TRUE(doc.addLayerMask(id));
    doc.setMaskTarget(false);  // the layer moves, its linked mask with it
    const SelectionMask start = *doc.currentLayer()->mask;
    const QImage startShown = doc.projection();
    QPoint moved;
    for (const QPoint step : steps) {
        ASSERT_TRUE(doc.moveLayerExactly(id, transform::Turn::None, step));
        moved += step;
    }
    const SelectionMask& mask = *doc.currentLayer()->mask;
    EXPECT_EQ(mask.storedBounds(true), square.translated(moved));
    EXPECT_EQ(mask.onCanvas(), selection::rectangle(doc.size(), QRectF(square.translated(moved)), false));
    expectReducedMatches(doc);
    ASSERT_TRUE(doc.moveLayerExactly(id, transform::Turn::None, -moved));
    EXPECT_EQ(*doc.currentLayer()->mask, start) << "back at the start, to the last byte";
    EXPECT_EQ(doc.projection(), startShown);
    expectReducedMatches(doc);
}

namespace {

// squareShown() with its mask moved alone 60 px right: a third of the square lies past the canvas's right edge.
std::unique_ptr<Document> squarePartlyPast() {
    auto doc = squareShown();
    EXPECT_TRUE(doc->moveLayerExactly(doc->currentLayerId(), transform::Turn::None, QPoint(60, 0)));
    EXPECT_TRUE(doc->currentLayer()->mask->holdsOffCanvas());
    return doc;
}

}

// Canvas Size, Trim, and the canvas's turns and flips leave out what a mask holds past the canvas, as they leave out the layer's
// pixels there; the room Canvas Size adds shows, as before.
TEST(LayerMasks, CanvasEditsDropOffCanvasMask) {
    const QPoint pastEdge(125, 35);  // the square's part past the canvas, in the room a wider canvas adds
    auto doc = squarePartlyPast();
    ASSERT_TRUE(doc->resizeCanvas(QSize(160, 80), Qt::AlignLeft | Qt::AlignTop));
    EXPECT_EQ(doc->currentLayer()->mask->at(pastEdge.x(), pastEdge.y()), SelectionMask::kOne) << "the room added shows";
    EXPECT_EQ(doc->currentLayer()->mask->at(150, 75), SelectionMask::kOne);
    EXPECT_FALSE(doc->currentLayer()->mask->holdsOffCanvas());
    EXPECT_TRUE(doc->currentLayer()->mask->keepsOffCanvas());
    for (const auto& [edit, name] : std::vector<std::pair<std::function<EditResult<>(Document&)>, const char*>>{
             {[](Document& d) { return d.trimCanvas(); }, "Trim"},
             {[](Document& d) { return d.rotateCanvas(true); }, "Rotate"},
             {[](Document& d) { return d.reverseCanvas(true); }, "Flip"}}) {
        SCOPED_TRACE(name);
        doc = squarePartlyPast();
        ASSERT_TRUE(doc->setSelection(selection::rectangle(doc->size(), QRectF(0, 0, 119, 80), false)));
        ASSERT_TRUE(edit(*doc));
        EXPECT_FALSE(doc->currentLayer()->mask->holdsOffCanvas());
        EXPECT_TRUE(doc->currentLayer()->mask->keepsOffCanvas()) << "and keeps what is moved past it later";
    }
}

// Undo and redo bring back what a mask held past the canvas.
TEST(LayerMasks, UndoKeepsOffCanvasMask) {
    auto doc = squarePartlyPast();
    const SelectionMask moved = *doc->currentLayer()->mask;
    ASSERT_TRUE(doc->moveLayerExactly(doc->currentLayerId(), transform::Turn::None, QPoint(-60, 0)));
    ASSERT_TRUE(doc->undo());
    EXPECT_EQ(*doc->currentLayer()->mask, moved);
    ASSERT_TRUE(doc->undo());
    ASSERT_TRUE(doc->redo());
    EXPECT_EQ(*doc->currentLayer()->mask, moved);
}

// Clear empties a mask past the canvas too, as it empties a layer; Fill fills the canvas and keeps what lies past it, as on a layer.
TEST(LayerMasks, ClearForgetsOffCanvasMask) {
    auto doc = squarePartlyPast();
    const LayerId id = doc->currentLayerId();
    ASSERT_TRUE(doc->fillLayer(id, QColor(128, 128, 128)));
    EXPECT_TRUE(doc->currentLayer()->mask->holdsOffCanvas()) << "Fill";
    EXPECT_EQ(doc->currentLayer()->mask->at(5, 5), fromUnorm8(128));
    ASSERT_TRUE(doc->clearLayer(id));
    EXPECT_FALSE(doc->currentLayer()->mask->holdsOffCanvas()) << "Clear";
    EXPECT_TRUE(doc->currentLayer()->mask->keepsOffCanvas());
    const auto back = doc->moveLayerExactly(id, transform::Turn::None, QPoint(-60, 0));
    ASSERT_FALSE(back);
    EXPECT_EQ(back.error(), EditError::NoChange) << "nothing is left to bring back";
}

// A selection made from a mask ends at the canvas, and so does a selection moved past it and back, as before.
TEST(LayerMasks, SelectionsEndAtTheCanvas) {
    auto doc = squarePartlyPast();
    ASSERT_TRUE(doc->selectionFromMask(doc->currentLayerId()));
    ASSERT_TRUE(doc->selection());
    EXPECT_FALSE(doc->selection()->keepsOffCanvas());
    EXPECT_FALSE(doc->selection()->holdsOffCanvas());
    EXPECT_EQ(*doc->selection(), doc->currentLayer()->mask->onCanvas());

    doc = squareShown();
    doc->setMaskTarget(false);
    ASSERT_TRUE(doc->setSelection(selection::rectangle(doc->size(), kShownSquare, false)));
    const LayerId id = doc->currentLayerId();
    ASSERT_TRUE(doc->moveLayerExactly(id, transform::Turn::None, QPoint(60, 0)));
    ASSERT_TRUE(doc->moveLayerExactly(id, transform::Turn::None, QPoint(-60, 0)));
    ASSERT_TRUE(doc->selection());
    EXPECT_EQ(doc->selection()->bounds(true), QRect(50, 30, 10, 20)) << "the part that went past the canvas is gone";
}

// A mask moved alone wholly past the canvas can be taken up again with the Move tool and brought back.
TEST(LayerMasks, MaskWhollyPastCanBeMoved) {
    auto doc = squareShown();
    const SelectionMask start = *doc->currentLayer()->mask;
    const QPoint away(200, 0);
    ASSERT_TRUE(doc->moveLayerExactly(doc->currentLayerId(), transform::Turn::None, away));
    EXPECT_EQ(doc->currentLayer()->mask->bounds(), QRect()) << "nothing shows";
    auto made = TransformSession::beginMove(*doc, doc->currentLayerId(), MarqueeOptions{});
    ASSERT_TRUE(made) << "there is still something to move";
    TransformSession& s = *made.value();
    s.beginDrag(TransformSession::Handle::Inside, QPointF(0, 0));
    s.dragTo(QPointF(-away), {});
    s.endDrag();
    ASSERT_TRUE(s.commit());
    EXPECT_EQ(*doc->currentLayer()->mask, start);
}

// Apply Layer Mask multiplies a layer's pixels past the canvas by the mask there: 0 where the mask has never been, as before.
TEST(LayerMasks, ApplyUsesMaskPastCanvas) {
    LayerStack stack(QSize(120, 80));
    LayerNode layer = stack.makeRaster({});
    const int left = -Tile::kSize;  // a tile wholly past the canvas's left edge
    for (const int ty : {0, 1})
        std::ranges::fill(layer.pixels.writableTile(-1, ty)->px, kChannelOne);
    SelectionMask mask = selection::all(stack.size());
    mask.keepOffCanvas();
    mask.setUniform(-1, 0, SelectionMask::kOne);  // shown past the edge in the first row of tiles only
    layer.mask = mask;
    layer.props.maskEnabled = true;
    bakeMask(layer);
    EXPECT_EQ(layer.pixels.pixel(left, 10)[3], kChannelOne) << "shown past the canvas";
    EXPECT_EQ(layer.pixels.pixel(left, Tile::kSize + 10)[3], 0) << "where the mask has never been";
}

// Feedback (2026-12-17): "Moving a layer with its mask now generates a lag", at "Drag start". The Move tool's GPU preview
// multiplies a linked mask into the layer's pixels when the drag starts, and that rebuilt every tile of the layer. Under a
// wholly shown mask tile a tile stays as it is, and under a wholly hidden one it goes: only the tiles under the mask's edge are
// worked out again, with the same result.
TEST(LayerMasks, BakeRebuildsOnlyEdgeTiles) {
    Document doc(QSize(1000, 700), Qt::white);
    const LayerId id = doc.currentLayerId();
    ASSERT_TRUE(doc.fillLayer(id, Qt::red));
    ASSERT_TRUE(doc.setSelection(selection::rectangle(doc.size(), QRectF(100, 90, 500, 400), false)));  // edges off the tiles
    ASSERT_TRUE(doc.addLayerMask(id));
    const LayerNode& source = *doc.currentLayer();
    LayerNode baked = source;
    bakeMask(baked);
    int edges = 0, rebuilt = 0;
    for (const auto& [c, t] : source.pixels.tiles()) {
        const SelectionTile* m = source.mask->tile(c.x, c.y);
        const bool edge = m && !SelectionMask::isFull(m);
        edges += edge;
        const Tile* now = baked.pixels.tile(c.x, c.y);
        rebuilt += now && now != t.get();
        if (!edge)
            EXPECT_EQ(now, m ? t.get() : nullptr) << "tile " << c.x << "," << c.y << ": kept whole, or gone";
    }
    EXPECT_GT(edges, 0);
    EXPECT_EQ(rebuilt, edges) << "only the tiles under the mask's edge are worked out";
    for (int y = 0; y < doc.size().height(); ++y)
        for (int x = 0; x < doc.size().width(); ++x) {
            const auto was = source.pixels.pixel(x, y), now = baked.pixels.pixel(x, y);
            for (std::size_t c = 0; c < 4; ++c)
                ASSERT_EQ(now[c], mulChannel(was[c], source.mask->at(x, y))) << x << "," << y;
        }
}

// The Move tool's session previews a linked mask carried past the canvas and back as the commit leaves it.
TEST(LayerMasks, LinkedPreviewMatchesCommit) {
    for (const QPoint step : {QPoint(60, 0), QPoint(-60, 0), QPoint(0, 40)}) {
        SCOPED_TRACE(::testing::Message() << step.x() << "," << step.y());
        auto doc = squareShown();
        doc->setMaskTarget(false);
        for (const QPoint move : {step, -step}) {
            auto made = TransformSession::beginMove(*doc, doc->currentLayerId(), MarqueeOptions{});
            ASSERT_TRUE(made);
            TransformSession& s = *made.value();
            s.beginDrag(TransformSession::Handle::Inside, QPointF(kInSquare));
            s.dragTo(QPointF(kInSquare + move), {});
            s.endDrag();
            const QImage preview = s.image();
            ASSERT_TRUE(s.commit());
            EXPECT_EQ(doc->projection(), preview);
        }
    }
}
