#include "core/animation/FrameLayers.h"
#include "core/document/Document.h"

#include <gtest/gtest.h>

using namespace doodlebold;

namespace {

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

QRgb shown(Document& doc, int x, int y) {
    return doc.projection().pixel(x, y);
}

const FrameHandle& handleOf(const Document& doc, int frame) {
    return doc.animation().track()->frames[static_cast<std::size_t>(frame)].layers;
}

QColor pixelOf(const FrameHandle& handle, int x, int y) {
    const FrameLease nodes = handle->read();
    const std::array<Channel, 4> v = nodes->front().pixels.pixel(x, y);
    return QColor::fromRgba64(v[0], v[1], v[2], v[3]);
}

// Two frames: the first red at the top left, the second blue there; the playhead on the first.
void twoFrames(Document& doc) {
    paint(doc, QRect(0, 0, 10, 10), Qt::red);
    ASSERT_TRUE(doc.newFrame());
    paint(doc, QRect(0, 0, 10, 10), Qt::blue);
    ASSERT_TRUE(doc.goToFrame(0));
}

}

TEST(FrameLayers, AFrameInTheStackHasNoHandleAndOneAwayHasOne) {
    Document doc(QSize(64, 64), Qt::white);
    twoFrames(doc);
    EXPECT_FALSE(handleOf(doc, 0));
    ASSERT_TRUE(handleOf(doc, 1));
    EXPECT_EQ(handleOf(doc, 1)->nodeCount(), 1);
    EXPECT_TRUE(handleOf(doc, 1)->hasDrawing());
}

TEST(FrameLayers, LookingAtAFrameAndLeavingItKeepsItsHandle) {
    Document doc(QSize(64, 64), Qt::white);
    twoFrames(doc);
    const FrameHandle away = handleOf(doc, 1);
    ASSERT_TRUE(doc.goToFrame(1));
    EXPECT_EQ(shown(doc, 5, 5), QColor(Qt::blue).rgba());
    ASSERT_TRUE(doc.goToFrame(0));
    EXPECT_EQ(handleOf(doc, 1), away);  // nothing painted: the same handle, nothing made again
}

TEST(FrameLayers, PaintingAFrameMakesANewHandleAndLeavesTheOldOneAsItWas) {
    Document doc(QSize(64, 64), Qt::white);
    twoFrames(doc);
    const FrameHandle before = handleOf(doc, 1);
    ASSERT_TRUE(doc.goToFrame(1));
    paint(doc, QRect(0, 0, 10, 10), Qt::green);
    ASSERT_TRUE(doc.goToFrame(0));
    ASSERT_TRUE(handleOf(doc, 1));
    EXPECT_NE(handleOf(doc, 1), before);
    EXPECT_EQ(pixelOf(before, 5, 5), QColor(Qt::blue));  // never written in place
    EXPECT_EQ(pixelOf(handleOf(doc, 1), 5, 5), QColor(Qt::green));
}

TEST(FrameLayers, KnowsItsLayersWithoutReadingThem) {
    LayerStack stack(QSize(64, 64));
    LayerNode folder;
    folder.props.kind = LayerKind::Folder;
    folder.props.id = stack.allocateId();
    LayerNode inside = stack.makeRaster(QStringLiteral("inside"));
    const LayerId insideId = inside.props.id;
    folder.children.push_back(std::move(inside));
    FrameNodes nodes;
    nodes.push_back(std::move(folder));
    const FrameHandle handle = FrameLayers::make(std::move(nodes));
    ASSERT_TRUE(handle);
    EXPECT_TRUE(handle->holds(insideId));
    EXPECT_FALSE(handle->holds(stack.allocateId()));
    EXPECT_EQ(handle->nodeCount(), 2);
    EXPECT_FALSE(handle->hasDrawing());
    EXPECT_FALSE(FrameLayers::make({}));  // no layers: no handle
}

TEST(FrameLayers, UndoAndRedoAcrossFramesBringBackWhatEachFrameHad) {
    Document doc(QSize(64, 64), Qt::white);
    twoFrames(doc);
    ASSERT_TRUE(doc.goToFrame(1));
    paint(doc, QRect(0, 0, 10, 10), Qt::green);
    ASSERT_TRUE(doc.setFrameHold(1, 3));  // a step of the whole state, taken with the green frame at the playhead
    ASSERT_TRUE(doc.goToFrame(0));
    ASSERT_TRUE(doc.undo());  // the hold
    EXPECT_EQ(doc.animation().holdOf(1), 1);
    ASSERT_TRUE(doc.undo());  // the green, on the frame that has left the stack: the playhead goes back to it
    EXPECT_EQ(doc.currentFrame(), 1);
    EXPECT_EQ(shown(doc, 5, 5), QColor(Qt::blue).rgba());
    ASSERT_TRUE(doc.redo());
    ASSERT_TRUE(doc.redo());
    EXPECT_EQ(doc.animation().holdOf(1), 3);
    EXPECT_EQ(shown(doc, 5, 5), QColor(Qt::green).rgba());
    ASSERT_TRUE(doc.goToFrame(0));
    EXPECT_EQ(shown(doc, 5, 5), QColor(Qt::red).rgba());
}
