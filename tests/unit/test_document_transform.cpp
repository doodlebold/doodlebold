#include "core/document/Document.h"

#include <gtest/gtest.h>

using namespace doodlebold;
using transform::Interpolation;
using transform::Quad;
using transform::Turn;

namespace {

constexpr int kOne = kChannelOne;
const QSize kCanvas(200, 150);

Document* redSquare(Document& doc) {
    TiledImage* px = doc.paintTarget(doc.currentLayerId()).value();
    px->fill(QRect(20, 20, 40, 40), Qt::red);
    return &doc;
}

int alphaAt(const Document& doc, int x, int y) {
    return doc.currentLayer()->pixels.pixel(x, y)[3];
}

}

TEST(DocumentTransform, BoundsAreSelectionOrContent) {
    Document doc(kCanvas, Qt::white);
    EXPECT_TRUE(doc.transformBounds(doc.currentLayerId()).isEmpty());
    redSquare(doc);
    EXPECT_EQ(doc.transformBounds(doc.currentLayerId()), QRect(20, 20, 40, 40));
    ASSERT_TRUE(doc.setSelection(selection::marquee(kCanvas, QPoint(30, 30), QPoint(39, 39))));
    EXPECT_EQ(doc.transformBounds(doc.currentLayerId()), QRect(30, 30, 10, 10));
}

TEST(DocumentTransform, WholeLayerResizeIsOneUndoStep) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    const QRect box = doc.transformBounds(doc.currentLayerId());
    const int steps = doc.undoStack()->count();
    ASSERT_TRUE(doc.transformLayer(doc.currentLayerId(), Quad::of(QRectF(100, 50, 80, 80)), Interpolation::Bicubic));
    EXPECT_EQ(doc.undoStack()->count(), steps + 1);
    EXPECT_EQ(doc.undoStack()->undoText(), QStringLiteral("Transform Layer"));
    // Bicubic's soft edge reaches a pixel past the quad along its sides, and where its negative lobes meet at the corners they
    // leave a trace under 1 % three pixels out.
    EXPECT_EQ(doc.currentLayer()->pixels.contentBounds(true), QRect(100, 50, 80, 80).adjusted(-3, -3, 3, 3));
    EXPECT_EQ(alphaAt(doc, 140, 90), kOne);
    EXPECT_EQ(alphaAt(doc, 30, 30), 0);
    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(doc.currentLayer()->pixels.contentBounds(true), box);
    ASSERT_TRUE(doc.redo());
    EXPECT_EQ(alphaAt(doc, 140, 90), kOne);
}

TEST(DocumentTransform, DegenerateIsRefused) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    const LayerId id = doc.currentLayerId();
    const QRect box = doc.transformBounds(id);
    EXPECT_EQ(doc.transformLayer(id, Quad::of(box), Interpolation::Bicubic).error(), EditError::NoChange);
    Quad flat = Quad::of(box);
    flat.corner[2] = flat.corner[1];
    flat.corner[3] = flat.corner[0];
    EXPECT_EQ(doc.transformLayer(id, flat, Interpolation::Bicubic).error(), EditError::InvalidTransform);
    EXPECT_EQ(doc.moveLayerExactly(id, Turn::None).error(), EditError::NoChange);
    EXPECT_FALSE(doc.currentLayer()->pixels.isEmpty());
}

TEST(DocumentTransform, EmptyAndLockedRefused) {
    Document doc(kCanvas, Qt::white);
    const LayerId empty = doc.currentLayerId();
    EXPECT_EQ(doc.moveLayerExactly(empty, Turn::FlipHorizontal).error(), EditError::NoChange);
    redSquare(doc);
    LayerProps p = doc.currentLayer()->props;
    p.locked = true;
    ASSERT_TRUE(doc.setLayerProps(empty, p));
    EXPECT_EQ(doc.moveLayerExactly(empty, Turn::FlipHorizontal).error(), EditError::LayerLocked);
    EXPECT_EQ(doc.moveLayerExactly(doc.addFolder().value(), Turn::FlipHorizontal).error(), EditError::NotARasterLayer);
    EXPECT_EQ(doc.moveLayerExactly(LayerId(999), Turn::FlipHorizontal).error(), EditError::NoSuchLayer);
}

TEST(DocumentTransform, FlipIsExactAndUndoable) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    doc.paintTarget(doc.currentLayerId()).value()->fill(QRect(20, 20, 10, 10), Qt::blue);
    ASSERT_TRUE(doc.moveLayerExactly(doc.currentLayerId(), Turn::FlipHorizontal));
    EXPECT_EQ(doc.undoStack()->undoText(), QStringLiteral("Flip Horizontal"));
    EXPECT_EQ(doc.currentLayer()->pixels.pixel(55, 22), TiledImage::premultiplied(Qt::blue));
    EXPECT_EQ(doc.currentLayer()->pixels.pixel(22, 22), TiledImage::premultiplied(Qt::red));
    ASSERT_TRUE(doc.moveLayerExactly(doc.currentLayerId(), Turn::Clockwise));
    EXPECT_EQ(doc.undoStack()->undoText(), QStringLiteral("Rotate 90° CW"));
    ASSERT_TRUE(doc.undo());
    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(doc.currentLayer()->pixels.pixel(22, 22), TiledImage::premultiplied(Qt::blue));
}

TEST(DocumentTransform, SelectedPartMoves) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    ASSERT_TRUE(doc.setSelection(selection::marquee(kCanvas, QPoint(30, 30), QPoint(49, 49))));
    ASSERT_TRUE(doc.moveLayerExactly(doc.currentLayerId(), Turn::None, QPoint(100, 0)));
    EXPECT_EQ(alphaAt(doc, 135, 40), kOne);
    EXPECT_EQ(alphaAt(doc, 40, 40), 0);
    EXPECT_EQ(alphaAt(doc, 25, 25), kOne);
    EXPECT_EQ(alphaAt(doc, 55, 55), kOne);
    ASSERT_TRUE(doc.selection().has_value());
    EXPECT_EQ(doc.selection()->bounds(true), QRect(130, 30, 20, 20));
    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(alphaAt(doc, 40, 40), kOne);
    EXPECT_EQ(alphaAt(doc, 135, 40), 0);
    EXPECT_EQ(doc.selection()->bounds(true), QRect(30, 30, 20, 20));
}

TEST(DocumentTransform, ResizeScalesPixelsAndMask) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    ASSERT_TRUE(doc.setSelection(selection::marquee(kCanvas, QPoint(30, 30), QPoint(49, 49))));
    ASSERT_TRUE(doc.transformLayer(doc.currentLayerId(), Quad::of(QRectF(100, 60, 40, 40)), Interpolation::Bicubic));
    EXPECT_EQ(doc.selection()->bounds(true), QRect(100, 60, 40, 40).adjusted(-3, -3, 3, 3)) << "with the pixels' soft edge";
    // The part moved, with Bicubic's soft edge past it (WholeLayerResizeIsOneUndoStep), and what stayed.
    EXPECT_EQ(doc.currentLayer()->pixels.contentBounds(true).united(QRect(20, 20, 40, 40)), QRect(20, 20, 120, 80).adjusted(0, 0, 3, 3));
    EXPECT_EQ(alphaAt(doc, 120, 80), kOne);
    EXPECT_EQ(alphaAt(doc, 40, 40), 0);
}

TEST(DocumentTransform, OffCanvasMoveDeselects) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    ASSERT_TRUE(doc.setSelection(selection::marquee(kCanvas, QPoint(30, 30), QPoint(49, 49))));
    ASSERT_TRUE(doc.moveLayerExactly(doc.currentLayerId(), Turn::None, QPoint(1000, 0)));
    EXPECT_FALSE(doc.selection().has_value());
    EXPECT_EQ(alphaAt(doc, 40, 40), 0);
}

TEST(DocumentClipboard, CopyIsStraightWithPosition) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    doc.paintTarget(doc.currentLayerId()).value()->fill(QRect(60, 20, 10, 10), QColor(0, 0, 255, 128));
    const auto copy = doc.copy(doc.currentLayerId());
    ASSERT_TRUE(copy);
    EXPECT_EQ(copy.value().offset, QPoint(20, 20));
    EXPECT_EQ(copy.value().image.size(), QSize(50, 40));
    EXPECT_EQ(copy.value().image.format(), QImage::Format_RGBA8888);
    EXPECT_EQ(copy.value().image.pixelColor(0, 0), QColor(255, 0, 0, 255));
    EXPECT_EQ(copy.value().image.pixelColor(45, 5), QColor(0, 0, 255, 128));
    EXPECT_TRUE(doc.currentLayer()->pixels.pixel(25, 25)[3] == kOne);
    EXPECT_FALSE(doc.isModified() && doc.undoStack()->undoText() == QStringLiteral("Copy"));
}

TEST(DocumentClipboard, CopyAlsoGivesThePictureOverWhite) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    doc.paintTarget(doc.currentLayerId()).value()->fill(QRect(60, 20, 10, 10), QColor(0, 0, 255, 128));
    const auto copy = doc.copy(doc.currentLayerId());
    ASSERT_TRUE(copy);
    const QImage& flat = copy.value().onWhite;
    EXPECT_EQ(flat.size(), copy.value().image.size());
    EXPECT_FALSE(flat.hasAlphaChannel());
    EXPECT_EQ(flat.pixelColor(0, 0), QColor(255, 0, 0));
    EXPECT_EQ(flat.pixelColor(45, 30), QColor(255, 255, 255));
    const QColor half = flat.pixelColor(45, 5);
    EXPECT_NEAR(half.red(), 127, 1);
    EXPECT_NEAR(half.green(), 127, 1);
    EXPECT_EQ(half.blue(), 255);
}

TEST(DocumentClipboard, CopyWeighsByCoverage) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    ASSERT_TRUE(doc.setSelection(selection::marquee(kCanvas, QPoint(30, 30), QPoint(49, 39))));
    const auto copy = doc.copy(doc.currentLayerId());
    ASSERT_TRUE(copy);
    EXPECT_EQ(copy.value().offset, QPoint(30, 30));
    EXPECT_EQ(copy.value().image.size(), QSize(20, 10));
    ASSERT_TRUE(doc.setSelection(selection::marquee(kCanvas, QPoint(100, 100), QPoint(110, 110))));
    EXPECT_EQ(doc.copy(doc.currentLayerId()).error(), EditError::NoChange);
}

TEST(DocumentClipboard, CutPasteRoundTrips) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    const TiledImage before = doc.currentLayer()->pixels;
    ASSERT_TRUE(doc.setSelection(selection::marquee(kCanvas, QPoint(30, 30), QPoint(49, 49))));
    const auto cut = doc.cut(doc.currentLayerId());
    ASSERT_TRUE(cut);
    EXPECT_EQ(doc.undoStack()->undoText(), QStringLiteral("Cut"));
    EXPECT_EQ(alphaAt(doc, 40, 40), 0);
    EXPECT_EQ(alphaAt(doc, 25, 25), kOne);
    EXPECT_TRUE(doc.selection().has_value());

    const LayerId source = doc.currentLayerId();
    const auto pasted = doc.paste(cut.value());
    ASSERT_TRUE(pasted);
    EXPECT_NE(pasted.value(), source);
    EXPECT_EQ(doc.currentLayerId(), pasted.value());
    EXPECT_FALSE(doc.selection().has_value());
    EXPECT_EQ(doc.layers().layerCount(), 2);
    EXPECT_EQ(doc.layers().indexOf(pasted.value()), doc.layers().indexOf(source) + 1);
    for (int y = 28; y < 52; ++y)
        for (int x = 28; x < 52; ++x)
            ASSERT_EQ(doc.currentLayer()->pixels.pixel(x, y)[3], (x >= 30 && x < 50 && y >= 30 && y < 50) ? kOne : 0);
    EXPECT_EQ(doc.currentLayer()->pixels.pixel(40, 40), before.pixel(40, 40));
    ASSERT_TRUE(doc.mergeDown(pasted.value()));
    EXPECT_EQ(doc.currentLayer()->pixels.pixel(40, 40), before.pixel(40, 40));
    EXPECT_EQ(doc.currentLayer()->pixels.pixel(25, 25), before.pixel(25, 25));

    ASSERT_TRUE(doc.undo());
    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(doc.layers().layerCount(), 1);
    EXPECT_TRUE(doc.selection().has_value());
    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(alphaAt(doc, 40, 40), kOne);
}

TEST(DocumentClipboard, PasteKeepKeepsSelection) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    ASSERT_TRUE(doc.setSelection(selection::marquee(kCanvas, QPoint(30, 30), QPoint(49, 49))));
    const auto copy = doc.copy(doc.currentLayerId());
    ASSERT_TRUE(copy);
    ASSERT_TRUE(doc.paste(copy.value(), true));
    EXPECT_TRUE(doc.selection().has_value());
}

TEST(DocumentClipboard, ForeignPictureIsCentred) {
    Document doc(kCanvas, Qt::white);
    QImage picture(60, 40, QImage::Format_ARGB32);
    picture.fill(QColor(10, 200, 30, 255));
    const ClipboardImage clip = ClipboardImage::centred(picture, kCanvas);
    EXPECT_EQ(clip.offset, QPoint(70, 55));
    ASSERT_TRUE(doc.paste(clip));
    EXPECT_EQ(doc.currentLayer()->pixels.contentBounds(true), QRect(70, 55, 60, 40));
    EXPECT_EQ(doc.currentLayer()->pixels.pixel(100, 70), TiledImage::premultiplied(QColor(10, 200, 30)));

    QImage huge(400, 300, QImage::Format_ARGB32);
    huge.fill(Qt::black);
    ASSERT_TRUE(doc.paste(ClipboardImage::centred(huge, kCanvas)));
    EXPECT_EQ(doc.currentLayer()->pixels.contentBounds(true), QRect(-100, -75, 400, 300)) << "what is past the canvas stays";
    EXPECT_EQ(doc.paste(ClipboardImage{}).error(), EditError::NoChange);
}

TEST(DocumentClipboard, SemiClearSurvives8Bit) {
    Document doc(kCanvas, Qt::white);
    doc.paintTarget(doc.currentLayerId()).value()->fill(QRect(10, 10, 20, 20), QColor(120, 200, 40, 90));
    const TiledImage before = doc.currentLayer()->pixels;
    const auto cut = doc.cut(doc.currentLayerId());
    ASSERT_TRUE(cut);
    ASSERT_TRUE(doc.paste(cut.value()));
    const auto a = doc.currentLayer()->pixels.pixel(15, 15), b = before.pixel(15, 15);
    for (std::size_t c = 0; c < 4; ++c)
        EXPECT_NEAR(a[c], b[c], kOne / 255) << c;
}

// Copy with several layers chosen takes each, a folder with what is in it, in their order and cut to the selection; Paste puts
// copies back above the current layer, keeping their names and nesting, as one undo step.
TEST(DocumentClipboard, SeveralLayersPasteInOrder) {
    Document doc(kCanvas, Qt::white);
    const LayerId bottom = doc.currentLayerId();
    redSquare(doc);
    const LayerId folder = doc.addFolder().value();
    const LayerId inner = doc.addLayer().value();
    ASSERT_TRUE(doc.moveLayer(inner, folder, 0));
    doc.paintTarget(inner).value()->fill(QRect(40, 40, 40, 40), Qt::blue);
    doc.setCurrentLayer(folder);
    const LayerId top = doc.addLayer().value();
    ASSERT_TRUE(doc.setSelection(selection::marquee(kCanvas, QPoint(30, 30), QPoint(69, 69))));
    const auto copied = doc.copyLayers({top, inner, folder, bottom});
    ASSERT_TRUE(copied);
    ASSERT_EQ(copied.value().layers.size(), 3u) << "the layer in the chosen folder goes with it";
    EXPECT_EQ(copied.value().offset, QPoint(30, 30));

    doc.setCurrentLayer(bottom);
    const int steps = doc.undoStack()->count();
    const auto pasted = doc.pasteLayers(copied.value());
    ASSERT_TRUE(pasted);
    EXPECT_EQ(doc.undoStack()->count(), steps + 1);
    const std::vector<LayerId>& ids = pasted.value();
    ASSERT_EQ(ids.size(), 3u);
    const LayerNode& root = doc.layers().root();
    ASSERT_EQ(root.children.size(), 6u);
    for (std::size_t i = 0; i < ids.size(); ++i)
        EXPECT_EQ(root.children[i + 1].props.id, ids[i]) << "above the current layer, in order";
    EXPECT_EQ(doc.currentLayerId(), ids.back());
    EXPECT_EQ(doc.layer(ids[0])->props.name, doc.layer(bottom)->props.name);
    EXPECT_EQ(doc.layer(ids[0])->pixels.contentBounds(true), QRect(30, 30, 30, 30));
    const LayerNode* pastedFolder = doc.layer(ids[1]);
    ASSERT_TRUE(pastedFolder->isFolder());
    ASSERT_EQ(pastedFolder->children.size(), 1u);
    EXPECT_NE(pastedFolder->children[0].props.id, inner);
    EXPECT_EQ(pastedFolder->children[0].pixels.contentBounds(true), QRect(40, 40, 30, 30));
    EXPECT_FALSE(doc.selection());
    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(doc.layers().root().children.size(), 3u);
}

// Layers copied from a canvas of another size are laid on this one from its top-left, keeping what falls past its edges; a
// mask comes along.
TEST(DocumentClipboard, LayersPasteOnOtherCanvas) {
    Document from(kCanvas, Qt::white);
    redSquare(from);
    const LayerId second = from.addLayer().value();
    from.paintTarget(second).value()->fill(QRect(0, 0, 10, 10), Qt::blue);
    ASSERT_TRUE(from.addLayerMask(second));
    from.setMaskTarget(false);
    ASSERT_TRUE(from.selectAll());
    const auto copied = from.copyLayers({from.layers().root().children[0].props.id, second});
    ASSERT_TRUE(copied);
    Document to(QSize(50, 50), Qt::white);
    const auto pasted = to.pasteLayers(copied.value());
    ASSERT_TRUE(pasted);
    ASSERT_EQ(pasted.value().size(), 2u);
    EXPECT_EQ(to.layer(pasted.value()[0])->pixels.size(), QSize(50, 50));
    EXPECT_EQ(to.layer(pasted.value()[0])->pixels.contentBounds(true), QRect(20, 20, 40, 40)) << "past the edge, kept";
    const LayerNode* masked = to.layer(pasted.value()[1]);
    EXPECT_EQ(masked->pixels.contentBounds(true), QRect(0, 0, 10, 10));
    ASSERT_TRUE(masked->mask.has_value());
    EXPECT_EQ(masked->mask->size(), QSize(50, 50));
}

// A pasted layer comes back with what Duplicate Layer keeps: its opacity, mode, clipping, Preserve Opacity, lock, paper and
// mask, from Copy, Copy Selection Rectangle and Cut alike.
TEST(DocumentClipboard, PasteKeepsLayerProps) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    const LayerId layer = doc.addLayer().value();
    doc.paintTarget(layer).value()->fill(QRect(20, 20, 40, 40), Qt::blue);
    LayerProps p = doc.layer(layer)->props;
    p.opacity = 40;
    p.mode = BlendMode::Multiply;
    p.clipping = true;
    p.preserveOpacity = true;
    p.paper.texture = QStringLiteral("Canvas");
    p.paper.scale = 200;
    ASSERT_TRUE(doc.setLayerProps(layer, p));
    ASSERT_TRUE(doc.addLayerMask(layer));
    doc.setMaskTarget(false);
    ASSERT_TRUE(doc.setSelection(selection::marquee(kCanvas, QPoint(30, 30), QPoint(49, 49))));
    const auto expectKept = [&](const EditResult<ClipboardImage>& copied, const char* how) {
        ASSERT_TRUE(copied) << how;
        doc.setCurrentLayer(layer);
        const auto pasted = doc.paste(copied.value(), true);
        ASSERT_TRUE(pasted) << how;
        const LayerNode* n = doc.layer(pasted.value());
        LayerProps expected = doc.layer(layer)->props;
        expected.id = n->props.id;
        EXPECT_EQ(n->props, expected) << how;
        EXPECT_TRUE(n->mask.has_value()) << how;
        EXPECT_EQ(n->pixels.contentBounds(true), QRect(30, 30, 20, 20)) << how;
    };
    expectKept(doc.copy(layer), "Copy");
    expectKept(doc.copyBounds(layer), "Copy Selection Rectangle");
    doc.setCurrentLayer(layer);
    expectKept(doc.cut(layer), "Cut");
}

TEST(DocumentClipboard, LockedCutIsRefused) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    LayerProps p = doc.currentLayer()->props;
    p.locked = true;
    ASSERT_TRUE(doc.setLayerProps(doc.currentLayerId(), p));
    EXPECT_EQ(doc.cut(doc.currentLayerId()).error(), EditError::LayerLocked);
    EXPECT_EQ(alphaAt(doc, 40, 40), kOne);
    EXPECT_TRUE(doc.copy(doc.currentLayerId()));
}

namespace {
Document maskedSquare() {
    Document base(kCanvas, Qt::white);
    redSquare(base);
    DocumentContent c = base.content();
    LayerNode* n = c.state.layers.find(c.state.current);
    SelectionMask m(kCanvas);
    const std::vector<std::uint16_t> row(40, SelectionMask::kOne);
    for (int y = 0; y < kCanvas.height(); ++y)
        m.writeRow(y, 0, 40, row.data());
    m.squeeze();
    n->mask = m;
    return Document(std::move(c));
}
}

TEST(DocumentTransform, MovingALayerTakesItsMaskAlong) {
    Document doc(maskedSquare().content());
    const LayerId id = doc.currentLayerId();
    ASSERT_TRUE(doc.moveLayerExactly(id, Turn::None, QPoint(50, 0)));
    const LayerNode* n = doc.currentLayer();
    ASSERT_TRUE(n->mask);
    EXPECT_EQ(n->mask->at(75, 30), SelectionMask::kOne);
    EXPECT_EQ(n->mask->at(95, 30), 0);
    EXPECT_EQ(n->pixels.pixel(75, 30)[3], kOne);
    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(doc.currentLayer()->mask->at(25, 30), SelectionMask::kOne);
    EXPECT_EQ(doc.currentLayer()->mask->at(75, 30), 0);
}

TEST(DocumentTransform, MergeDownBakesTheLowerLayersMask) {
    Document doc(maskedSquare().content());
    const LayerId lower = doc.currentLayerId();
    const LayerId upper = doc.addLayer().value();
    ASSERT_TRUE(doc.mergeDown(upper));
    const LayerNode* n = doc.layers().find(lower);
    ASSERT_TRUE(n);
    EXPECT_FALSE(n->mask);
    EXPECT_EQ(n->pixels.pixel(30, 30)[3], kOne);
    EXPECT_EQ(n->pixels.pixel(50, 30)[3], 0);
}
