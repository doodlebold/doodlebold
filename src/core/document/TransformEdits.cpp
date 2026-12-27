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

// Whether moving or transforming id takes the layers inside a folder.
bool wholeFolder(const DocumentState& s, LayerId id) {
    const LayerNode* n = s.layers.find(id);
    return n && n->isFolder() && !onMask(s, id);
}

std::optional<EditError> transformRefusal(const DocumentState& s, LayerId id) {
    return wholeFolder(s, id) ? folderRefusal(*s.layers.find(id)) : moveRefusal(s, id);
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

// What a move or a transform does: to a layer's pixels, to a mask or a selection moved with or like them, and to a linked mask carried
// with its painting (`carried` and `landing`, transform::carryMask).
struct Shape {
    std::function<TiledImage(const TiledImage&)> pixels;
    std::function<SelectionMask(const SelectionMask&)> mask;
    std::function<SelectionMask(const SelectionMask&)> carried;
    transform::Landing landing;
    // The same carried on past the box to a larger one, for a folder's mask over what the styles inside it draw (carryFolderMask). None
    // for the turns, which no folder takes.
    std::function<Shape(const QRect& larger)> past;
};

// The parallelogram `larger` lands on where the box lands on q, carried on evenly.
transform::Quad pastBox(const QRect& box, const transform::Quad& q, const QRect& larger) {
    const QPointF alongU = (q.corner[1] - q.corner[0]) / box.width(), alongV = (q.corner[3] - q.corner[0]) / box.height();
    transform::Quad out = transform::Quad::of(QRectF(larger));
    for (QPointF& p : out.corner)
        p = q.corner[0] + (p.x() - box.x()) * alongU + (p.y() - box.y()) * alongV;
    return out;
}

// Within this of a parallelogram, px, a quad is one: rounding alone parts its two diagonals' middles by far less.
constexpr double kEvenWithin = 1e-6;

bool isParallelogram(const transform::Quad& q) {
    return QLineF(q.corner[0] + q.corner[2], q.corner[1] + q.corner[3]).length() < kEvenWithin;
}

// The warp carried straight on past the box's edges, as a grid over `larger`, as fine as a grid gets.
transform::Warp pastBox(const QRect& box, const transform::Warp& warp, const QRect& larger) {
    const transform::WarpSurface surface(warp);
    transform::Warp out;
    out.cells = transform::Warp::kMostCells;
    for (int j = 0; j <= out.cells; ++j)
        for (int i = 0; i <= out.cells; ++i) {
            const double u = (larger.x() + double(larger.width()) * i / out.cells - box.x()) / box.width();
            const double v = (larger.y() + double(larger.height()) * j / out.cells - box.y()) / box.height();
            const double edgeU = std::clamp(u, 0.0, 1.0), edgeV = std::clamp(v, 0.0, 1.0);
            QPointF place, alongU, alongV;
            surface.at(edgeU, edgeV, place, alongU, alongV);
            out.point.push_back(place + (u - edgeU) * alongU + (v - edgeV) * alongV);
        }
    return out;
}

Shape shapeOf(const QRect& box, const transform::Warp& warp, transform::Interpolation interpolation);

Shape shapeOf(const QRect& box, const transform::Quad& destination, transform::Interpolation interpolation, double perspective) {
    return {[=](const TiledImage& p) { return transform::resample(p, box, destination, interpolation, perspective); },
            [=](const SelectionMask& m) { return transform::resample(m, box, destination, interpolation, perspective); },
            [=](const SelectionMask& m) { return transform::resampleCarried(m, box, destination, interpolation, perspective); },
            [=](const SelectionMask& like, const std::vector<TileCoord>& tiles) {
                return transform::landingOf(like, box, destination, interpolation, perspective, tiles);
            },
            [=](const QRect& larger) {
                if (isParallelogram(destination))
                    return shapeOf(larger, pastBox(box, destination, larger), interpolation, perspective);
                // Any other quad carried on as itself soon folds, or reaches perspective's horizon; as a warp it goes straight on.
                const transform::Warp as = transform::Warp::over(box, destination, perspective, transform::Warp::kMostCells);
                return shapeOf(larger, pastBox(box, as, larger), interpolation);
            }};
}

Shape shapeOf(const QRect& box, const transform::Warp& warp, transform::Interpolation interpolation) {
    return {[=](const TiledImage& p) { return transform::resample(p, box, warp, interpolation); },
            [=](const SelectionMask& m) { return transform::resample(m, box, warp, interpolation); },
            [=](const SelectionMask& m) { return transform::resampleCarried(m, box, warp, interpolation); },
            [=](const SelectionMask& like, const std::vector<TileCoord>& tiles) {
                return transform::landingOf(like, box, warp, interpolation, tiles);
            },
            [=](const QRect& larger) { return shapeOf(larger, pastBox(box, warp, larger), interpolation); }};
}

Shape shapeOf(const QRect& box, transform::Turn turn, const QPoint& offset) {
    const auto moveMask = [=](const SelectionMask& m) { return transform::moveExactly(m, box, turn, offset); };
    return {[=](const TiledImage& p) { return transform::moveExactly(p, box, turn, offset); }, moveMask, moveMask,
            [=](const SelectionMask& like, const std::vector<TileCoord>& tiles) {
                return transform::landingOf(like, box, turn, offset, tiles);
            },
            {}};
}

// A folder's mask carried with the paint in the box, and round it with what the styles inside the folder draw as far as `larger`. In the
// box it is as without them, to the last bit.
SelectionMask carryFolderMask(const SelectionMask& mask, const QRect& box, const Shape& shape, const QRect& larger) {
    if (larger == box || !shape.past)
        return transform::carryMask(mask, box, shape.carried, shape.landing);
    const Shape past = shape.past(larger);
    return transform::layCarried(transform::carryMask(mask, larger, past.carried, past.landing), shape.carried(mask), shape.landing);
}

// The whole layer carried, or every layer inside a folder, each with its linked mask, a folder's too.
void carryWhole(LayerNode& n, const QRect& box, const Shape& shape) {
    const QRect masked = box | maskedBox(n);  // before what is inside it moves
    for (LayerNode& child : n.children)
        carryWhole(child, box, shape);
    if (!n.isFolder())
        n.pixels = shape.pixels(n.pixels);
    if (n.mask && n.props.maskLinked)
        n.mask = carryFolderMask(*n.mask, box, shape, masked);
}

// A mask that is the target moves alone, as a layer's pixels do: where it moves from is hidden, as a layer is left transparent.
// A linked layer mask goes with the layer's painting and stays as it was everywhere else (carryMask); when only a selected part
// moves, an active linked mask is first multiplied into the pixels. An unlinked mask stays. A folder's layers go whole, whatever is
// selected, and the selection stays, as when they're moved (moveLayersExactly).
EditResult<> apply(DocumentState& s, LayerId id, const QRect& box, const Shape& shape) {
    LayerNode* n = s.layers.find(id);
    if (onMask(s, id)) {
        n->mask = moveWithin(s, *n->mask, shape.mask, shape.mask);
        return {};
    }
    if (!s.selection || n->isFolder()) {
        carryWhole(*n, box, shape);
        return {};
    }
    if (n->props.maskLinked)
        bakeMask(*n);
    n->pixels = moveWithin(s, n->pixels, shape.pixels, shape.mask);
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

QRect maskedBox(const LayerNode& node) {
    if (!node.isFolder())
        return contentBox(node);
    QRect box;
    for (const LayerNode& child : node.children)
        if (const QRect inside = maskedBox(child); !inside.isEmpty())
            box |= child.props.styles.shows() ? inside.marginsAdded(child.props.styles->reach()) : inside;
    return box;
}

bool holdsHidden(const LayerNode& folder) {
    return std::ranges::any_of(folder.children, [](const LayerNode& child) { return !child.props.visible || holdsHidden(child); });
}

std::optional<EditError> folderRefusal(const LayerNode& folder) {
    if (!folder.props.visible)
        return EditError::LayerHidden;
    if (holdsHidden(folder))
        return EditError::HiddenInTransformedFolder;
    const auto inside = [](const auto& self, const LayerNode& n) -> std::optional<EditError> {
        for (const LayerNode& child : n.children) {
            if (child.isFolder()) {
                if (const auto why = self(self, child))
                    return why;
            } else if (child.props.locked) {
                return EditError::LayerLocked;
            } else if (child.isText()) {
                return EditError::NotForThisLayer;
            }
        }
        return std::nullopt;
    };
    return inside(inside, folder);
}

void transformWhole(LayerNode& node, const QRect& box, const transform::Quad& destination, transform::Interpolation interpolation,
                    double perspective) {
    carryWhole(node, box, shapeOf(box, destination, interpolation, perspective));
}

void transformWhole(LayerNode& node, const QRect& box, const transform::Warp& warp, transform::Interpolation interpolation) {
    carryWhole(node, box, shapeOf(box, warp, interpolation));
}

QRect transformBounds(const DocumentState& s, LayerId id) {
    const LayerNode* n = s.layers.find(id);
    if (n && onMask(s, id))
        return s.selection ? s.selection->bounds(true) : n->mask->storedBounds(true);  // what it keeps past the canvas moves too
    if (!n)
        return {};
    if (n->isFolder())
        return contentBox(*n);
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

bool carriesPattern(const DocumentState& s, LayerId id) {
    const LayerNode* n = s.layers.find(id);
    return !onMask(s, id) && (!s.selection || n->isFolder() || n->isText());
}

QPoint patternMove(const QRect& box, const transform::Quad& destination) {
    const auto middle = [](const transform::Quad& q) { return (q.corner[0] + q.corner[1] + q.corner[2] + q.corner[3]) / 4.0; };
    return (middle(destination) - middle(transform::Quad::of(box))).toPoint();
}

EditResult<> transformLayer(DocumentState& s, LayerId id, const transform::Quad& destination, transform::Interpolation interpolation,
                            double perspective) {
    if (const auto why = transformRefusal(s, id))
        return Failure::failure(*why);
    const QRect box = transformBounds(s, id);
    if (box.isEmpty())
        return Failure::failure(EditError::NoChange);
    if (destination == transform::Quad::of(box))
        return Failure::failure(EditError::NoChange);
    if (carriesPattern(s, id))
        layer_ops::movePatterns(s.layers, {id}, patternMove(box, destination));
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
    return apply(s, id, box, shapeOf(box, destination, interpolation, perspective));
}

EditResult<> warpLayer(DocumentState& s, LayerId id, const transform::Warp& warp, transform::Interpolation interpolation) {
    if (const auto why = transformRefusal(s, id))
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
    return apply(s, id, box, shapeOf(box, warp, interpolation));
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
        if (!node->props.visible)
            return R::failure(EditError::LayerHidden);
        if (holdsHidden(*node))
            return R::failure(EditError::HiddenInMovedFolder);
        collectMoved(*node, moved);
    }
    // A folder's own lock doesn't hold its layers, in painting either.
    for (const LayerId id : moved)
        if (const LayerNode* node = layers.find(id); node->props.locked && !node->isFolder())
            return R::failure(EditError::LayerLocked);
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
        boxes.push_back(maskedBox(*s.layers.find(id)));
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
    if (!moved)
        return Failure::failure(EditError::NoChange);
    layer_ops::movePatterns(s.layers, selected, offset);
    return {};
}

EditResult<> moveLayerExactly(DocumentState& s, LayerId id, transform::Turn turn, const QPoint& offset) {
    if (turn == transform::Turn::None && wholeFolder(s, id))
        return moveLayersExactly(s, {id}, offset);
    if (const auto why = turn == transform::Turn::None ? moveRefusal(s, id) : refusal(s, id))
        return Failure::failure(*why);
    const QRect box = transformBounds(s, id);
    if (box.isEmpty())
        return Failure::failure(EditError::NoChange);
    if (turn == transform::Turn::None && offset.isNull())
        return Failure::failure(EditError::NoChange);
    if (carriesPattern(s, id))
        layer_ops::movePatterns(s.layers, {id}, offset);
    if (s.layers.find(id)->isText() && !onMask(s, id))
        return turn == transform::Turn::None ? moveText(s, id, QPointF(offset)) : Failure::failure(EditError::NotForThisLayer);
    return apply(s, id, box, shapeOf(box, turn, offset));
}

}
