#pragma once

#include <QCursor>
#include <QString>

class QPainter;
class QRect;
class QToolButton;

// How rows dragged out of a list look: the Layers panel's layers and the Composites popup's composites. No picture of the rows follows
// the pointer: the cursor says that something is dragged, the rows stay in their places at half strength, and the buttons that take
// them stand out.
namespace doodlebold::row_drag {

// An arrow with a file at its lower right, drawn for a screen of this scale.
QCursor cursor(double scale);

// Over a dragged row once it is drawn, on a card of the Surface colour.
void fade(QPainter& p, const QRect& row);

// How a button shows that dragged rows can be dropped on it, or would be now: the style sheet's QToolButton[drop]. None: an empty one.
inline const QString kTakesDrop = QStringLiteral("ready");
inline const QString kUnderPointer = QStringLiteral("over");
void setDropLook(QToolButton* button, const QString& look);

}
