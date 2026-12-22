#include "core/document/TransformSession.h"
#include "core/text/TextContent.h"

#include <numbers>

#include <gtest/gtest.h>

#include <cmath>

using namespace doodlebold;
using H = TransformSession::Handle;
using transform::Quad;

namespace {

const QSize kCanvas(300, 200);

MarqueeOptions options() {
    return MarqueeOptions{};
}

Document* redSquare(Document& doc) {
    doc.paintTarget(doc.currentLayerId()).value()->fill(QRect(100, 60, 40, 40), Qt::red);
    doc.notifyPixelsChanged(doc.currentLayerId(), QRect(100, 60, 40, 40));
    return &doc;
}

int alphaAt(const Document& doc, int x, int y) {
    return doc.currentLayer()->pixels.pixel(x, y)[3];
}

std::shared_ptr<TransformSession> begin(Document& doc, TransformMode mode) {
    auto s = TransformSession::beginTransform(doc, doc.currentLayerId(), mode, options());
    EXPECT_TRUE(s.ok());
    return s.value();
}

void drag(TransformSession& s, H handle, QPointF from, QPointF to, Qt::KeyboardModifiers mods = {}) {
    s.beginDrag(handle, from);
    s.dragTo(to, mods);
    s.endDrag();
}

}

TEST(TransformSession, RefusesWhatCannotBeTransformed) {
    Document doc(kCanvas, Qt::white);
    EXPECT_EQ(TransformSession::beginTransform(doc, doc.currentLayerId(), TransformMode::Resize, options()).error(), EditError::NoChange);
    redSquare(doc);
    const LayerId layer = doc.currentLayerId();
    ASSERT_TRUE(doc.addFolder());
    EXPECT_EQ(TransformSession::beginTransform(doc, doc.currentLayerId(), TransformMode::Resize, options()).error(), EditError::NoChange)
        << "an empty folder";
    doc.setCurrentLayer(layer);
    LayerProps props = doc.currentLayer()->props;
    props.locked = true;
    ASSERT_TRUE(doc.setLayerProps(layer, props));
    EXPECT_EQ(TransformSession::beginTransform(doc, layer, TransformMode::Resize, options()).error(), EditError::LayerLocked);
}

namespace {

void setVisible(Document& doc, LayerId id, bool visible) {
    LayerProps props = doc.layer(id)->props;
    props.visible = visible;
    ASSERT_TRUE(doc.setLayerProps(id, props));
}

// A layer of its own holding a filled rectangle.
LayerId addPainted(Document& doc, const QRect& area, const QColor& colour) {
    const LayerId id = doc.addLayer().value();
    doc.paintTarget(id).value()->fill(area, colour);
    doc.notifyPixelsChanged(id, area);
    return id;
}

QRect contentOf(const Document& doc, LayerId id) {
    return doc.layer(id)->pixels.contentBounds(true);
}

const QPoint kStep(20, 10);

}

// Nothing unseen moves by accident: Move, Transform and the arrow keys' nudge (Document::moveLayerExactly) refuse a hidden layer, and
// its mask moved alone. The flips and turns don't ask.
TEST(TransformSession, HiddenLayerIsRefused) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    const LayerId id = doc.currentLayerId();
    const Quad moved = Quad::of(QRectF(100, 60, 40, 40).translated(kStep));
    const transform::Warp warp = transform::Warp::over(QRect(100, 60, 40, 40), moved, 0.0, 2);
    for (const bool mask : {false, true}) {
        SCOPED_TRACE(mask ? "its mask alone" : "the layer");
        if (mask) {
            setVisible(doc, id, true);
            ASSERT_TRUE(doc.addLayerMask(id));
            ASSERT_TRUE(doc.maskTarget());
        }
        setVisible(doc, id, false);
        EXPECT_EQ(TransformSession::beginTransform(doc, id, TransformMode::Resize, options()).error(), EditError::LayerHidden);
        EXPECT_EQ(TransformSession::beginMove(doc, id, options()).error(), EditError::LayerHidden);
        EXPECT_EQ(TransformSession::beginMoveLayers(doc, {id}, options()).error(), EditError::LayerHidden);
        EXPECT_EQ(doc.moveLayerExactly(id, transform::Turn::None, kStep).error(), EditError::LayerHidden);
        EXPECT_EQ(doc.transformLayer(id, moved, transform::Interpolation::Nearest).error(), EditError::LayerHidden);
        EXPECT_EQ(doc.warpLayer(id, warp, transform::Interpolation::Nearest).error(), EditError::LayerHidden);
    }
    doc.setMaskTarget(false);
    EXPECT_TRUE(doc.moveLayerExactly(id, transform::Turn::FlipHorizontal));
}

// One hidden layer among those chosen refuses them all, as a locked one does.
TEST(TransformSession, OneHiddenRefusesAll) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    const LayerId shown = doc.currentLayerId();
    const LayerId hidden = addPainted(doc, QRect(10, 10, 20, 20), Qt::blue);
    setVisible(doc, hidden, false);
    EXPECT_EQ(TransformSession::beginMoveLayers(doc, {shown, hidden}, options()).error(), EditError::LayerHidden);
    EXPECT_EQ(doc.moveLayersExactly({shown, hidden}, kStep).error(), EditError::LayerHidden);
    EXPECT_EQ(contentOf(doc, shown), QRect(100, 60, 40, 40));
}

// A layer shown inside a hidden folder can be painted on, so it can be moved and transformed too. The hidden folder itself can't.
TEST(TransformSession, HiddenFolderAsInPainting) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    const LayerId inside = doc.currentLayerId();
    const LayerId folder = doc.addFolder().value();
    ASSERT_TRUE(doc.moveLayer(inside, folder, 0));
    setVisible(doc, folder, false);
    ASSERT_TRUE(doc.paintTarget(inside));
    EXPECT_TRUE(TransformSession::beginMove(doc, inside, options()));
    EXPECT_TRUE(TransformSession::beginTransform(doc, inside, TransformMode::Resize, options()));
    EXPECT_EQ(TransformSession::beginMoveLayers(doc, {folder}, options()).error(), EditError::LayerHidden);
}

// A folder moved takes its own linked mask along, and that of a folder inside it, where its layers used to move out from under them.
// Unlinked ones stay, as a layer's does.
TEST(TransformSession, MovedFolderTakesItsMask) {
    for (const bool linked : {true, false}) {
        SCOPED_TRACE(linked ? "linked masks" : "unlinked masks");
        Document doc(kCanvas, Qt::white);
        redSquare(doc);
        const LayerId red = doc.currentLayerId();
        const LayerId inner = doc.addFolder().value();
        ASSERT_TRUE(doc.moveLayer(red, inner, 0));
        const LayerId outer = doc.addFolder().value();
        ASSERT_TRUE(doc.moveLayer(inner, outer, 0));
        const QRect shown(110, 70, 20, 20);
        for (const LayerId folder : {inner, outer}) {
            ASSERT_TRUE(doc.setSelection(selection::rectangle(doc.size(), QRectF(shown), false)));
            ASSERT_TRUE(doc.addLayerMask(folder));
            LayerProps props = doc.layer(folder)->props;
            props.maskLinked = linked;
            if (props != doc.layer(folder)->props)
                ASSERT_TRUE(doc.setLayerProps(folder, props));
        }
        doc.setMaskTarget(false);
        auto s = TransformSession::beginMoveLayers(doc, {outer}, options()).value();
        drag(*s, H::Inside, {120, 80}, QPointF(120, 80) + QPointF(kStep));
        const QImage preview = s->image().copy();
        ASSERT_TRUE(s->commit());
        EXPECT_EQ(doc.projection(), preview) << "the preview was the result";
        for (const LayerId folder : {inner, outer})
            EXPECT_EQ(doc.layer(folder)->mask->bounds(true), linked ? shown.translated(kStep) : shown);
        EXPECT_EQ(contentOf(doc, red), QRect(100, 60, 40, 40).translated(kStep));
    }
}

TEST(TransformSession, StartsUntouched) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    const int steps = doc.undoStack()->count();
    auto s = begin(doc, TransformMode::Resize);
    EXPECT_EQ(s->sourceBounds(), QRect(100, 60, 40, 40));
    EXPECT_TRUE(s->isIdentity());
    EXPECT_EQ(s->commit().error(), EditError::NoChange);
    drag(*s, H::Corner2, {140, 100}, {180, 140});
    EXPECT_FALSE(s->isIdentity());
    EXPECT_EQ(doc.undoStack()->count(), steps);
    EXPECT_EQ(alphaAt(doc, 170, 130), 0);
}

TEST(TransformSession, PreviewLeavesDocument) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    auto s = begin(doc, TransformMode::Resize);
    s->takeDirty();
    drag(*s, H::Corner2, {140, 100}, {180, 140});
    EXPECT_FALSE(s->takeDirty().isEmpty());
    EXPECT_EQ(s->image().pixelColor(170, 130), QColor(Qt::red));
    EXPECT_EQ(s->image().pixelColor(150, 70), QColor(Qt::red));
    EXPECT_EQ(doc.projection().pixelColor(170, 130), QColor(Qt::white));
    (*s).reset();
    EXPECT_TRUE(s->isIdentity());
    EXPECT_EQ(s->image().pixelColor(170, 130), QColor(Qt::white));
}

TEST(TransformSession, CommitIsOneStep) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    auto s = begin(doc, TransformMode::Resize);
    drag(*s, H::Corner2, {140, 100}, {180, 140});
    const int steps = doc.undoStack()->count();
    ASSERT_TRUE(s->commit());
    EXPECT_EQ(doc.undoStack()->count(), steps + 1);
    // The default Final quality, Bicubic, reaches past the quad (DocumentTransform.WholeLayerResizeIsOneUndoStep).
    EXPECT_EQ(doc.currentLayer()->pixels.contentBounds(true), QRect(100, 60, 80, 80).adjusted(-3, -3, 3, 3));
    EXPECT_EQ(alphaAt(doc, 170, 130), kChannelOne);
    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(doc.currentLayer()->pixels.contentBounds(true), QRect(100, 60, 40, 40));
}

TEST(TransformSession, ResizeKeepsOpposite) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    auto s = begin(doc, TransformMode::Resize);
    drag(*s, H::Corner2, {140, 100}, {200, 120});
    EXPECT_EQ(s->quad().corner[0], QPointF(100, 60));
    EXPECT_NEAR(s->quad().corner[2].x(), 200, 1e-9);
    EXPECT_NEAR(s->quad().corner[2].y(), 120, 1e-9);
    (*s).reset();
    drag(*s, H::Corner2, {140, 100}, {200, 120}, Qt::ShiftModifier);
    const QPointF size = s->quad().corner[2] - s->quad().corner[0];
    EXPECT_NEAR(size.x(), size.y(), 1e-9);
    EXPECT_NEAR(size.x(), 100, 1e-9);
    (*s).reset();
    drag(*s, H::Edge1, {140, 80}, {190, 90});
    EXPECT_NEAR(s->quad().corner[1].x(), 190, 1e-9);
    EXPECT_NEAR(s->quad().corner[2].y(), 100, 1e-9);
    (*s).reset();
    drag(*s, H::Corner0, {100, 60}, {160, 120});
    EXPECT_NEAR(s->quad().corner[0].x(), 160, 1e-9);
    EXPECT_NEAR(s->quad().corner[0].y(), 120, 1e-9);
    EXPECT_NEAR(s->quad().corner[2].x(), 140, 1e-9);
}

TEST(TransformSession, FreeformMovesACorner) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    auto s = begin(doc, TransformMode::Freeform);
    drag(*s, H::Corner1, {140, 60}, {170, 50});
    EXPECT_EQ(s->quad().corner[1], QPointF(170, 50));
    EXPECT_EQ(s->quad().corner[0], QPointF(100, 60));
    EXPECT_EQ(s->quad().corner[2], QPointF(140, 100));
    (*s).reset();
    drag(*s, H::Edge2, {120, 100}, {150, 130});
    EXPECT_NEAR(s->quad().corner[2].x(), 140, 1e-9);
    EXPECT_NEAR(s->quad().corner[2].y(), 130, 1e-9);
    EXPECT_NEAR(s->quad().corner[3].y(), 130, 1e-9);
}

TEST(TransformSession, DeformMovesEdgeCorners) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    auto s = begin(doc, TransformMode::Deform);
    drag(*s, H::Edge0, {120, 60}, {140, 50});
    EXPECT_EQ(s->quad().corner[0], QPointF(120, 50));
    EXPECT_EQ(s->quad().corner[1], QPointF(160, 50));
    EXPECT_EQ(s->quad().corner[2], QPointF(140, 100));
}

TEST(TransformSession, RotateAboutCentre) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    auto s = begin(doc, TransformMode::Rotate);
    const QPointF c(120, 80);
    drag(*s, H::Outside, {200, 80}, {120, 160});
    const QPointF p0 = s->quad().corner[0];
    EXPECT_NEAR(p0.x(), c.x() + 20, 1e-6);
    EXPECT_NEAR(p0.y(), c.y() - 20, 1e-6);
    (*s).reset();
    drag(*s, H::Outside, {200, 80}, {200, 80 + 40}, Qt::ShiftModifier);
    const QPointF d = s->quad().corner[1] - s->quad().corner[0];
    EXPECT_NEAR(std::atan2(d.y(), d.x()) * 180.0 / std::numbers::pi, 30.0, 1e-6);
}

TEST(TransformSession, DraggingInsideMovesInEveryMode) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    for (TransformMode mode : {TransformMode::Freeform, TransformMode::Resize, TransformMode::Deform, TransformMode::Rotate}) {
        auto s = begin(doc, mode);
        drag(*s, H::Inside, {120, 80}, {130, 95});
        EXPECT_EQ(s->quad().corner[0], QPointF(110, 75)) << transformModeName(mode).toStdString();
        EXPECT_EQ(s->quad().corner[2], QPointF(150, 115));
    }
}

TEST(TransformSession, HitTestFindsParts) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    auto s = begin(doc, TransformMode::Resize);
    EXPECT_EQ(s->hitTest({101, 61}, 1.0), H::Corner0);
    EXPECT_EQ(s->hitTest({139, 99}, 1.0), H::Corner2);
    EXPECT_EQ(s->hitTest({120, 61}, 1.0), H::Edge0);
    EXPECT_EQ(s->hitTest({139, 80}, 1.0), H::Edge1);
    EXPECT_EQ(s->hitTest({120, 80}, 1.0), H::Inside);
    EXPECT_EQ(s->hitTest({10, 10}, 1.0), H::Outside);
    EXPECT_EQ(s->hitTest({105, 64}, 0.1), H::Inside);
}

TEST(TransformSession, SelectionTravels) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    ASSERT_TRUE(doc.setSelection(selection::marquee(kCanvas, QPoint(100, 60), QPoint(119, 79))));
    auto s = begin(doc, TransformMode::Resize);
    EXPECT_EQ(s->sourceBounds(), QRect(100, 60, 20, 20));
    drag(*s, H::Inside, {110, 70}, {160, 70});
    ASSERT_TRUE(s->selection());
    EXPECT_EQ(s->selection()->bounds(true), QRect(150, 60, 20, 20));
    EXPECT_EQ(s->image().pixelColor(160, 70), QColor(Qt::red));
    EXPECT_EQ(s->image().pixelColor(110, 70), QColor(Qt::white));
    EXPECT_EQ(s->image().pixelColor(130, 90), QColor(Qt::red));
    ASSERT_TRUE(s->commit());
    EXPECT_EQ(doc.selection()->bounds(true), QRect(150, 60, 20, 20));
    EXPECT_EQ(alphaAt(doc, 160, 70), kChannelOne);
    EXPECT_EQ(alphaAt(doc, 110, 70), 0);
}

TEST(TransformSession, MoveSessionsMoveByWholePixels) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    auto made = TransformSession::beginMove(doc, doc.currentLayerId(), options());
    ASSERT_TRUE(made);
    const auto& s = made.value();
    EXPECT_EQ(s->kind(), TransformSession::Kind::Move);
    EXPECT_EQ(s->hitTest({5, 5}, 1.0), H::Inside);
    drag(*s, H::Inside, {110.2, 70.2}, {125.6, 64.9});
    EXPECT_EQ(s->offset(), QPoint(15, -5));
    EXPECT_EQ(s->image().pixelColor(120, 60), QColor(Qt::red));
    const int steps = doc.undoStack()->count();
    ASSERT_TRUE(s->commit());
    EXPECT_EQ(doc.undoStack()->count(), steps + 1);
    EXPECT_EQ(doc.currentLayer()->pixels.contentBounds(true), QRect(115, 55, 40, 40));
}

TEST(TransformSession, PerspectiveIsPassedToTheDocument) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    auto s = begin(doc, TransformMode::Freeform);
    drag(*s, H::Corner1, {140, 60}, {180, 70});
    s->setPerspective(1.0);
    EXPECT_EQ(s->perspective(), 1.0);
    ASSERT_TRUE(s->commit());
    EXPECT_FALSE(doc.currentLayer()->pixels.isEmpty());
    s->setPerspective(7.0);
    EXPECT_EQ(s->perspective(), 1.0);
}

// The preview recomposites many tiles on several threads; its picture must not share pixels with the document's (a
// shared QImage would be detached by every thread at once).
TEST(TransformSession, LargePreviewIsSafe) {
    Document doc(QSize(1500, 1200), Qt::white);
    doc.paintTarget(doc.currentLayerId()).value()->fill(QRect(100, 100, 1000, 800), Qt::red);
    doc.notifyPixelsChanged(doc.currentLayerId(), QRect(100, 100, 1000, 800));
    (void)doc.projection();
    auto s = TransformSession::beginTransform(doc, doc.currentLayerId(), TransformMode::Resize, options()).value();
    s->beginDrag(H::Corner2, {1100, 900});
    for (int i = 1; i <= 3; ++i) {
        s->dragTo(QPointF(1100 - i * 50, 900 - i * 40), {});
        const QImage& img = s->image();
        EXPECT_EQ(img.pixelColor(500, 400), QColor(Qt::red));
        EXPECT_EQ(img.pixelColor(1400, 1100), QColor(Qt::white));
    }
    EXPECT_EQ(doc.projection().pixelColor(1050, 850), QColor(Qt::red));
}

namespace {

// Two frames: frame 0 a smaller red square under where frame 1's (current) is. The onion skins, on by default, show frame 0
// under frame 1; once frame 1's square is moved away, where it was.
const QRect kUnder(100, 60, 20, 20);
const QPoint kInUnder(110, 70);

void twoFrames(Document& doc) {
    doc.paintTarget(doc.currentLayerId()).value()->fill(kUnder, Qt::red);
    doc.notifyPixelsChanged(doc.currentLayerId(), kUnder);
    ASSERT_TRUE(doc.newFrame());
    redSquare(doc);
}

// What the canvas shows at `at` with frame 1's square moved away.
QRgb onionAt(Document& doc, const QPoint& at) {
    auto s = TransformSession::beginMove(doc, doc.currentLayerId(), options()).value();
    drag(*s, H::Inside, {110, 70}, {170, 70});
    EXPECT_TRUE(s->commit());
    const QRgb shown = doc.displayImage().pixel(at);
    EXPECT_TRUE(doc.undo());
    return shown;
}

}

// A grabbed selection is previewed in the canvas's own picture: the onion skins stay round it while it is dragged, where it
// was among them.
TEST(TransformSession, GrabKeepsOnionSkins) {
    Document doc(kCanvas, Qt::white);
    twoFrames(doc);
    const QRgb onion = onionAt(doc, kInUnder);
    ASSERT_NE(onion, QColor(Qt::white).rgba()) << "frame 0's onion skin";
    ASSERT_TRUE(doc.setSelection(selection::marquee(kCanvas, QPoint(100, 60), QPoint(139, 99))));
    auto made = TransformSession::beginMove(doc, doc.currentLayerId(), options());
    ASSERT_TRUE(made);
    TransformSession& s = *made.value();
    drag(s, H::Inside, {110, 70}, {170, 70});
    EXPECT_EQ(s.image().pixel(kInUnder), onion);
    EXPECT_EQ(s.image().pixelColor(180, 80), QColor(Qt::red));
}

// The onion skins turned off while a grab is open: the preview loses them too, and keeps the moved pixels where they are.
TEST(TransformSession, OnionChangeReachesSession) {
    Document doc(kCanvas, Qt::white);
    twoFrames(doc);
    const QRgb onion = onionAt(doc, kInUnder);
    auto made = TransformSession::beginMove(doc, doc.currentLayerId(), options());
    ASSERT_TRUE(made);
    TransformSession& s = *made.value();
    drag(s, H::Inside, {110, 70}, {170, 70});
    EXPECT_FALSE(s.followUnderlay()) << "nothing changed yet";
    EXPECT_EQ(s.image().pixel(kInUnder), onion);
    TimelineView view = doc.animation().view;
    view.onionSkin = false;
    doc.setTimelineView(view);
    EXPECT_TRUE(s.followUnderlay());
    EXPECT_EQ(s.image().pixelColor(kInUnder), QColor(Qt::white));
    EXPECT_EQ(s.image().pixelColor(180, 80), QColor(Qt::red));
}

namespace {

// Frame 0 holds two painted layers and is duplicated: frame 1, current, holds copies of both, and frame 0's onion skin shows under
// it. Undoing the duplication takes both copies away and the onion skin with them.
std::vector<LayerId> duplicatedFrame(Document& doc) {
    redSquare(doc);
    EXPECT_TRUE(doc.addLayer());
    doc.paintTarget(doc.currentLayerId()).value()->fill(kUnder, Qt::blue);
    doc.notifyPixelsChanged(doc.currentLayerId(), kUnder);
    EXPECT_TRUE(doc.duplicateFrames({0}));
    std::vector<LayerId> copies;
    for (const LayerNode& n : doc.layers().root().children)
        copies.push_back(n.props.id);
    return copies;
}

}

// Undoing the New Frame that made the moved layer takes it away and changes the onion skins in one go. The canvas hears the
// onion skins first (Document::installState), and following them must not reach for the layer.
TEST(TransformSession, UndoneLayerIsNotFollowed) {
    Document doc(kCanvas, Qt::white);
    twoFrames(doc);
    auto s = TransformSession::beginMove(doc, doc.currentLayerId(), options()).value();
    drag(*s, H::Inside, {110, 70}, {170, 70});
    ASSERT_TRUE(doc.hasUnderlay()) << "frame 0's onion skin, which the undo takes away";
    EXPECT_TRUE(s->layersPresent());
    const quint64 key = doc.underlayKey();
    ASSERT_TRUE(doc.undo());
    ASSERT_NE(doc.underlayKey(), key);
    EXPECT_FALSE(s->followUnderlay());
    EXPECT_FALSE(s->layersPresent());
}

TEST(TransformSession, UndoneTransformNotFollowed) {
    Document doc(kCanvas, Qt::white);
    twoFrames(doc);
    auto s = begin(doc, TransformMode::Resize);
    drag(*s, H::Corner2, {140, 100}, {180, 140});
    ASSERT_TRUE(doc.hasUnderlay());
    ASSERT_TRUE(doc.undo());
    EXPECT_FALSE(s->followUnderlay());
    EXPECT_FALSE(s->layersPresent());
}

// Several layers moved together, every one of them taken away by the undo.
TEST(TransformSession, UndoneLayersAreNotFollowed) {
    Document doc(kCanvas, Qt::white);
    const std::vector<LayerId> copies = duplicatedFrame(doc);
    ASSERT_EQ(copies.size(), 2u);
    auto s = TransformSession::beginMoveLayers(doc, copies, options()).value();
    drag(*s, H::Inside, {110, 70}, {170, 70});
    ASSERT_TRUE(doc.hasUnderlay());
    ASSERT_TRUE(doc.undo());
    EXPECT_FALSE(s->followUnderlay());
    EXPECT_FALSE(s->layersPresent());
}

// Layers moved together have no one layer of the session's own: the onion skins turned off still reach their preview.
TEST(TransformSession, MovedLayersFollowOnions) {
    Document doc(kCanvas, Qt::white);
    const std::vector<LayerId> copies = duplicatedFrame(doc);
    auto s = TransformSession::beginMoveLayers(doc, copies, options()).value();
    drag(*s, H::Inside, {110, 70}, {170, 70});
    EXPECT_TRUE(s->layersPresent());
    TimelineView view = doc.animation().view;
    view.onionSkin = false;
    doc.setTimelineView(view);
    EXPECT_TRUE(s->followUnderlay());
    EXPECT_EQ(s->image().pixelColor(180, 80), QColor(Qt::red));
}

// A mask moved alone, on a layer the undo takes away.
TEST(TransformSession, UndoneMaskIsNotFollowed) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    ASSERT_TRUE(doc.addLayerMask(doc.currentLayerId()));
    ASSERT_TRUE(doc.duplicateFrames({0}));
    doc.setMaskTarget(true);
    ASSERT_TRUE(doc.maskTarget());
    auto s = TransformSession::beginMove(doc, doc.currentLayerId(), options()).value();
    drag(*s, H::Inside, {110, 70}, {170, 70});
    ASSERT_TRUE(doc.hasUnderlay());
    ASSERT_TRUE(doc.undo());
    EXPECT_FALSE(s->followUnderlay());
    EXPECT_FALSE(s->layersPresent());
}

// The mask alone taken away, its layer kept: a session moving the mask has nothing left to move.
TEST(TransformSession, UndoneMaskAloneIsGone) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    ASSERT_TRUE(doc.addLayerMask(doc.currentLayerId()));
    ASSERT_TRUE(doc.maskTarget());
    auto s = TransformSession::beginMove(doc, doc.currentLayerId(), options()).value();
    drag(*s, H::Inside, {110, 70}, {170, 70});
    EXPECT_TRUE(s->layersPresent());
    ASSERT_TRUE(doc.undo());
    ASSERT_NE(doc.currentLayer(), nullptr);
    EXPECT_FALSE(s->layersPresent());
    EXPECT_FALSE(s->followUnderlay());
}

// Redoing a Delete Frame takes the moved layer away as undoing a New Frame does.
TEST(TransformSession, RedoneDeleteIsNotFollowed) {
    Document doc(kCanvas, Qt::white);
    twoFrames(doc);
    ASSERT_TRUE(doc.deleteFrames({1}));
    ASSERT_TRUE(doc.undo());
    ASSERT_EQ(doc.currentFrame(), 1);
    auto s = TransformSession::beginMove(doc, doc.currentLayerId(), options()).value();
    drag(*s, H::Inside, {110, 70}, {170, 70});
    ASSERT_TRUE(doc.hasUnderlay());
    ASSERT_TRUE(doc.redo());
    EXPECT_FALSE(s->followUnderlay());
    EXPECT_FALSE(s->layersPresent());
}

// What the session reports changed covers the smooth qualities' soft edge past the quad, so none of it is left undrawn.
TEST(TransformSession, DirtyCoversTheSoftEdge) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    MarqueeOptions o = options();
    o.final = o.preview = o.dragging = transform::Interpolation::Lanczos3;
    auto s = TransformSession::beginTransform(doc, doc.currentLayerId(), TransformMode::Resize, o).value();
    (void)s->takeDirty();
    drag(*s, H::Corner2, {140, 100}, {220, 180});
    const QRect dirty = s->takeDirty();
    QRect painted;  // where the picture isn't the white canvas
    const QImage& shown = s->image();
    for (int y = 0; y < shown.height(); ++y)
        for (int x = 0; x < shown.width(); ++x)
            if (shown.pixelColor(x, y) != QColor(Qt::white))
                painted |= QRect(x, y, 1, 1);
    EXPECT_FALSE(QRect(100, 60, 120, 120).contains(painted)) << "the soft edge reaches past the quad";
    EXPECT_TRUE(dirty.contains(painted));
}

// Dragged from inside, a transform's box moves by whole pixels, as a Move: the smooth qualities would soften a layer slid by a
// fraction of a pixel, and with nothing else changed the result is the layer moved exactly.
TEST(TransformSession, InsideDragMovesWholePixels) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    doc.paintTarget(doc.currentLayerId()).value()->fill(QRect(110, 70, 7, 3), Qt::blue);
    const TiledImage before = doc.currentLayer()->pixels;
    auto s = begin(doc, TransformMode::Freeform);
    drag(*s, H::Inside, {120, 80}, {133.4, 85.6});
    EXPECT_EQ(s->quad().corner[0], QPointF(113, 66));
    ASSERT_TRUE(s->commit());
    const TiledImage moved = transform::moveExactly(before, QRect(100, 60, 40, 40), transform::Turn::None, QPoint(13, 6));
    for (int y = 0; y < kCanvas.height(); ++y)
        for (int x = 0; x < kCanvas.width(); ++x)
            ASSERT_EQ(doc.currentLayer()->pixels.pixel(x, y), moved.pixel(x, y)) << x << "," << y;
}

// A Deform corner pulled past the diagonal: the box is a dart, carried without Perspective, so the session's picture and the area it
// reports changed are those at Perspective 0.
TEST(TransformSession, DartTakesNoPerspective) {
    QImage shown[2];
    QRect covered[2];
    for (const int i : {0, 1}) {
        Document doc(kCanvas, Qt::white);
        redSquare(doc);
        MarqueeOptions o = options();
        o.perspective = 100 * i;
        auto s = TransformSession::beginTransform(doc, doc.currentLayerId(), TransformMode::Deform, o).value();
        drag(*s, H::Corner3, {100, 100}, {130, 70});  // the bottom-left corner past the top-left to bottom-right diagonal
        ASSERT_FALSE(transform::isConvex(s->quad()));
        shown[i] = s->image();
        covered[i] = s->coveredArea();
    }
    EXPECT_EQ(shown[1], shown[0]);
    EXPECT_EQ(covered[1], covered[0]);
}

namespace {

void warpDrag(TransformSession& s, QPointF from, QPointF to) {
    s.beginWarpDrag(s.warpHitTest(from, 1.0), from);
    s.dragTo(to, {});
    s.endDrag();
}

}

// Warp starts with its grid evenly over the box, three cells a side unless chosen, and nothing changed.
TEST(TransformSession, WarpStartsAsTheBox) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    auto s = begin(doc, TransformMode::Warp);
    EXPECT_TRUE(s->warping());
    EXPECT_EQ(s->warp().cells, 3);
    EXPECT_EQ(s->warp(), transform::Warp::over(QRect(100, 60, 40, 40), Quad::of(QRectF(100, 60, 40, 40)), 0.0, 3));
    EXPECT_TRUE(s->isIdentity());
    EXPECT_EQ(s->commit().error(), EditError::NoChange);
}

// Dragging a point moves it alone, and the picture with it.
TEST(TransformSession, WarpPointDragMovesIt) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    auto s = begin(doc, TransformMode::Warp);
    const transform::Warp before = s->warp();
    const QPointF point = before.at(3, 3);  // the bottom-right corner, (140, 100)
    EXPECT_EQ(s->warpHitTest(point + QPointF(3, -2), 1.0).kind, TransformSession::WarpHit::Kind::Point);
    warpDrag(*s, point + QPointF(3, -2), point + QPointF(43, 38));
    for (std::size_t i = 0; i < before.point.size(); ++i)
        EXPECT_EQ(s->warp().point[i], before.point[i] + (i == before.point.size() - 1 ? QPointF(40, 40) : QPointF())) << i;
    EXPECT_EQ(s->quad().corner[2], QPointF(180, 140));
    EXPECT_EQ(s->image().pixelColor(170, 130), QColor(Qt::red));
}

// Dragging inside a cell moves its four corners together and nothing else.
TEST(TransformSession, WarpCellDragMovesFour) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    auto s = begin(doc, TransformMode::Warp);
    const transform::Warp before = s->warp();
    const QPointF centre(120, 80);  // inside the middle cell, away from its points
    const TransformSession::WarpHit hit = s->warpHitTest(centre, 1.0);
    ASSERT_EQ(hit.kind, TransformSession::WarpHit::Kind::Cell);
    EXPECT_EQ(hit.index, 4);
    warpDrag(*s, centre, centre + QPointF(6, -4));
    for (int j = 0; j <= 3; ++j)
        for (int i = 0; i <= 3; ++i) {
            const bool corner = (i == 1 || i == 2) && (j == 1 || j == 2);
            EXPECT_EQ(s->warp().at(i, j), before.at(i, j) + (corner ? QPointF(6, -4) : QPointF())) << i << "," << j;
        }
    EXPECT_EQ(s->warpHitTest(QPointF(10, 10), 1.0).kind, TransformSession::WarpHit::Kind::None);
}

// A grid of one cell moves whole by a cell drag, by whole pixels as an inside drag does, so the picture isn't softened.
TEST(TransformSession, WarpOneCellMovesWhole) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    MarqueeOptions o = options();
    o.warpCells = 1;
    auto s = TransformSession::beginTransform(doc, doc.currentLayerId(), TransformMode::Warp, o).value();
    warpDrag(*s, {120, 80}, {133.4, 85.6});
    EXPECT_EQ(s->warp().corners(), Quad::of(QRectF(113, 66, 40, 40)));
}

// Changing the grid's cells lays a fresh grid of that many over the box.
TEST(TransformSession, WarpGridChangeStartsFresh) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    auto s = begin(doc, TransformMode::Warp);
    warpDrag(*s, {140, 100}, {170, 120});
    ASSERT_FALSE(s->isIdentity());
    MarqueeOptions o = options();
    o.warpCells = 5;
    s->setOptions(o);
    EXPECT_EQ(s->warp().cells, 5);
    EXPECT_TRUE(s->isIdentity());
    EXPECT_EQ(s->image().pixelColor(165, 115), QColor(Qt::white));
}

// Choosing Warp after another mode lays the grid over the box as it is; leaving it keeps the grid's corners.
TEST(TransformSession, WarpFollowsTheBox) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    auto s = begin(doc, TransformMode::Resize);
    drag(*s, H::Corner2, {140, 100}, {180, 140});
    s->setMode(TransformMode::Warp);
    EXPECT_EQ(s->warp().corners(), Quad::of(QRectF(100, 60, 80, 80)));
    EXPECT_EQ(s->warp().at(1, 1), QPointF(100 + 80 / 3.0, 60 + 80 / 3.0));
    warpDrag(*s, {180, 140}, {200, 150});
    s->setMode(TransformMode::Deform);
    EXPECT_EQ(s->quad().corner[2], QPointF(200, 150));
}

// The warp is applied as one undo step, in the Final quality, and undone whole.
TEST(TransformSession, WarpCommitIsOneStep) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    auto s = begin(doc, TransformMode::Warp);
    warpDrag(*s, {140, 100}, {180, 140});
    const int steps = doc.undoStack()->count();
    ASSERT_TRUE(s->commit());
    EXPECT_EQ(doc.undoStack()->count(), steps + 1);
    EXPECT_EQ(alphaAt(doc, 170, 130), kChannelOne);
    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(doc.currentLayer()->pixels.contentBounds(true), QRect(100, 60, 40, 40));
}

// A selection is carried by the warp with the pixels.
TEST(TransformSession, WarpCarriesTheSelection) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    ASSERT_TRUE(doc.setSelection(selection::marquee(kCanvas, QPoint(100, 60), QPoint(139, 99))));
    auto s = begin(doc, TransformMode::Warp);
    warpDrag(*s, {140, 100}, {180, 140});
    ASSERT_TRUE(s->selection());
    EXPECT_EQ(s->selection()->at(170, 130), SelectionMask::kOne);
    ASSERT_TRUE(s->commit());
    ASSERT_TRUE(doc.selection());
    EXPECT_EQ(doc.selection()->at(170, 130), SelectionMask::kOne);
}

// ---- Transform on a folder: every layer inside it carried by one shape, worked out from the box round them all.

namespace {

// A folder holding a red square, a folder with a blue one, and a green one, over nothing else.
struct FolderCase {
    Document doc{kCanvas, Qt::white};
    LayerId red = doc.currentLayerId();
    LayerId blue = addPainted(doc, QRect(150, 100, 30, 30), Qt::blue);
    LayerId green = addPainted(doc, QRect(90, 50, 10, 10), Qt::green);
    LayerId inner = doc.addFolder().value();
    LayerId folder = doc.addFolder().value();
    const QRect box{QPoint(90, 50), QPoint(179, 129)};

    FolderCase() {
        doc.paintTarget(red).value()->fill(QRect(100, 60, 40, 40), Qt::red);
        doc.notifyPixelsChanged(red, QRect(100, 60, 40, 40));
        EXPECT_TRUE(doc.moveLayer(blue, inner, 0));
        EXPECT_TRUE(doc.moveLayers({red, inner, green}, folder, 0));
        doc.setCurrentLayer(folder);
    }
    std::vector<LayerId> layers() const { return {red, blue, green}; }
};

// The box of the open session reshaped a little, as each mode does it.
void reshape(TransformSession& s) {
    const QPointF corner = s.quad().corner[2];
    if (s.warping()) {
        s.beginWarpDrag(s.warpHitTest(corner, 1.0), corner);
        s.dragTo(corner + QPointF(20, 14), {});
        s.endDrag();
    } else if (s.mode() == TransformMode::Rotate) {
        drag(s, H::Outside, corner + QPointF(30, 0), corner + QPointF(20, 30));
    } else {
        drag(s, H::Corner2, corner, corner + QPointF(20, 14));
    }
}

}

// In every mode each layer inside, at any depth, lands where the shape carries it, in one undo step, and the
// preview is the result.
TEST(TransformSession, FolderCarriesEveryLayer) {
    for (const TransformMode mode :
         {TransformMode::Resize, TransformMode::Rotate, TransformMode::Freeform, TransformMode::Deform, TransformMode::Warp}) {
        SCOPED_TRACE(int(mode));
        FolderCase c;
        std::vector<TiledImage> before;
        for (const LayerId id : c.layers())
            before.push_back(c.doc.layer(id)->pixels);
        const int steps = c.doc.undoStack()->count();
        auto s = begin(c.doc, mode);
        EXPECT_EQ(s->sourceBounds(), c.box);
        reshape(*s);
        ASSERT_FALSE(s->isIdentity());
        const QImage preview = s->image().copy();
        const Quad quad = s->quad();
        const transform::Warp warp = s->warp();
        const auto quality = s->options().final;
        ASSERT_TRUE(s->commit());
        EXPECT_EQ(c.doc.undoStack()->count(), steps + 1);
        EXPECT_EQ(c.doc.projection(), preview);
        for (std::size_t i = 0; i < before.size(); ++i) {
            const TiledImage expected = mode == TransformMode::Warp ? transform::resample(before[i], c.box, warp, quality)
                                                                    : transform::resample(before[i], c.box, quad, quality);
            EXPECT_EQ(c.doc.layer(c.layers()[i])->pixels.toImage(c.doc.rect()), expected.toImage(c.doc.rect())) << "layer " << i;
        }
        ASSERT_TRUE(c.doc.undo());
        for (std::size_t i = 0; i < before.size(); ++i)
            EXPECT_EQ(c.doc.layer(c.layers()[i])->pixels.tiles(), before[i].tiles()) << "undone, layer " << i;
    }
}

// Slid by whole pixels, a folder transformed is the folder moved: the layers, their linked masks, the unlinked one that stays, and
// the folders' own masks.
TEST(TransformSession, FolderSlidIsFolderMoved) {
    for (const bool linked : {true, false}) {
        SCOPED_TRACE(linked ? "linked masks" : "unlinked masks");
        QImage shown[2];
        for (const bool move : {false, true}) {
            FolderCase c;
            for (const LayerId id : {c.red, c.inner, c.folder}) {
                ASSERT_TRUE(c.doc.setSelection(selection::rectangle(c.doc.size(), QRectF(110, 70, 60, 45), false)));
                ASSERT_TRUE(c.doc.addLayerMask(id));
                LayerProps props = c.doc.layer(id)->props;
                props.maskLinked = linked;
                (void)c.doc.setLayerProps(id, props);
            }
            c.doc.setCurrentLayer(c.folder);
            c.doc.setMaskTarget(false);
            auto s = move ? TransformSession::beginMoveLayers(c.doc, {c.folder}, options()).value() : begin(c.doc, TransformMode::Resize);
            drag(*s, H::Inside, {120, 80}, QPointF(120, 80) + QPointF(kStep));
            const QImage preview = s->image().copy();
            ASSERT_TRUE(s->commit());
            shown[move] = c.doc.projection().copy();
            EXPECT_EQ(preview, shown[move]);
            // The masks show (110, 70) to (170, 115), and the red square starts at (120, 70) now.
            EXPECT_EQ(shown[move].pixelColor(121, 71), linked ? QColor(Qt::white) : QColor(Qt::red));
            EXPECT_EQ(shown[move].pixelColor(QPoint(111, 71) + kStep), QColor(Qt::red));
            EXPECT_EQ(shown[move].pixelColor(QPoint(168, 113) + kStep), linked ? QColor(Qt::blue) : QColor(Qt::white))
                << "the folders' masks went along, or stayed";
        }
        EXPECT_EQ(shown[0], shown[1]);
    }
}

// The selection neither limits a folder's transform nor goes with it, as when a folder is moved.
TEST(TransformSession, FolderIgnoresSelection) {
    FolderCase c;
    ASSERT_TRUE(c.doc.setSelection(selection::rectangle(c.doc.size(), QRectF(0, 0, 20, 20), false)));
    const SelectionMask selected = *c.doc.selection();
    auto s = begin(c.doc, TransformMode::Resize);
    EXPECT_FALSE(s->liftsNoPixels());
    EXPECT_EQ(s->sourceBounds(), c.box);
    drag(*s, H::Inside, {120, 80}, QPointF(120, 80) + QPointF(kStep));
    ASSERT_TRUE(s->selection());
    EXPECT_EQ(*s->selection(), selected);
    ASSERT_TRUE(s->commit());
    EXPECT_EQ(contentOf(c.doc, c.red), QRect(100, 60, 40, 40).translated(kStep));
    EXPECT_EQ(*c.doc.selection(), selected);
}

// A locked layer inside refuses the folder, as when it is moved; a text layer inside too, as Transform refuses one alone.
TEST(TransformSession, FolderRefusals) {
    const auto why = [](Document& doc, LayerId id) {
        return TransformSession::beginTransform(doc, id, TransformMode::Resize, options()).error();
    };
    FolderCase locked;
    LayerProps props = locked.doc.layer(locked.blue)->props;
    props.locked = true;
    ASSERT_TRUE(locked.doc.setLayerProps(locked.blue, props));
    EXPECT_EQ(why(locked.doc, locked.folder), EditError::LayerLocked);
    EXPECT_EQ(TransformSession::beginMoveLayers(locked.doc, {locked.folder}, options()).error(), EditError::LayerLocked);

    FolderCase text;
    const LayerId line = text.doc.addTextLayer(TextContent{}).value();
    ASSERT_TRUE(text.doc.moveLayer(line, text.inner, 0));
    EXPECT_EQ(why(text.doc, text.folder), EditError::NotForThisLayer);

    FolderCase hidden;
    setVisible(hidden.doc, hidden.folder, false);
    EXPECT_EQ(why(hidden.doc, hidden.folder), EditError::LayerHidden);
}

// A hidden layer isn't transformed, and so neither is a folder with one inside: a layer at its top or in a folder inside it, or a hidden
// folder. It's refused before a locked or a text layer inside is.
TEST(TransformSession, FolderHoldingHiddenRefused) {
    for (const LayerId FolderCase::* const which : {&FolderCase::red, &FolderCase::blue, &FolderCase::inner}) {
        FolderCase c;
        const LayerId hidden = c.*which;
        SCOPED_TRACE(qPrintable(c.doc.layer(hidden)->props.name));
        const Quad moved = Quad::of(QRectF(c.box.translated(kStep)));
        const transform::Warp warp = transform::Warp::over(c.box, moved, 0.0, 2);
        LayerProps locked = c.doc.layer(c.green)->props;
        locked.locked = true;
        ASSERT_TRUE(c.doc.setLayerProps(c.green, locked));
        setVisible(c.doc, hidden, false);
        EXPECT_EQ(TransformSession::beginTransform(c.doc, c.folder, TransformMode::Resize, options()).error(),
                  EditError::HiddenInTransformedFolder);
        EXPECT_EQ(c.doc.transformLayer(c.folder, moved, transform::Interpolation::Nearest).error(), EditError::HiddenInTransformedFolder);
        EXPECT_EQ(c.doc.warpLayer(c.folder, warp, transform::Interpolation::Nearest).error(), EditError::HiddenInTransformedFolder);
        setVisible(c.doc, c.folder, false);
        EXPECT_EQ(TransformSession::beginTransform(c.doc, c.folder, TransformMode::Resize, options()).error(), EditError::LayerHidden)
            << "the chosen folder hidden itself";
    }
}

// Such a folder isn't moved either, by the Move tool or the arrow keys' nudge, and one among several chosen refuses them all. Its own
// mask, moved alone, moves no hidden layer.
TEST(TransformSession, MoveRefusesHiddenInFolder) {
    for (const LayerId FolderCase::* const which : {&FolderCase::red, &FolderCase::blue, &FolderCase::inner}) {
        FolderCase c;
        const LayerId hidden = c.*which;
        SCOPED_TRACE(qPrintable(c.doc.layer(hidden)->props.name));
        const LayerId other = addPainted(c.doc, QRect(10, 10, 20, 20), Qt::black);
        ASSERT_TRUE(c.doc.moveLayer(other, kNoLayer, 0));
        setVisible(c.doc, hidden, false);
        for (const std::vector<LayerId>& chosen : {std::vector<LayerId>{c.folder}, std::vector<LayerId>{other, c.folder}}) {
            EXPECT_EQ(TransformSession::beginMoveLayers(c.doc, chosen, options()).error(), EditError::HiddenInMovedFolder);
            EXPECT_EQ(c.doc.moveLayersExactly(chosen, kStep).error(), EditError::HiddenInMovedFolder);
        }
        EXPECT_EQ(c.doc.moveLayerExactly(c.folder, transform::Turn::None, kStep).error(), EditError::HiddenInMovedFolder);
        EXPECT_EQ(contentOf(c.doc, other), QRect(10, 10, 20, 20));
        EXPECT_EQ(contentOf(c.doc, c.red), QRect(100, 60, 40, 40));

        c.doc.setCurrentLayer(c.folder);
        ASSERT_TRUE(c.doc.addLayerMask(c.folder));
        ASSERT_TRUE(c.doc.maskTarget());
        EXPECT_TRUE(TransformSession::beginMove(c.doc, c.folder, options()));
        EXPECT_TRUE(TransformSession::beginTransform(c.doc, c.folder, TransformMode::Resize, options()));
        EXPECT_TRUE(c.doc.moveLayerExactly(c.folder, transform::Turn::None, kStep));
    }
}

// The arrow keys' nudge moves a folder's layers as the Move tool does; the flips and turns still refuse a folder.
TEST(TransformSession, NudgeMovesFolder) {
    FolderCase c;
    ASSERT_TRUE(c.doc.moveLayerExactly(c.folder, transform::Turn::None, kStep));
    EXPECT_EQ(contentOf(c.doc, c.red), QRect(100, 60, 40, 40).translated(kStep));
    EXPECT_EQ(contentOf(c.doc, c.blue), QRect(150, 100, 30, 30).translated(kStep));
    EXPECT_EQ(c.doc.moveLayerExactly(c.folder, transform::Turn::FlipHorizontal).error(), EditError::NotARasterLayer);
}
