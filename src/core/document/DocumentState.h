#pragma once

#include "core/animation/Animation.h"
#include "core/layers/CanvasBackground.h"
#include "core/layers/LayerStack.h"
#include "core/selection/SelectionMask.h"

#include <optional>

namespace doodlebold {

inline constexpr double kDefaultResolution = 72.0;  // what New Canvas starts from, and files without one mean

// Everything a structural undo step restores: the layer tree, current layer, selection, canvas background and resolution (its pixels
// are shared tiles, so copies are cheap). Layer and selection operations (LayerOps.h, SelectionEdits.h) are functions from one
// DocumentState to the next.
struct DocumentState {
    LayerStack layers;
    LayerId current = kNoLayer;
    // The selection; no value = nothing selected, so the whole canvas can be edited. Never an empty mask.
    std::optional<SelectionMask> selection;
    CanvasBackground background;
    double resolution = kDefaultResolution;  // pixels per inch: only recorded, no pixel depends on it
    // Where the light comes from for every style that uses Global Light (LayerStyles::Light), which each keep it too.
    int globalLight = LayerStyles::kDefaultLight;
    // The current layer's mask, not its pixels, is what painting, Erase, Fill and Delete act on (the red frame round the mask
    // thumbnail). Only true while the current layer has a mask; not stored in files.
    bool maskTarget = false;
    // The frames, sound clips and video of an animation; none for an ordinary picture (AnimationOps.h).
    Animation animation;
    // How often Flip Canvas and Rotate Canvas have turned the picture, so an undo or redo of one tells as well; not stored in files.
    int canvasTurns = 0;
};

}
