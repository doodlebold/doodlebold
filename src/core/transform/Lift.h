#pragma once

#include "core/raster/TiledImage.h"
#include "core/selection/SelectionMask.h"

#include <functional>
#include <vector>

namespace doodlebold::transform {

// A layer split by a selection (Transform Layer): each pixel divides by its coverage s, part takes s of every channel and
// rest the remainder, so part + rest is exactly the original. Tiles wholly inside or outside are shared.
struct Lifted {
    TiledImage part;
    TiledImage rest;
};
Lifted liftSelection(const TiledImage& layer, const SelectionMask& selection);
// The same for a layer mask moved alone: its coverage split as a layer's alpha is.
struct LiftedMask {
    SelectionMask part;
    SelectionMask rest;
};
LiftedMask liftSelection(const SelectionMask& mask, const SelectionMask& selection);

// top over base (premultiplied source-over). Not the inverse of liftSelection with a soft selection (the halves overlay instead
// of adding), which is why an unmoved lift is never written back.
TiledImage composeOver(const TiledImage& base, const TiledImage& top);
// A mask's coverage laid over another's as a layer's alpha is: top + base × (1 − top).
SelectionMask composeOver(const SelectionMask& base, const SelectionMask& top);

// A linked layer mask carried with its layer's painting: `move` moves the painting's part of a mask, the part in `box` (as it
// moves the painting). Where that part lands the mask is the part's. The part leaves with the paint: where it was and nothing
// lands, the mask is 0, hidden, as a mask moved alone leaves where it was, so what the mask held there doesn't stay under no
// paint, to show in its thumbnail and zoomed out along the paint's edges. Away from the box and the landing it stays as it was,
// so the mask away from the painting never changes. Past the canvas, where the mask has never been it is 0, hidden
// (SelectionMask::keepOffCanvas, showMaskPastCanvas).
// `landing` says where the whole box lands, in the tiles listed alone (transform::landingOf), so the cost follows the tiles the
// mask holds and not the box's size, however far the painting reaches past the canvas.
using Landing = std::function<SelectionMask(const SelectionMask& like, const std::vector<TileCoord>& tiles)>;
SelectionMask carryMask(const SelectionMask& mask, const QRect& box, const std::function<SelectionMask(const SelectionMask&)>& move,
                        const Landing& landing);
// carryMask's second half alone: `moved` laid where it lands over `out`, what the mask leaves.
SelectionMask layCarried(SelectionMask out, const SelectionMask& moved, const Landing& landing);
}
