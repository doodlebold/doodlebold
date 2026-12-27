#pragma once

#include "core/document/Document.h"
#include "core/document/FloatingPreview.h"
#include "core/document/Projection.h"
#include "core/tools/FixedTool.h"
#include "core/transform/Lift.h"
#include "core/transform/Resample.h"
#include "core/transform/Warp.h"
#include "core/util/CanvasIdle.h"

#include <QImage>
#include <QPointF>
#include <QPolygonF>
#include <QRect>
#include <Qt>

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace doodlebold {

// One interactive Transform Layer (Ctrl+T) or Move: the floating, not yet applied state between the first handle drag and OK /
// Cancel. The document is untouched until commit(), which applies the result as ONE undo step through Document::transformLayer
// / moveLayerExactly. The session keeps its own copy of the layer tree with the transformed pixels in place of the layer and
// composites that for the display, so the preview shows blend modes, opacity and the layers above exactly as the result will.
// That copy is of the tree the canvas shows (Document::displayLayers), so the onion skins and faded tracks stay in the preview.
// The geometry is four corner points (Quad). What dragging a handle does depends on the mode (the handle rules):
//   Freeform  a corner moves alone; an edge handle stretches the box perpendicular to that edge
//   Resize    scales in the box's own frame about the opposite corner/edge (Shift on a corner keeps the ratio)
//   Deform    a corner moves alone; an edge handle moves its two corners together (skews the box)
//   Rotate    dragging anywhere but inside rotates about the centre (Shift snaps to 15°)
// Dragging inside moves everything, in every mode but Warp. Move sessions have only that: an exact whole-pixel move.
// Warp has a grid of points over the box (transform::Warp) in place of the four corners: a point moves alone, and dragging inside a
// cell moves its four corners. Choosing Warp lays the grid evenly over the box as it is; changing the grid's cells lays it afresh
// there; leaving Warp keeps the grid's four corners as the box's and lets the bend between them go.
class TransformSession {
public:
    enum class Kind {
        Transform,
        Move
    };
    enum class Handle {
        None,
        Inside,
        Outside,
        Corner0,
        Corner1,
        Corner2,
        Corner3,
        Edge0,
        Edge1,
        Edge2,
        Edge3
    };

    // Starts on layer id of doc, or says why it cannot be transformed. A folder is transformed through every layer inside it, whole,
    // whatever is selected, as one is moved (transform_edits::folderRefusal says when not). Refused: a text layer (NotForThisLayer),
    // a locked layer (LayerLocked), a hidden one (LayerHidden), nothing to transform (NoChange). While its mask is the target, the
    // mask alone is moved or transformed, a folder's or a text layer's too (transform_edits::onMask), and the pixels stay. The
    // session must not outlive doc and is only valid while the document does not change under it (the owner cancels it then).
    static EditResult<std::shared_ptr<TransformSession>> beginTransform(Document& doc, LayerId id, TransformMode mode,
                                                                        const MarqueeOptions& options);
    static EditResult<std::shared_ptr<TransformSession>> beginMove(Document& doc, LayerId id, const MarqueeOptions& options);
    // Several whole layers, or what is inside a folder, moved together. The preview is the CPU's: one floating layer cannot show it.
    static EditResult<std::shared_ptr<TransformSession>> beginMoveLayers(Document& doc, const std::vector<LayerId>& selected,
                                                                         const MarqueeOptions& options);

    Kind kind() const { return m_kind; }
    LayerId layer() const { return m_layer; }
    TransformMode mode() const { return m_mode; }
    void setMode(TransformMode mode);
    bool warping() const { return m_kind == Kind::Transform && m_mode == TransformMode::Warp; }
    const transform::Warp& warp() const { return m_warp; }
    QRect sourceBounds() const { return m_box; }
    // sourceBounds() with what the styles draw round it: what floatingPreview()'s source covers.
    QRect styledBounds() const { return m_box.marginsAdded(m_stylesReach); }
    const transform::Quad& quad() const { return m_quad; }
    QPoint offset() const { return m_offset; }  // Move sessions
    double perspective() const { return m_perspective; }
    void setPerspective(double p);
    const MarqueeOptions& options() const { return m_options; }
    void setOptions(const MarqueeOptions& options);
    bool isIdentity() const;
    // Back to the untransformed box (the perspective setting stays).
    void reset();

    // docPerPixel is the size of a screen pixel in document units: handles are a few screen pixels wide.
    static constexpr double kHandleRadius = 7.0;
    // Warp: places along each side of a cell where its curve is followed in straight steps, to find the cell under the pointer
    // and to draw the outline and the grid lines. A cell's sides bow between the points, and 16 steps follow the bow to within a
    // pixel up to about 400 screen pixels across.
    static constexpr int kWarpStepsPerCell = 16;
    Handle hitTest(const QPointF& doc, double docPerPixel) const;
    QPointF handlePosition(Handle h) const;
    // Warp: the grid point within a handle's reach of doc (the nearest), else the cell doc lies in (the later one, as the later
    // lies on top where the grid folds over), else nothing.
    struct WarpHit {
        enum class Kind {
            None,
            Point,
            Cell
        };
        Kind kind = Kind::None;
        int index = -1;  // the point's in Warp::point, or the cell's, row by row
    };
    WarpHit warpHitTest(const QPointF& doc, double docPerPixel) const;
    // Where points of the source box land, and the box's outline, as the picture is drawn now: through the quad (floatingQuad) or
    // the warp.
    std::function<QPointF(const QPointF&)> floatingLanding() const;
    QPolygonF floatingOutline() const;

    // A drag starts at start on handle h and follows the pointer. Modifiers: Shift (keep ratio, snap angle).
    void beginDrag(Handle h, const QPointF& start);
    void beginWarpDrag(const WarpHit& hit, const QPointF& start);
    void dragTo(const QPointF& pos, Qt::KeyboardModifiers mods);
    void endDrag();
    bool isDragging() const { return m_dragging; }

    // Valid for the current shape, at the interactive quality (min of Preview and, while dragging, Dragging). takeDirty() is
    // the document area that differs from the last call (to upload).
    const QImage& image();
    QRect takeDirty();
    const std::optional<SelectionMask>& selection() const { return m_selection; }
    // The selection as the session found it, which selection() is carried from sourceBounds() to the quad.
    const std::optional<SelectionMask>& originalSelection() const { return m_originalSelection; }
    // A selection over none of the layer's pixels: only its outline would move.
    bool liftsNoPixels() const { return m_originalSelection && !m_onMask && m_moved.empty() && m_part.contentBounds(true).isEmpty(); }
    QRect coveredArea() const;

    // GPU drag preview (opt-in; the owner of a GL canvas turns it on). While a handle is dragged the CPU does not resample:
    // dragTo() only moves the quad and the owner draws the lifted pixels itself through floatingQuad() over floatingPreview().
    // The CPU preview is brought up to date, at Preview quality, when the drag pauses (settlePreview(); a folder's, only when it ends) or ends. Not for a layer
    // in a folder whose mask is on: the GPU draws the lifted pixels, and what lies above them, without the folder's mask. Nor
    // for a mask moved alone: the GPU would draw the layer's pixels moving. Nor for a layer whose mask is on and stays where it is
    // (not linked), nor for a folder with such a mask inside: the GPU draws the lifted pixels with a mask that moves with them
    // multiplied in, and has no way to show one that stays, so it showed the layer moving unmasked.
    void setGpuPreview(bool on);
    bool gpuPreview() const { return m_gpuEnabled; }
    // True from the first drag step that changed the shape until the CPU preview catches up: image() is stale then.
    bool gpuPreviewActive() const { return m_gpuEnabled && m_gpuStale; }
    // Whether settlePreview() has a Preview-quality picture still to make: after GPU drag steps, or after the Perspective slider
    // moved with the CPU showing the Dragging quality.
    bool previewUnsettled() const { return gpuPreviewActive() || m_draftPreview; }
    // Built on first use (compositing the document once), then kept for the session.
    const FloatingPreview& floatingPreview();
    bool floatingPreviewReady() const { return m_floating.has_value(); }
    transform::Quad floatingQuad() const;
    // The quality the owner draws floatingQuad() in: the Dragging one, never above Preview and Final; Nearest for a Move session,
    // which moves by whole pixels and never resamples.
    transform::Interpolation floatingQuality() const;
    // Bumped by every drag step that only moved the GPU preview; and how many times the CPU resampled the layer for the
    std::uint64_t gpuPreviewSteps() const { return m_gpuSteps; }
    std::uint64_t cpuPreviewCount() const { return m_cpuPreviews; }
    void settlePreview();
    // The onion skins or a track's opacity changed under the open session (the timeline's view, play): the tree is copied
    // again with them and the shape put back. False, and nothing done, when they are as the session last copied them, or when a
    // layer the session moves is gone (layersPresent).
    bool followUnderlay();
    // Whether every layer the session moves is still in the document: its layer (with its mask, when the mask moves alone), or each
    // of the layers moved together. An undo or redo can take one away, and the canvas hears of it through imageChanged before
    // layersChanged (Document::installState): the canvas cancels the session then.
    bool layersPresent() const;

    // Applies the result with the Final quality as one undo step; the session is spent afterwards. NoChange when nothing moved.
    EditResult<> commit();

private:
    TransformSession(Document& doc, LayerId id, Kind kind, TransformMode mode, const MarqueeOptions& options);
    void begin();
    void copyTree();
    void changed();
    void perspectiveStep();
    void layWarp(const transform::Quad& base, double perspective);
    void dragWarp(const QPointF& delta);
    void refreshCpu(bool dragQuality);
    bool underStillMask() const;
    void takeStyles();
    void putStyles(bool shown);
    LayerStack styledTree() const;
    TiledImage withStyles(LayerNode lifted) const;
    void bakeMovedStyles(const std::vector<LayerNode>& nodes, bool moving);
    void showMovedStyles();
    FloatingPreview floatingFolder() const;
    QPointF centre() const;

    Document& m_doc;
    LayerId m_layer;
    Kind m_kind;
    TransformMode m_mode;
    MarqueeOptions m_options;
    double m_perspective = 0.0;
    QRect m_box;
    bool m_onMask = false;  // the layer's mask is the target: it moves alone (m_maskPart over m_maskRest), the pixels stay
    transform::Quad m_quad;
    QPoint m_offset;
    transform::Warp m_warp;            // Warp: the grid, its four corners kept as m_quad
    transform::Quad m_warpBase;        // and the box it was laid over, with that box's perspective, to lay it afresh
    double m_warpBasePerspective = 0.0;

    struct MovedLayer {
        LayerId id;
        TiledImage pixels;
        std::optional<SelectionMask> mask;  // linked only: an unlinked mask stays. A folder is here for its mask alone.
        QRect box;
    };
    std::vector<LayerId> m_selected;
    std::vector<MovedLayer> m_moved;  // beginMoveLayers: these instead of one floating part

    std::optional<LayerNode> m_folder;  // Transform on a folder: it and everything inside as they were, in place of the parts below

    // The floating part and what stays behind (without a selection `rest` is empty).
    TiledImage m_part;
    TiledImage m_rest;
    TiledImage m_original;
    // A mask moved alone: as it was, its floating part and what stays.
    SelectionMask m_maskOriginal;
    SelectionMask m_maskPart;
    SelectionMask m_maskRest;
    std::optional<SelectionMask> m_originalSelection;
    std::optional<SelectionMask> m_originalMask;  // the layer's mask before the transform (it moves with the layer)
    std::optional<SelectionMask> m_selection;

    // The styles of what moves, as they were (takeStyles).
    struct MovedStyles {
        LayerId id;
        LayerStylesRef styles;
    };
    std::vector<MovedStyles> m_styles;
    QMargins m_stylesReach;  // how far round what moves they are drawn, with those of the folders it is in
    bool m_styled = false;  // what moves shows a style, its own or one of the folders' it is in
    bool m_patternsMove = false;
    // A move by the CPU: each styled layer or folder that moves, as one picture with its styles, made at the first step.
    struct StyledPicture {
        LayerId id;
        TiledImage pixels;
        QRect box;
    };
    std::optional<std::vector<StyledPicture>> m_pictures;
    std::optional<LayerStack> m_dragTree;  // m_layers with those pictures where the drag has them; image() shows it in place of m_layers

    LayerStack m_layers;
    quint64 m_underlayKey = 0;  // the Document::underlayKey() m_layers was copied with
    Projection m_projection;
    QRect m_dirty;
    QRect m_lastArea;

    bool m_gpuEnabled = false;
    bool m_gpuStale = false;
    bool m_draftPreview = false;  // image() is in the Dragging quality outside a drag (perspectiveStep)
    std::uint64_t m_gpuSteps = 0;
    std::uint64_t m_cpuPreviews = 0;
    std::optional<FloatingPreview> m_floating;

    bool m_dragging = false;
    // While a handle is dragged the canvas counts as busy, so previews wait for the drag's end (canvas_idle). Only the drag: a
    // session left open would hold back every canvas's previews and the frame store's packing.
    std::optional<canvas_idle::Hold> m_dragBusy;
    Handle m_handle = Handle::None;
    QPointF m_dragStart;
    transform::Quad m_dragQuad;
    QPoint m_dragOffset;
    WarpHit m_warpHit;
    transform::Warp m_dragWarp;
};

}
