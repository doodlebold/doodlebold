#pragma once

#include "core/animation/Animation.h"

#include <QIcon>

#include <optional>
#include <vector>

class QAction;
class QBrush;
class QMenu;

// The colours of the timeline's menus: a track's Label Colour, and a composite's Colour with its Custom ….
namespace doodlebold::colour_menu {

// A menu item's swatch; an empty square with no brush.
QIcon swatch(const QBrush& fill);
// The item of the colour something has.
void tick(QAction* item);

// Which item of a Colour menu: a label, 1 … Composite::kLabels, or kCustom.
inline constexpr int kCustom = 0;
// Colour, in the menu of `composites`: ticked where they all have the same one.
void addTo(QMenu* menu, const std::vector<CompositeHandle>& composites);
// What `item`, picked in `menu`, is of its Colour menu; nothing for the others.
std::optional<int> picked(const QMenu* menu, const QAction* item);

}
