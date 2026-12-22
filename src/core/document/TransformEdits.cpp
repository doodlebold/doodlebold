#include "core/document/TransformEdits.h"

#include "core/document/LayerOps.h"

#include <QLineF>
#include <QPolygonF>

#include "core/transform/Lift.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <optional>

namespace doodlebold::transform_edits {

namespace {

using Failure = EditResult<>;

std::optional<EditError> refusal(const DocumentState& s, LayerId id) {
    const LayerNode* n = s.layers.find(id);
    if (!n)
        return EditError::NoSuchLayer;
    if (n->isFolder() && !onMask(s, id))
        return EditError::NotARasterLayer;
    if (n->props.locked)
        return EditError::LayerLocked;
    return std::nullopt;
}

// A move or a transform refuses a hidden layer besides, so nothing unseen moves by accident. As in painting, it's the layer's own eye
// that counts, not the folders' it is in (Document::paintTarget). The flips and turns, chosen by name, don't ask.
std::optional<EditError> moveRefusal(const DocumentState& s, LayerId id) {
    if (const auto why = refusal(s, id))
        return why;
    return s.layers.find(id)->props.visible ? std::nullopt : std::optional(EditError::LayerHidden);
}

// The layer's pixels, or its mask, moved; with a selection only the selected part, laid over what stays, and the selection
// goes with it.
template <typename Image>
Image moveWithin(DocumentState& s, const Image& image, const std::function<Image(const Image&)>& move,
                 const std::function<SelectionMask(const SelectionMask&)>& moveMask) {
    if (!s.selection)
        return move(image);
    auto lifted = transform::liftSelection(image, *s.selection);
    Image moved = transform::composeOver(lifted.rest, move(lifted.part));
    SelectionMask selection = moveMask(*s.selection);
    if (selection.isEmpty())
        s.selection.reset();  // moved off the canvas
    else
        s.selection = std::move(selection);
    return moved;
}

// A mask that is the target moves alone, as a layer's pixels do: where it moves from is hidden, as a layer is left transparent.
// A linked layer mask goes with the layer's painting, moved by `carry`, and stays as it was everywhere else (carryMask); when only
// a selected part moves, an active linked mask is first multiplied into the pixels. An unlinked mask stays.
EditResult<> apply(DocumentState& s, LayerId id, const QRect& box, const std::function<TiledImage(const TiledImage&)>& movePixels,
                   const std::function<SelectionMask(const SelectionMask&)>& moveMask,
                   const std::function<SelectionMask(const SelectionMask&)>& carry, const transform::Landing& landing) {
    LayerNode* n = s.layers.find(id);
    if (onMask(s, id)) {
        n->mask = moveWithin(s, *n->mask, moveMask, moveMask);
        return {};
    }
    if (!s.selection) {
        n->pixels = movePixels(n->pixels);
        if (n->mask && n->props.maskLinked)
            n->mask = transform::carryMask(*n->mask, box, carry, landing);
        return {};
    }
    if (n->props.maskLinked)
        bakeMask(*n);
    n->pixels = moveWithin(s, n->pixels, movePixels, moveMask);
    return {};
}

double area(const transform::Quad& q) {
    double twice = 0.0;
    for (std::size_t i = 0; i < 4; ++i) {
        const QPointF a = q.corner[i], b = q.corner[(i + 1) % 4];
        twice += a.x() * b.y() - b.x() * a.y();
    }
    return std::abs(twice) / 2.0;
}

// The area the warp's grid points round its edge enclose, which the surface's outline follows.
double outlineArea(const transform::Warp& w) {
    QPolygonF edge;
    for (int i = 0; i < w.cells; ++i)
        edge << w.at(i, 0);
    for (int j = 0; j < w.cells; ++j)
        edge << w.at(w.cells, j);
    for (int i = w.cells; i > 0; --i)
        edge << w.at(i, w.cells);
    for (int j = w.cells; j > 0; --j)
        edge << w.at(0, j);
    double twice = 0.0;
    for (qsizetype i = 0; i < edge.size(); ++i) {
        const QPointF a = edge[i], b = edge[(i + 1) % edge.size()];
        twice += a.x() * b.y() - b.x() * a.y();
    }
    return std::abs(twice) / 2.0;
}
}

bool onMask(const DocumentState& s, LayerId id) {
    const LayerNode* n = s.layers.find(id);
    return s.maskTarget && id == s.current && n && n->mask;
}

QRect contentBox(const LayerNode& node) {
    if (!node.isFolder())
        return node.pixels.contentBounds(true);
    QRect box;
    for (const LayerNode& child : node.children)
        box |= contentBox(child);
    return box;
}

QRect transformBounds(const DocumentState& s, LayerId id) {
    const LayerNode* n = s.layers.find(id);
    if (n && onMask(s, id))
        return s.selection ? s.selection->bounds(true) : n->mask->storedBounds(true);  // what it keeps past the canvas moves too
    if (!n || n->isFolder())
        return {};
    return s.selection && !n->isText() ? s.selection->bounds(true) : n->pixels.contentBounds(true);
}

// A text layer only moves (the Move tool moves it, Ctrl+T refuses it): its text's origin shifts and it is drawn again; the
// selection stays.
EditResult<> moveText(DocumentState& s, LayerId id, const QPointF& delta) {
    LayerNode* n = s.layers.find(id);
    if (delta.isNull())
        return Failure::failure(EditError::NoChange);
    TextContent moved = *n->text;
    moved.origin += delta;
    return layer_ops::setText(s, id, moved);
}

EditResult<> transformLayer(DocumentState& s, LayerId id, const transform::Quad& destination, transform::Interpolation interpolation,
                            double perspective) {
    if (const auto why = moveRefusal(s, id))
        return Failure::failure(*why);
    const QRect box = transformBounds(s, id);
    if (box.isEmpty())
        return Failure::failure(EditError::NoChange);
    if (destination == transform::Quad::of(box))
        return Failure::failure(EditError::NoChange);
    if (s.layers.find(id)->isText() && !onMask(s, id)) {
        const transform::Quad from = transform::Quad::of(box);
        const QPointF delta = destination.corner[0] - from.corner[0];
        for (std::size_t i = 1; i < 4; ++i)
            if (QLineF(destination.corner[i] - from.corner[i], delta).length() > 1e-6)
                return Failure::failure(EditError::NotForThisLayer);  // anything but a move
        return moveText(s, id, delta);
    }
    if (area(destination) < 0.5)
        return Failure::failure(EditError::InvalidTransform);
    return apply(
        s, id, box, [&](const TiledImage& p) { return transform::resample(p, box, destination, interpolation, perspective); },
        [&](const SelectionMask& m) { return transform::resample(m, box, destination, interpolation, perspective); },
        [&](const SelectionMask& m) { return transform::resampleCarried(m, box, destination, interpolation, perspective); },
        [&](const SelectionMask& like, const std::vector<TileCoord>& tiles) {
            return transform::landingOf(like, box, destination, interpolation, perspective, tiles);
        });
}

EditResult<> warpLayer(DocumentState& s, LayerId id, const transform::Warp& warp, transform::Interpolation interpolation) {
    if (const auto why = moveRefusal(s, id))
        return Failure::failure(*why);
    const QRect box = transformBounds(s, id);
    if (box.isEmpty())
        return Failure::failure(EditError::NoChange);
    if (warp == transform::Warp::over(box, transform::Quad::of(box), 0.0, warp.cells))
        return Failure::failure(EditError::NoChange);
    if (s.layers.find(id)->isText() && !onMask(s, id))
        return Failure::failure(EditError::NotForThisLayer);
    if (outlineArea(warp) < 0.5)
        return Failure::failure(EditError::InvalidTransform);
    return apply(
        s, id, box, [&](const TiledImage& p) { return transform::resample(p, box, warp, interpolation); },
        [&](const SelectionMask& m) { return transform::resample(m, box, warp, interpolation); },
        [&](const SelectionMask& m) { return transform::resampleCarried(m, box, warp, interpolation); },
        [&](const SelectionMask& like, const std::vector<TileCoord>& tiles) {
            return transform::landingOf(like, box, warp, interpolation, tiles);
        });
}

namespace {

// The layers inside `node`, or itself, and the folders whose linked mask goes along with theirs.
void collectMoved(const LayerNode& node, std::vector<LayerId>& out) {
    if ((!node.isFolder() || (node.mask && node.props.maskLinked)) && std::ranges::find(out, node.props.id) == out.end())
        out.push_back(node.props.id);
    for (const LayerNode& child : node.children)
        collectMoved(child, out);
}

}

EditResult<std::vector<LayerId>> layersToMove(const LayerStack& layers, const std::vector<LayerId>& selected) {
    using R = EditResult<std::vector<LayerId>>;
    std::vector<LayerId> moved;
    for (const LayerId id : selected) {
        const LayerNode* node = layers.find(id);
        if (!node)
            return R::failure(EditError::NoSuchLayer);
        collectMoved(*node, moved);
    }
    // A folder's own lock doesn't hold its layers, in painting either.
    for (const LayerId id : moved)
        if (const LayerNode* node = layers.find(id); node->props.locked && !node->isFolder())
            return R::failure(EditError::LayerLocked);
    // The chosen ones alone: a hidden layer inside a folder that shows goes along with it.
    if (std::ranges::any_of(selected, [&](LayerId id) { return !layers.find(id)->props.visible; }))
        return R::failure(EditError::LayerHidden);
    return moved;
}

EditResult<> moveLayersExactly(DocumentState& s, const std::vector<LayerId>& selected, const QPoint& offset) {
    if (offset.isNull())
        return Failure::failure(EditError::NoChange);
    const auto ids = layersToMove(s.layers, selected);
    if (!ids)
        return Failure::failure(ids.error());
    std::vector<QRect> boxes;  // before any of them moves: a folder's is worked out from the layers inside it
    for (const LayerId id : ids.value())
        boxes.push_back(contentBox(*s.layers.find(id)));
    bool moved = false;
    for (std::size_t i = 0; i < boxes.size(); ++i) {
        const LayerId id = ids.value()[i];
        LayerNode* n = s.layers.find(id);
        const QRect box = boxes[i];
        if (box.isEmpty())
            continue;
        moved = true;
        if (n->isText()) {
            if (const auto done = moveText(s, id, QPointF(offset)); !done)
                return done;
            continue;
        }
        if (!n->isFolder())
            n->pixels = transform::moveExactly(n->pixels, box, transform::Turn::None, offset);
        if (n->mask && n->props.maskLinked)
            n->mask = transform::carryMask(
                *n->mask, box, [&](const SelectionMask& m) { return transform::moveExactly(m, box, transform::Turn::None, offset); },
                [&](const SelectionMask& like, const std::vector<TileCoord>& tiles) {
                    return transform::landingOf(like, box, transform::Turn::None, offset, tiles);
                });
    }
    return moved ? EditResult<>{} : Failure::failure(EditError::NoChange);
}

EditResult<> moveLayerExactly(DocumentState& s, LayerId id, transform::Turn turn, const QPoint& offset) {
    if (const auto why = turn == transform::Turn::None ? moveRefusal(s, id) : refusal(s, id))
        return Failure::failure(*why);
    const QRect box = transformBounds(s, id);
    if (box.isEmpty())
        return Failure::failure(EditError::NoChange);
    if (turn == transform::Turn::None && offset.isNull())
        return Failure::failure(EditError::NoChange);
    if (s.layers.find(id)->isText() && !onMask(s, id))
        return turn == transform::Turn::None ? moveText(s, id, QPointF(offset)) : Failure::failure(EditError::NotForThisLayer);
    const auto moveMask = [&](const SelectionMask& m) { return transform::moveExactly(m, box, turn, offset); };
    return apply(
        s, id, box, [&](const TiledImage& p) { return transform::moveExactly(p, box, turn, offset); }, moveMask, moveMask,
        [&](const SelectionMask& like, const std::vector<TileCoord>& tiles) {
            return transform::landingOf(like, box, turn, offset, tiles);
        });
}

}
