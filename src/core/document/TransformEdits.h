#pragma once

#include "core/document/DocumentState.h"
#include "core/document/EditError.h"
#include "core/transform/Resample.h"
#include "core/transform/Warp.h"

#include <optional>
#include <vector>

// Moving a layer's pixels as pure functions on a DocumentState. Without a selection the whole layer moves. With one, only the
// selected part moves: it is lifted out (each pixel by its coverage, transform/Lift.h), the hole stays transparent,
// the part is moved and laid over what remained, and the selection goes through the same transform. Pixels moved off the canvas
// are lost. A folder is moved or transformed through the layers inside it, all alike and whole: a selection neither limits them nor
// goes along. Common refusals: a folder to flip or turn (NotARasterLayer), a locked layer (LayerLocked), a hidden one (LayerHidden; the
// flips and turns take it), nothing to move (NoChange).
// While the current layer's mask is the target, its mask moves alone in the same way, a folder's too, and the pixels stay.
namespace doodlebold::transform_edits {

// Whether moving or transforming id moves its mask alone: id is the current layer and its mask the target.
bool onMask(const DocumentState& s, LayerId id);
// Whether moving or transforming id carries all its paint, and so its pattern: not its mask alone, nor a selected part.
bool carriesPattern(const DocumentState& s, LayerId id);
// How far a Pattern Overlay goes with paint in `box` transformed to `destination`: as far as its middle does. The pattern is neither
// scaled nor turned with it.
QPoint patternMove(const QRect& box, const transform::Quad& destination);

// The bounds of the layer's content, or of all the layers' inside a folder.
QRect contentBox(const LayerNode& node);
// What a linked mask goes with: contentBox, and in a folder what the styles of the layers inside it draw round their paint too. A
// layer's own styles are drawn round what its mask shows, so its mask needn't.
QRect maskedBox(const LayerNode& node);
// Whether a layer or a folder inside this one, at any depth, is hidden by its own eye.
bool holdsHidden(const LayerNode& folder);
// Why Transform refuses a folder, the first of these that holds: it is hidden (LayerHidden), it holds a hidden layer or folder
// (HiddenInTransformedFolder), or a layer inside it, at any depth, is locked or a text layer (which it refuses alone too).
std::optional<EditError> folderRefusal(const LayerNode& folder);
// The layer, or every layer inside a folder, with the linked masks of them all, carried as transformLayer and warpLayer do without a
// selection: `box` is the one round them all, so each lands where one picture of them would.
void transformWhole(LayerNode& node, const QRect& box, const transform::Quad& destination, transform::Interpolation interpolation,
                    double perspective);
void transformWhole(LayerNode& node, const QRect& box, const transform::Warp& warp, transform::Interpolation interpolation);

// The transform box: the selection's bounds, else the bounds of the layer's content (on a mask target, of what the mask shows; for a
// folder, contentBox). Empty when there is nothing to transform.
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
// a linked mask, which goes along. Each counts once, and the empty ones too. One refuses them all: one of the selected hidden
// (LayerHidden) or a folder holding a hidden layer or folder (HiddenInMovedFolder), or else a locked one (LayerLocked).
EditResult<std::vector<LayerId>> layersToMove(const LayerStack& layers, const std::vector<LayerId>& selected);
// Several whole layers moved together, each with its linked mask, a folder's too; a selection neither limits them nor moves.
EditResult<> moveLayersExactly(DocumentState& s, const std::vector<LayerId>& selected, const QPoint& offset);

}
