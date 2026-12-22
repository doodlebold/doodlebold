#pragma once

#include "ui/Theme.h"

#include <QColor>
#include <QPixmap>
#include <QString>

// What is written and drawn on a composite's colour, and its name in that colour: the block in the timeline, the timeline's bar,
// the list's "Open now", the pill over the canvas and the canvas's title.
namespace doodlebold::composite_ink {

// The most room an open composite's name takes on the timeline's bar and on the pill over the canvas; longer is cut.
inline constexpr Theme::Px kNameWidth{160};  // component metric, described above

// White, or the dark ink where white can't be read on the colour. Worked out when a colour changes, not in a paint.
QColor inkOn(const QColor& composite);
QColor dark();

// A composite's name in its colour, on a dark surface: as much of the text colour is mixed in as reading it takes.
QColor nameColour(const QColor& composite);

// An icon of the program in that ink; the icons themselves are light.
QPixmap icon(const QString& name, const QSize& size, qreal ratio, const QColor& ink);
}
