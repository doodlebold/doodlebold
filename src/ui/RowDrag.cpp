#include "ui/RowDrag.h"

#include "ui/Theme.h"

#include <QGuiApplication>
#include <QIcon>
#include <QPainter>
#include <QStyle>
#include <QToolButton>

#include <cmath>

namespace doodlebold::row_drag {

namespace {

// While rows are dragged they stay where they are, drawn at this opacity: the approved mock's half strength.
constexpr float kDraggedRowOpacity = 0.5F;
// The drag's cursor, px: it stands in for the system's cursor, so it doesn't follow the UI size.
constexpr int kDragCursorSize = 28;  // the approved mock's; ui-tokens: allow, a cursor beside the system's own, not the UI size's
constexpr int kDragCursorPoint = 1;  // the arrow's point, across and down: 1.75 in the picture, and a hot spot is a whole pixel
constexpr char kDropLook[] = "drop";  // the style sheet's property

}

// Qt on Wayland takes only whole scales for a cursor's picture (at 1.5 it showed one drawn for 1.5 half as large again), so there it is
// drawn for the next whole one and the desktop makes it smaller.
QCursor cursor(double scale) {
    const bool wholeScales = QGuiApplication::platformName().startsWith(QLatin1String("wayland"));
    const QIcon picture(QStringLiteral(":/icons/cursor-layer-drag.svg"));
    const QPixmap drawn = picture.pixmap(QSize(kDragCursorSize, kDragCursorSize), wholeScales ? std::ceil(scale) : scale);
    return QCursor(drawn, kDragCursorPoint, kDragCursorPoint);
}

// The card's colour over the whole row, so its fill doesn't show through its thumbnail, as each part drawn fainter would have it.
void fade(QPainter& p, const QRect& row) {
    QColor card = Theme::color(Theme::Token::Surface);
    card.setAlphaF(1.0F - kDraggedRowOpacity);
    p.fillRect(row, card);
}

void setDropLook(QToolButton* button, const QString& look) {
    if (button->property(kDropLook).toString() == look)
        return;
    button->setProperty(kDropLook, look);
    button->style()->unpolish(button);
    button->style()->polish(button);
}

}
