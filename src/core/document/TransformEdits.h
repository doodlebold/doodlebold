#pragma once

#include "core/document/DocumentState.h"
#include "core/document/EditError.h"
#include "core/transform/Resample.h"
#include "core/transform/Warp.h"

// Moving a layer's pixels as pure functions on a DocumentState. Without a selection the whole layer moves. With one, only the
// selected part moves: it is lifted out (each pixel by its coverage, transform/Lift.h), the hole stays transparent,
// the part is moved and laid over what remained, and the selection goes through the same transform. Pixels moved off the canvas
// are lost. Common refusals: a folder (NotARasterLayer), a locked layer (LayerLocked), a hidden one (LayerHidden; the flips and turns
// take it), nothing to move (NoChange).
// While the current layer's mask is the target, its mask moves alone in the same way, a folder's too, and the pixels stay.
namespace doodlebold::transform_edits {

// Whether moving or transforming id moves its mask alone: id is the current layer and its mask the target.
bool onMask(const DocumentState& s, LayerId id);

// The bounds of the layer's content, or of all the layers' inside a folder, the hidden ones too, as they go along.
QRect contentBox(const LayerNode& node);

// The transform box: the selection's bounds, else the bounds of the layer's content (on a mask target, of what the mask shows).
// Empty when there is nothing to transform.
QRect transformBounds(const DocumentState& s, LayerId id);

// Transform Layer (Ctrl+T): the box is mapped onto destination. Start from Quad::of(transformBounds(...)), the identity
// (NoChange); a degenerate quad is InvalidTransform.
EditResult<> transformLayer(DocumentState& s, LayerId id, const transform::Quad& destination, transform::Interpolation interpolation,
                            double perspective = 0.0);

// Warp: the box carried through the warp's surface. Start from Warp::over(box, Quad::of(box), 0, cells), the identity
// (NoChange); a warp whose outline encloses next to nothing is InvalidTransform, and a text layer is refused (NotForThisLayer).
EditResult<> warpLayer(DocumentState& s, LayerId id, const transform::Warp& warp, transform::Interpolation interpolation);

EditResult<> moveLayerExactly(DocumentState& s, LayerId id, transform::Turn turn, const QPoint& offset = {});
// The layers to move for these selected ones: a folder stands for the layers inside it, and is one of them itself when it has
// a linked mask, which goes along. Each counts once, and the empty ones too. One locked refuses them all, and so does one of the
// selected hidden; a hidden layer inside a selected folder goes along.
EditResult<std::vector<LayerId>> layersToMove(const LayerStack& layers, const std::vector<LayerId>& selected);
// Several whole layers moved together, each with its linked mask, a folder's too; a selection neither limits them nor moves.
EditResult<> moveLayersExactly(DocumentState& s, const std::vector<LayerId>& selected, const QPoint& offset);

}
