#pragma once

#include "ui/Theme.h"

#include <QIcon>
#include <QPainter>
#include <QPixmap>
#include <QString>

namespace doodlebold::composite_ink {

// What is written and drawn on a composite's colour: dark, which reads on all eight label colours (4.5:1 and more).
inline QColor colour() {
    return Theme::color(Theme::Token::Window);
}

// An icon of the program in that ink; the icons themselves are light.
inline QPixmap icon(const QString& name, const QSize& size, qreal ratio) {
    QPixmap out = QIcon(QStringLiteral(":/icons/%1.svg").arg(name)).pixmap(size, ratio);
    QPainter ink(&out);
    ink.setCompositionMode(QPainter::CompositionMode_SourceIn);
    ink.fillRect(QRect(QPoint(0, 0), size), colour());
    return out;
}

}
