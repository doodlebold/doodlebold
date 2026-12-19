#include "core/document/Document.h"
#include "core/paint/StrokeController.h"

#include <gtest/gtest.h>

using namespace doodlebold;

// Undo and redo put back the selection each edit was made with. A Deselect straight after an edit is undone and redone with it;
// every other selection change is a step of its own (decided 2026-12-18).
namespace {

const QSize kCanvas(160, 120);
const QRect kFirstArea(40, 20, 60, 60);
const QRect kSecondArea(100, 40, 40, 40);

// A mouse, so the stroke is at full pressure: the Brush starts with Blur Pressure, below which it only moves paint.
InputSample at(double x, double y) {
    InputSample s;
    s.pos = QPointF(x, y);
    s.kind = PointerKind::Mouse;
    return s;
}

SelectionMask rect(const QRect& r) {
    return selection::rectangle(kCanvas, QRectF(r), false);
}

// A Pencil stroke across the whole canvas's width at height y.
void stroke(Document& doc, double y) {
    StrokeController sc(&doc);
    const BrushSettings st = defaultSettings(ToolType::Pencil);
    ASSERT_TRUE(sc.begin(at(0, y), QColor(200, 30, 30), st));
    sc.add(at(kCanvas.width() / 2.0, y));
    sc.add(at(kCanvas.width(), y));
    sc.finish();
}

bool selects(const Document& doc, const QRect& r) {
    return doc.selection() && *doc.selection() == rect(r);
}

int alphaAt(const Document& doc, int x, int y) {
    return doc.currentLayer()->pixels.pixel(x, y)[3];
}

}

// "Select, paint inside, deselect, undo": the paint is gone and the selection is back.
TEST(SelectionUndo, PaintDeselectUndo) {
    Document doc(kCanvas, Qt::white);
    ASSERT_TRUE(doc.setSelection(rect(kFirstArea)));
    stroke(doc, 50);
    ASSERT_GT(alphaAt(doc, 70, 50), 0);
    ASSERT_TRUE(doc.deselect());
    ASSERT_TRUE(doc.undo());
    EXPECT_TRUE(selects(doc, kFirstArea)) << "the selection the stroke was made with";
    EXPECT_EQ(alphaAt(doc, 70, 50), 0) << "the stroke is undone";
}

TEST(SelectionUndo, FillUndoRedoKeepsSelection) {
    Document doc(kCanvas, Qt::white);
    ASSERT_TRUE(doc.setSelection(rect(kFirstArea)));
    ASSERT_TRUE(doc.fillLayer(doc.currentLayerId(), Qt::red));
    ASSERT_TRUE(doc.undo());
    EXPECT_TRUE(doc.currentLayer()->pixels.isEmpty());
    EXPECT_TRUE(selects(doc, kFirstArea));
    ASSERT_TRUE(doc.redo());
    EXPECT_GT(alphaAt(doc, 50, 30), 0);
    EXPECT_TRUE(selects(doc, kFirstArea));
}

// The Bucket fills through an area of its own in place of the selection; neither its undo nor its redo leaves that area selected.
TEST(SelectionUndo, BucketUndoRedoKeepsSelection) {
    Document doc(kCanvas, Qt::white);
    ASSERT_TRUE(doc.setSelection(rect(kFirstArea)));
    ASSERT_TRUE(doc.fillArea(doc.currentLayerId(), Qt::red, rect(QRect(50, 30, 10, 10))));
    EXPECT_TRUE(selects(doc, kFirstArea));
    ASSERT_TRUE(doc.undo());
    EXPECT_TRUE(selects(doc, kFirstArea));
    ASSERT_TRUE(doc.redo());
    EXPECT_TRUE(selects(doc, kFirstArea));
}

// Moving the selected pixels takes the selection with them; undo puts both back, redo moves both again.
TEST(SelectionUndo, UndoMoveRestoresSelection) {
    Document doc(kCanvas, Qt::white);
    ASSERT_TRUE(doc.fillLayer(doc.currentLayerId(), Qt::red));
    ASSERT_TRUE(doc.setSelection(rect(kFirstArea)));
    const QPoint offset(20, 10);
    ASSERT_TRUE(doc.moveLayerExactly(doc.currentLayerId(), transform::Turn::None, offset));
    ASSERT_TRUE(selects(doc, kFirstArea.translated(offset)));
    ASSERT_TRUE(doc.undo());
    EXPECT_TRUE(selects(doc, kFirstArea));
    EXPECT_GT(alphaAt(doc, kFirstArea.left(), kFirstArea.top()), 0) << "the moved pixels are back where they were";
    ASSERT_TRUE(doc.redo());
    EXPECT_TRUE(selects(doc, kFirstArea.translated(offset)));
}

// Select A, paint, select B, paint: the change to B is a step of its own, between the two strokes.
TEST(SelectionUndo, UndoPastSelectionChange) {
    Document doc(kCanvas, Qt::white);
    ASSERT_TRUE(doc.setSelection(rect(kFirstArea)));
    stroke(doc, 30);
    ASSERT_TRUE(doc.setSelection(rect(kSecondArea)));
    stroke(doc, 60);
    ASSERT_GT(alphaAt(doc, 120, 60), 0);

    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(alphaAt(doc, 120, 60), 0) << "the second stroke is undone";
    EXPECT_TRUE(selects(doc, kSecondArea)) << "the selection it was made with";
    ASSERT_TRUE(doc.undo());
    EXPECT_GT(alphaAt(doc, 70, 30), 0) << "the first stroke stays";
    EXPECT_TRUE(selects(doc, kFirstArea));
    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(alphaAt(doc, 70, 30), 0) << "the first stroke is undone";
    EXPECT_TRUE(selects(doc, kFirstArea)) << "the selection it was made with";

    ASSERT_TRUE(doc.redo());
    EXPECT_GT(alphaAt(doc, 70, 30), 0);
    EXPECT_TRUE(selects(doc, kFirstArea));
    ASSERT_TRUE(doc.redo());
    EXPECT_TRUE(selects(doc, kSecondArea));
    EXPECT_EQ(alphaAt(doc, 120, 60), 0);
}

// Paint, then draw a selection: undo takes the selection alone, and the paint stays.
TEST(SelectionUndo, NewSelectionUndoesAlone) {
    Document doc(kCanvas, Qt::white);
    stroke(doc, 50);
    ASSERT_TRUE(doc.setSelection(rect(kFirstArea)));
    ASSERT_TRUE(doc.undo());
    EXPECT_FALSE(doc.selection());
    EXPECT_GT(alphaAt(doc, 70, 50), 0);
}

// A Deselect over a selection change, or over nothing, is undone alone.
TEST(SelectionUndo, DeselectOverSelectionAlone) {
    Document doc(kCanvas, Qt::white);
    stroke(doc, 50);
    ASSERT_TRUE(doc.setSelection(rect(kFirstArea)));
    ASSERT_TRUE(doc.setSelection(rect(kSecondArea)));
    ASSERT_TRUE(doc.deselect());
    ASSERT_TRUE(doc.undo());
    EXPECT_TRUE(selects(doc, kSecondArea));
    EXPECT_EQ(doc.undoStack()->index(), 3);
    ASSERT_TRUE(doc.redo());
    EXPECT_FALSE(doc.selection());
    EXPECT_EQ(doc.undoStack()->index(), 4);

    Document fresh(kCanvas, Qt::white);
    ASSERT_TRUE(fresh.selectAll());
    ASSERT_TRUE(fresh.deselect());
    ASSERT_TRUE(fresh.undo());
    EXPECT_TRUE(fresh.selection());
    EXPECT_EQ(fresh.undoStack()->index(), 1);
}

// Redo after "select, paint, deselect, undo" puts back the stroke and the Deselect after it, where the undo started.
TEST(SelectionUndo, RedoMirrorsUndo) {
    Document doc(kCanvas, Qt::white);
    ASSERT_TRUE(doc.setSelection(rect(kFirstArea)));
    stroke(doc, 50);
    ASSERT_TRUE(doc.deselect());
    ASSERT_TRUE(doc.undo());
    ASSERT_TRUE(doc.redo());
    EXPECT_GT(alphaAt(doc, 70, 50), 0);
    EXPECT_FALSE(doc.selection());
    EXPECT_FALSE(doc.undoStack()->canRedo());
}

// The steps one undo passes are one change of the stack's index, so the timelapse and the recovery copies see one step.
TEST(SelectionUndo, OneUndoIsOneIndexChange) {
    Document doc(kCanvas, Qt::white);
    ASSERT_TRUE(doc.setSelection(rect(kFirstArea)));
    stroke(doc, 50);
    ASSERT_TRUE(doc.deselect());
    int changes = 0;
    QObject::connect(doc.undoStack(), &QUndoStack::indexChanged, &doc, [&changes] { ++changes; });
    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(changes, 1);
    EXPECT_EQ(doc.undoStack()->index(), 1);
    ASSERT_TRUE(doc.redo());
    EXPECT_EQ(changes, 2);
    EXPECT_EQ(doc.undoStack()->index(), 3);
}

// With the edit under it let go, a Deselect is still undone, alone, as before; then undo stops there.
TEST(SelectionUndo, LetGoEditUndoesDeselectAlone) {
    Document doc(kCanvas, Qt::white);
    ASSERT_TRUE(doc.setSelection(rect(kFirstArea)));
    stroke(doc, 50);
    ASSERT_TRUE(doc.deselect());
    doc.letUndoGoThrough(doc.undoStack()->command(1));
    ASSERT_TRUE(doc.undo());
    EXPECT_TRUE(selects(doc, kFirstArea));
    EXPECT_GT(alphaAt(doc, 70, 50), 0);
    EXPECT_EQ(doc.undo().error(), EditError::UndoLetGo);
    ASSERT_TRUE(doc.redo());
    EXPECT_FALSE(doc.selection());
}
