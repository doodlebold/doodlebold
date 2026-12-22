#pragma once

#include "ui/Theme.h"

#include <QColor>
#include <QIcon>
#include <QPainter>
#include <QPixmap>
#include <QString>

namespace doodlebold::composite_ink {

// The most room an open composite's name takes on the timeline's bar and on the pill over the canvas; longer is cut.
inline constexpr Theme::Px kNameWidth{160};  // component metric, described above

// How much of the text colour is mixed into a composite's colour where its name is written on a dark surface, the canvas's title.
// Plain, Red had a contrast of 4.29 and Blue of 4.15 on it, under the 4.5 text needs; with 12 % they have 4.91 and 4.90, and still
// read as the colours the pill and the timeline have. For all eight, so they keep their distances from one another.
inline constexpr double kTextInName = 0.12;

// What is written and drawn on a composite's colour: dark, which reads on all eight label colours (4.5:1 and more).
inline QColor colour() {
    return Theme::color(Theme::Token::Window);
}

// A composite's name in its colour, on a dark surface.
inline QColor nameColour(const QColor& composite) {
    const QColor text = Theme::color(Theme::Token::Text);
    const auto mixed = [](double from, double to) { return static_cast<float>(from + (to - from) * kTextInName); };
    return QColor::fromRgbF(mixed(composite.redF(), text.redF()), mixed(composite.greenF(), text.greenF()),
                            mixed(composite.blueF(), text.blueF()));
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
