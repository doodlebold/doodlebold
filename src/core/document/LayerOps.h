#pragma once

#include "core/document/DocumentState.h"
#include "core/document/EditError.h"

#include <QColor>
#include <QPoint>
#include <QSize>

#include <vector>

namespace doodlebold::transform {
enum class ScaleFilter;
}

// Layer operations as pure functions on a DocumentState: no signals, no undo, no rendering; Document applies them to a copy of
// its state and records one undo step. On failure the state may be partly modified and must be discarded.
namespace doodlebold::layer_ops {

EditResult<LayerId> addLayer(DocumentState& s);
EditResult<LayerId> addFolder(DocumentState& s);
// New Layer Folder with several layers chosen: a folder where the topmost of them is, holding them all, moved in as moveLayers moves
// them; it is current. NoSuchLayer with none.
EditResult<LayerId> addFolderHolding(DocumentState& s, const std::vector<LayerId>& ids);
EditResult<LayerId> duplicate(DocumentState& s, LayerId id);
// Duplicate Layer with several chosen: each (layer_ops::topMost, a folder with what is in it) duplicated just above itself, as
// duplicate does; the top copy current. Returns the copies' ids, bottom to top. NoSuchLayer with none.
EditResult<std::vector<LayerId>> duplicateLayers(DocumentState& s, const std::vector<LayerId>& ids);
EditResult<> remove(DocumentState& s, LayerId id);
// Composites `id` onto the sibling below it; the lower layer keeps its own properties and becomes current.
EditResult<> mergeDown(DocumentState& s, LayerId id);
// Move Painting to Layer Below: as Merge Down, but the upper layer stays, empty, with its properties, and current.
EditResult<> transferDown(DocumentState& s, LayerId id);
// The layer panel's several selected layers, one step. A selected folder counts with everything inside it. Delete: LastLayer
// if none would remain. Clear: what can be cleared is, the others stay; refused only if nothing could. Merge: into the lowest
// of them, which keeps its name, place, mode and opacity, like Merge Down repeated; hidden ones go in as if shown. Merge of one
// folder alone collapses it: its layers, as it shows them (hidden ones left out), become its pixels, drawn through its mask,
// and it keeps its name, place, mode (Pass Through becomes Normal), opacity and clipping.
EditResult<> removeLayers(DocumentState& s, const std::vector<LayerId>& ids);
// Moves them into folder `parent`, keeping their order, with `index` their place among the children that stay.
EditResult<> moveLayers(DocumentState& s, const std::vector<LayerId>& ids, LayerId parent, int index);
EditResult<> clearLayers(DocumentState& s, const std::vector<LayerId>& ids);
EditResult<LayerId> mergeLayers(DocumentState& s, const std::vector<LayerId>& ids);
// Of the several selected layers, those not inside a selected folder, bottom to top: what Copy takes.
std::vector<LayerId> topMost(const LayerStack& layers, const std::vector<LayerId>& ids);
// Paste of copied layers (bottom to top, from a canvas `canvas` in size): copies of them, with new ids, above the current layer
// in their order, the top one current. From a canvas of another size they are laid from its top-left, keeping what falls past
// the canvas, their masks laid as Paste Layer Mask lays one.
// Returns their ids, bottom to top. NoChange with none; FoldersTooDeep if a folder would go deeper than folders may.
EditResult<std::vector<LayerId>> pasteLayers(DocumentState& s, const std::vector<LayerNode>& layers, const QSize& canvas);
// Merge Visible Layers: every visible layer composited into a new layer ("LayerN", Normal 100 %) at the top; hidden layers
// stay, folders left empty go. Flatten Image: that new layer is all that remains. Both make it current.
EditResult<LayerId> mergeVisible(DocumentState& s);
EditResult<LayerId> flatten(DocumentState& s);
// Flip Canvas Horizontal / Vertical: every layer, mask and the selection mirrored across the canvas; text layers keep their
// text and move to the mirrored place.
EditResult<> reverseCanvas(DocumentState& s, bool horizontal);
// Trim Canvas by Selection: the canvas becomes the selection's bounding box; the selection stays. Needs one.
EditResult<> trimCanvas(DocumentState& s);
EditResult<> rotateCanvas(DocumentState& s, bool clockwise);
// Whether a canvas can have this size: 1 to kMaxCanvasSide pixels each way.
bool withinCanvasLimits(const QSize& size);
// Canvas Size: the canvas becomes `size`, with the old canvas's top-left at `offset` in it (canvasOffset gives it for an
// anchor). No pixel is scaled. Room added is empty on the layers, so the background shows there, and shown by layer masks, as a
// new mask shows all; what falls past the new edges is cut off. The selection moves along. CanvasSizeOutOfRange past
// kMaxCanvasSide.
EditResult<> resizeCanvas(DocumentState& s, const QSize& size, const QPoint& offset);
// Where a canvas of `from` puts its top-left in one of `to` so that the side or corner named by `anchor` (a horizontal and a
// vertical Qt::Alignment flag) stays where it was. Centred with an odd difference, it lies half a pixel up and left.
QPoint canvasOffset(const QSize& from, const QSize& to, Qt::Alignment anchor);
// Image Size: every layer, layer mask and the selection scaled to `size` with `filter`. Text layers keep their text: it moves
// with the picture, and its size scales by the geometric mean of the two factors (one factor when they keep proportion), as
// text can't stretch.
EditResult<> scaleCanvas(DocumentState& s, const QSize& size, transform::ScaleFilter filter);
EditResult<> move(DocumentState& s, LayerId id, LayerId parent, int index);
EditResult<> raise(DocumentState& s, LayerId id);
EditResult<> lower(DocumentState& s, LayerId id);
EditResult<> toFront(DocumentState& s, LayerId id);
EditResult<> toBack(DocumentState& s, LayerId id);
// Replaces the editable properties (id and kind are kept; opacity is clamped to 0..100; Pass Through is folders
EditResult<> setProps(DocumentState& s, LayerId id, const LayerProps& props);
// Paste and Clear Layer Styles: these layers' styles become `styles` (none: cleared). Styles change no paint, so a locked layer takes them
// too. NoChange when every one had them already.
EditResult<> setStyles(DocumentState& s, const std::vector<LayerId>& ids, const LayerStylesRef& styles);
// OK in the Layer Styles dialog: these layers take the styles it changed, and keep their others (LayerStyles::withChanges). Locked layers and
// NoChange as in setStyles.
EditResult<> giveChangedStyles(DocumentState& s, const std::vector<LayerId>& ids, LayerStyles from, LayerStyles to);
// Every style using Global Light, in these layers and the folders among them, lit from `angle`. Returns whether any changed.
bool relight(std::vector<LayerNode>& layers, int angle);
// The Pattern Overlays of these layers, and of all inside the folders among them, moved with their paint.
void movePatterns(LayerStack& layers, const std::vector<LayerId>& ids, const QPoint& offset);
// Clear / Fill. Fill respects Preserve Opacity (recolours, keeps coverage). With a selection both act on the selected
// part only, each pixel moving toward transparent / the colour by its coverage.
EditResult<> clear(DocumentState& s, LayerId id);
EditResult<> fill(DocumentState& s, LayerId id, const QColor& color);
// Fill behind what the layer has: each pixel keeps its own colour and coverage, and the colour, weighted by `area`'s coverage, shows
// through what is left. NoChange where nothing is left to show it: Preserve Opacity, solid paint, or a transparent colour.
EditResult<> fillBehind(DocumentState& s, LayerId id, const QColor& color, const SelectionMask& area);

// A mask is coverage per pixel: 1.0 shows the layer, 0 hides it. New Layer Mask shows everything, or with a selection shows what
// is selected (its soft edges too) and deselects; it is switched on and linked, and becomes the editing target; folders and text
// layers take masks too.
EditResult<> addMask(DocumentState& s, LayerId id);
// Apply Layer Mask: a switched-on mask is multiplied into the pixels, then the mask is removed (a switched-off one is removed
// without changing them). Raster layers only.
EditResult<> applyMask(DocumentState& s, LayerId id);
// Deletes the mask; the layer becomes the editing target.
EditResult<> removeMask(DocumentState& s, LayerId id);
// Paste Layer Mask: `mask` replaces the layer's or folder's mask, or becomes its new one (linked), switched on and the editing
// target, as New Layer Mask's is. A mask from a canvas of another size is laid from the top-left and cropped, and the room past
// its edges shows, as Canvas Size leaves every mask in the room it adds. NoChange if the mask there is the same and on;
// LayerLocked on a locked layer.
EditResult<> pasteMask(DocumentState& s, LayerId id, const SelectionMask& mask);
// Erase / Fill on the mask: Erase hides (0), Fill sets the colour's luma (maskValueOf). With a selection, each pixel moves
// toward the value by its coverage.
EditResult<> clearMask(DocumentState& s, LayerId id);
EditResult<> fillMask(DocumentState& s, LayerId id, const QColor& color);
// The mask value painting a colour gives: its Rec. 601 luma, 0.299 R + 0.587 G + 0.114 B, rounded.
int maskValueOf(const QColor& color);

// The layer's pixels are drawn from its text after every change.
EditResult<LayerId> addTextLayer(DocumentState& s, const TextContent& content);
// Replaces a text layer's text; NoChange if it is the same.
EditResult<> setText(DocumentState& s, LayerId id, const TextContent& content);
// Makes a text layer an ordinary one, and paints a layer's styles into its pixels as they show, with its mask and its paper then; a folder
// with styles becomes one layer, as Merge makes it. NoChange for a layer with neither text nor a style that shows.
EditResult<> rasterize(DocumentState& s, LayerId id);
// Draws a text layer's pixels from its text (after a file load, or when fonts may have changed).
void renderText(LayerNode& node);

}
