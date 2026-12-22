#pragma once

#include "core/animation/Animation.h"

#include <optional>
#include <vector>

class QAction;
class QMenu;

// The colours of the timeline's menus: a track's Label Colour and a composite's Colour. Peach isn't among them (feedback).
namespace doodlebold::colour_menu {

// Which item of a colour menu: a label, 1 … Composite::kLabels, kNone or kCustom.
inline constexpr int kNone = 0;
inline constexpr int kCustom = -1;
// Colour, in the menu of `composites`: ticked where they all have the same one.
void addTo(QMenu* menu, const std::vector<CompositeHandle>& composites);
// Label Colour, in the menu of `track`, with None before the colours.
void addTo(QMenu* menu, const AnimationTrack& track);
// What `item`, picked in `menu`, is of its colour menu; nothing for the others.
std::optional<int> picked(const QMenu* menu, const QAction* item);

}
