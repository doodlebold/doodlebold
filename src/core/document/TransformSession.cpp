#include "core/document/TransformSession.h"

#include "core/document/LayerOps.h"
#include "core/document/TransformEdits.h"
#include "core/layers/Compositor.h"
#include "core/layers/StyleRender.h"

#include <QPolygonF>
#include <QTransform>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace doodlebold {

namespace {

// Whether a folder holding the layer, at any depth, has its mask on.
bool inMaskedFolder(const LayerStack& layers, LayerId id) {
    for (const LayerNode* folder = layers.parentOf(id); folder && folder != &layers.root(); folder = layers.parentOf(folder->props.id))
        if (folder->activeMask())
            return true;
    return false;
}

// Whether the layer, or a layer or folder inside it, is under a mask of its own that is on and stays where it is (not linked).
bool holdsStillMask(const LayerNode& node) {
    return (node.activeMask() && !node.props.maskLinked) || std::ranges::any_of(node.children, holdsStillMask);
}

using transform::Quad;

constexpr double kSnapDegrees = 15.0;  // Shift while rotating
constexpr double kMinScale = 1e-3;

QPointF meanOf(const Quad& q) {
    QPointF c;
    for (const QPointF& p : q.corner)
        c += p;
    return c / 4.0;
}

double dot(const QPointF& a, const QPointF& b) {
    return a.x() * b.x() + a.y() * b.y();
}

bool nearlyEqual(const transform::Warp& a, const transform::Warp& b) {
    if (a.cells != b.cells)
        return false;
    for (std::size_t i = 0; i < a.point.size(); ++i)
        if (std::abs(a.point[i].x() - b.point[i].x()) > 1e-6 || std::abs(a.point[i].y() - b.point[i].y()) > 1e-6)
            return false;
    return true;
}

// The places round a part of the unit square, from (u0, v0) to (u1, v1), on the warp's surface, `steps` along each side.
QPolygonF ringOf(const transform::WarpSurface& surface, double u0, double v0, double u1, double v1, int steps) {
    QPolygonF out;
    for (int k = 0; k < steps; ++k)
        out << surface.at(u0 + (u1 - u0) * k / steps, v0);
    for (int k = 0; k < steps; ++k)
        out << surface.at(u1, v0 + (v1 - v0) * k / steps);
    for (int k = 0; k < steps; ++k)
        out << surface.at(u1 - (u1 - u0) * k / steps, v1);
    for (int k = 0; k < steps; ++k)
        out << surface.at(u0, v1 - (v1 - v0) * k / steps);
    return out;
}

bool nearlyEqual(const Quad& a, const Quad& b) {
    for (std::size_t i = 0; i < 4; ++i)
        if (std::abs(a.corner[i].x() - b.corner[i].x()) > 1e-6 || std::abs(a.corner[i].y() - b.corner[i].y()) > 1e-6)
            return false;
    return true;
}

Quad translated(const Quad& q, const QPointF& d) {
    Quad out = q;
    for (QPointF& p : out.corner)
        p += d;
    return out;
}

double clampScale(double s) {
    return std::abs(s) < kMinScale ? std::copysign(kMinScale, s == 0.0 ? 1.0 : s) : s;
}

// Resize: scales the quad in its own frame (origin = corner 0, axes = the edges to corners 1 and 3) about the corner or
Quad resized(const Quad& q0, TransformSession::Handle h, const QPointF& p, bool keepRatio) {
    using H = TransformSession::Handle;
    const QPointF o = q0.corner[0];
    const QPointF ux = q0.corner[1] - o, uy = q0.corner[3] - o;
    const double det = ux.x() * uy.y() - ux.y() * uy.x();
    if (std::abs(det) < 1e-9)
        return q0;
    const auto toLocal = [&](const QPointF& d) {
        return QPointF((d.x() * uy.y() - d.y() * uy.x()) / det, (ux.x() * d.y() - ux.y() * d.x()) / det);
    };
    const auto toDoc = [&](const QPointF& st) { return o + st.x() * ux + st.y() * uy; };
    const QPointF lp = toLocal(p - o);
    static const QPointF nominal[4] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};

    double ax = 0, ay = 0, sx = 1, sy = 1;
    switch (h) {
    case H::Corner0:
    case H::Corner1:
    case H::Corner2:
    case H::Corner3: {
        const int i = int(h) - int(H::Corner0);
        const QPointF c = nominal[i], a = nominal[(i + 2) % 4];
        ax = a.x(), ay = a.y();
        sx = (lp.x() - ax) / (c.x() - ax);
        sy = (lp.y() - ay) / (c.y() - ay);
        if (keepRatio)
            sx = sy = std::abs(sx) >= std::abs(sy) ? sx : sy;
        break;
    }
    case H::Edge0: ay = 1, sy = (lp.y() - 1.0) / -1.0; break;  // top edge: the bottom stays
    case H::Edge1: ax = 0, sx = lp.x(); break;                 // right edge: the left stays
    case H::Edge2: ay = 0, sy = lp.y(); break;                 // bottom edge: the top stays
    case H::Edge3: ax = 1, sx = (lp.x() - 1.0) / -1.0; break;  // left edge: the right stays
    default: return q0;
    }
    sx = clampScale(sx), sy = clampScale(sy);
    Quad out;
    for (std::size_t i = 0; i < 4; ++i) {
        const QPointF l = toLocal(q0.corner[i] - o);
        out.corner[i] = toDoc(QPointF(ax + (l.x() - ax) * sx, ay + (l.y() - ay) * sy));
    }
    return out;
}

QRect boundsOf(const Quad& q) {
    double x0 = q.corner[0].x(), x1 = x0, y0 = q.corner[0].y(), y1 = y0;
    for (const QPointF& p : q.corner) {
        x0 = std::min(x0, p.x()), x1 = std::max(x1, p.x());
        y0 = std::min(y0, p.y()), y1 = std::max(y1, p.y());
    }
    return QRect(QPoint(int(std::floor(x0)) - 1, int(std::floor(y0)) - 1), QPoint(int(std::ceil(x1)) + 1, int(std::ceil(y1)) + 1));
}

}

TransformSession::TransformSession(Document& doc, LayerId id, Kind kind, TransformMode mode, const MarqueeOptions& options)
    : m_doc(doc), m_layer(id), m_kind(kind), m_mode(mode), m_options(options), m_projection(doc.size(), doc.background()) {}

EditResult<std::shared_ptr<TransformSession>> TransformSession::beginTransform(Document& doc, LayerId id, TransformMode mode,
                                                                               const MarqueeOptions& options) {
    using R = EditResult<std::shared_ptr<TransformSession>>;
    id = doc.reachLayer(id);  // the current track's own layer, shown (Document::reachLayer)
    if (doc.onBlock(id))
        return R::failure(EditError::InComposite);
    const LayerNode* n = doc.layer(id);
    if (!n)
        return R::failure(EditError::NoSuchLayer);
    const bool onMask = transform_edits::onMask(doc.state(), id);
    if (n->isFolder() && !onMask) {
        if (const auto why = transform_edits::folderRefusal(*n))
            return R::failure(*why);
    } else if (n->isText() && !onMask) {
        return R::failure(EditError::NotForThisLayer);  // Ctrl+T on a text layer is refused; the Move tool moves it
    } else if (n->props.locked) {
        return R::failure(EditError::LayerLocked);
    } else if (!n->props.visible) {
        return R::failure(EditError::LayerHidden);
    }
    if (doc.transformBounds(id).isEmpty())
        return R::failure(EditError::NoChange);
    std::shared_ptr<TransformSession> s(new TransformSession(doc, id, Kind::Transform, mode, options));
    s->begin();
    return R(std::move(s));
}

EditResult<std::shared_ptr<TransformSession>> TransformSession::beginMove(Document& doc, LayerId id, const MarqueeOptions& options) {
    using R = EditResult<std::shared_ptr<TransformSession>>;
    id = doc.reachLayer(id);  // the current track's own layer, shown (Document::reachLayer)
    if (doc.onBlock(id))
        return R::failure(EditError::InComposite);
    const LayerNode* n = doc.layer(id);
    if (!n)
        return R::failure(EditError::NoSuchLayer);
    if (n->isFolder() && !transform_edits::onMask(doc.state(), id))
        return R::failure(EditError::NotARasterLayer);
    if (n->props.locked)
        return R::failure(EditError::LayerLocked);
    if (!n->props.visible)
        return R::failure(EditError::LayerHidden);
    if (doc.transformBounds(id).isEmpty())
        return R::failure(EditError::NoChange);
    std::shared_ptr<TransformSession> s(new TransformSession(doc, id, Kind::Move, options.transformMode, options));
    s->begin();
    return R(std::move(s));
}

EditResult<std::shared_ptr<TransformSession>> TransformSession::beginMoveLayers(Document& doc, const std::vector<LayerId>& selected,
                                                                                const MarqueeOptions& options) {
    using R = EditResult<std::shared_ptr<TransformSession>>;
    std::vector<LayerId> reached;  // the current track's own layers, shown (Document::reachLayer)
    for (const LayerId id : selected)
        reached.push_back(doc.reachLayer(id));
    if (std::ranges::any_of(reached, [&doc](LayerId id) { return doc.onBlock(id); }))
        return R::failure(EditError::InComposite);
    const auto ids = transform_edits::layersToMove(doc.layers(), reached);
    if (!ids)
        return R::failure(ids.error());
    std::shared_ptr<TransformSession> s(new TransformSession(doc, kNoLayer, Kind::Move, options.transformMode, options));
    s->m_selected = reached;
    s->copyTree();
    s->m_selection = doc.selection();
    for (const LayerId id : ids.value()) {
        const LayerNode* n = doc.layer(id);
        const QRect box = transform_edits::maskedBox(*n);
        if (box.isEmpty())
            continue;
        s->m_moved.push_back({id, n->pixels, n->props.maskLinked ? n->mask : std::nullopt, box});
        s->m_box |= transform_edits::contentBox(*n);
    }
    if (s->m_moved.empty())
        return R::failure(EditError::NoChange);
    s->m_quad = Quad::of(QRectF(s->m_box));
    s->m_projection.assign(doc.layersDisplayImage());
    s->m_lastArea = s->m_box.marginsAdded(s->m_stylesReach);
    return R(std::move(s));
}

void TransformSession::begin() {
    m_perspective = std::clamp(m_options.perspective / 100.0, 0.0, 1.0);
    m_box = m_doc.transformBounds(m_layer);
    m_quad = Quad::of(QRectF(m_box));
    layWarp(m_quad, 0.0);
    m_onMask = transform_edits::onMask(m_doc.state(), m_layer);
    const LayerNode* moved = m_doc.layer(m_layer);
    const bool wholeText = moved->isText() && !m_onMask, wholeFolder = moved->isFolder() && !m_onMask;  // these move whole
    m_originalSelection = wholeText || wholeFolder ? std::nullopt : m_doc.selection();
    copyTree();
    const LayerNode* node = m_layers.find(m_layer);
    if (wholeFolder) {
        m_folder = *node;
        m_selection = m_doc.selection();  // shown where it is: it stays
        m_projection.assign(m_doc.layersDisplayImage());
        m_lastArea = m_box.marginsAdded(m_stylesReach);
        return;
    }
    // An unlinked mask stays where it is, and a mask that moves alone is m_maskOriginal.
    m_originalMask = node->props.maskLinked && !m_onMask ? node->mask : std::nullopt;
    m_selection = m_originalSelection;
    if (m_onMask) {
        m_maskOriginal = *node->mask;
        if (m_originalSelection) {
            transform::LiftedMask lifted = transform::liftSelection(m_maskOriginal, *m_originalSelection);
            m_maskPart = std::move(lifted.part);
            m_maskRest = std::move(lifted.rest);
        } else {
            m_maskPart = m_maskOriginal;
            m_maskRest = SelectionMask(m_doc.size());
            m_maskRest.keepOffCanvas();
        }
    } else if (m_original = node->pixels; m_originalSelection) {
        transform::Lifted lifted = transform::liftSelection(m_original, *m_originalSelection);
        m_part = std::move(lifted.part);
        m_rest = std::move(lifted.rest);
    } else {
        m_part = m_original;
        m_rest = TiledImage(m_doc.size());
    }
    m_projection.assign(m_doc.layersDisplayImage());
    m_lastArea = m_box.marginsAdded(m_stylesReach);
}

// The tree as the canvas shows it, with the layer's linked mask baked in when only its selected part moves, as the commit does
// (TransformEdits::apply).
void TransformSession::copyTree() {
    m_layers = m_doc.displayLayers();
    m_underlayKey = m_doc.underlayKey();
    if (LayerNode* node = m_layers.find(m_layer); node && m_originalSelection && node->props.maskLinked && !m_onMask)
        bakeMask(*node);
    takeStyles();
}

void TransformSession::takeStyles() {
    m_styles.clear();
    m_stylesReach = {};
    m_styled = false;
    if (!styles::anyShown(m_layers.root().children))
        return;
    const auto take = [this](const auto& self, const LayerNode& n) -> void {
        if (n.props.styles)
            m_styles.push_back({n.props.id, n.props.styles});
        m_styled = m_styled || n.props.styles.shows();
        const QMargins reach = styles::reachOf(m_layers, n.props.id);
        m_stylesReach = {std::max(m_stylesReach.left(), reach.left()), std::max(m_stylesReach.top(), reach.top()),
                         std::max(m_stylesReach.right(), reach.right()), std::max(m_stylesReach.bottom(), reach.bottom())};
        for (const LayerNode& child : n.children)
            self(self, child);
    };
    for (const LayerId id : layer_ops::topMost(m_layers, m_selected.empty() ? std::vector{m_layer} : m_selected))
        if (const LayerNode* n = m_layers.find(id)) {
            take(take, *n);
            for (const LayerNode* f = m_layers.parentOf(id); f && f->props.id != kNoLayer; f = m_layers.parentOf(f->props.id))
                m_styled = m_styled || f->props.styles.shows();
        }
    m_patternsMove = !m_selected.empty() || transform_edits::carriesPattern(m_doc.state(), m_layer);
}

// What moves shows its styles at rest, its patterns where the commit will leave them. While it is dragged they aren't made again, for
// that would hold each step back: the GPU's preview and a move carry a picture of them (withStyles), and the CPU's transform goes without.
void TransformSession::putStyles(bool shown) {
    if (m_styles.empty())
        return;
    for (const MovedStyles& of : m_styles)
        if (LayerNode* n = m_layers.find(of.id))
            n->props.styles = shown ? of.styles : LayerStylesRef();
    if (!shown || !m_patternsMove || warping())
        return;
    const QPoint offset = m_kind == Kind::Move ? m_offset : transform_edits::patternMove(m_box, m_quad);
    layer_ops::movePatterns(m_layers, m_selected.empty() ? std::vector{m_layer} : m_selected, offset);
}

LayerStack TransformSession::styledTree() const {
    LayerStack tree = m_layers;
    for (const MovedStyles& of : m_styles)
        if (LayerNode* n = tree.find(of.id))
            n->props.styles = of.styles;
    return tree;
}

namespace {

// The layer as it is on its own: how it is laid on others is left to who draws its picture.
LayerNode alone(LayerNode n) {
    n.props.opacity = 100;
    n.props.visible = true;
    n.props.clipping = false;
    n.props.mode = BlendMode::Normal;
    return n;
}

}

// The lifted layer or folder as one picture with its styles, and with those of the folders it is in as if it were alone in them.
TiledImage TransformSession::withStyles(LayerNode lifted) const {
    LayerNode shown = alone(std::move(lifted));
    for (const LayerNode* f = m_layers.parentOf(m_layer); f && f->props.id != kNoLayer; f = m_layers.parentOf(f->props.id)) {
        if (!f->props.styles.shows())
            continue;
        LayerNode around;
        around.props = f->props;
        around.children.push_back(std::move(shown));
        shown = alone(std::move(around));
    }
    return Compositor::flatten({&shown}, m_doc.size());
}

// A mask that stays while its layer moves changes the styles' shape at each step, and layers clipped to a picture would show on its
// shadow too: those go without their styles until the drag ends.
void TransformSession::bakeMovedStyles(const std::vector<LayerNode>& nodes, bool moving) {
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        const LayerNode& n = nodes[i];
        const bool moves =
            moving || (m_selected.empty() ? n.props.id == m_layer : std::ranges::find(m_selected, n.props.id) != m_selected.end());
        if (!moves || !n.props.styles.shows()) {
            bakeMovedStyles(n.children, moves);
            continue;
        }
        if (holdsStillMask(n) || (i + 1 < nodes.size() && nodes[i + 1].props.clipping))
            continue;
        const LayerNode shown = alone(n);
        TiledImage pixels = Compositor::flatten({&shown}, m_doc.size());
        const QRect box = pixels.contentBounds(false);
        m_pictures->push_back({n.props.id, std::move(pixels), box});
    }
}

void TransformSession::showMovedStyles() {
    if (!m_pictures) {
        m_pictures.emplace();
        bakeMovedStyles(m_doc.displayLayers().root().children, false);
    }
    m_dragTree = m_layers;
    for (const StyledPicture& picture : *m_pictures) {
        LayerNode* n = m_dragTree->find(picture.id);
        if (!n)
            continue;
        LayerNode moved;
        moved.props = n->props;
        moved.props.kind = LayerKind::Raster;
        if (moved.props.mode == BlendMode::PassThrough)
            moved.props.mode = BlendMode::Normal;  // a folder's alone
        moved.pixels = transform::moveExactly(picture.pixels, picture.box, transform::Turn::None, m_offset);
        *n = std::move(moved);
    }
}

bool TransformSession::followUnderlay() {
    // A tree without the moved layers is never copied: the session's own copy keeps them until the canvas cancels it.
    if (m_doc.underlayKey() == m_underlayKey || !layersPresent())
        return false;
    copyTree();
    m_floating.reset();
    m_pictures.reset();
    refreshCpu(m_dragging);
    m_projection.invalidate(m_doc.rect());
    m_dirty |= m_doc.rect();
    return true;
}

bool TransformSession::layersPresent() const {
    const auto present = [&](LayerId id) { return m_doc.layer(id) != nullptr; };
    if (!m_moved.empty())
        return std::ranges::all_of(m_selected, present) &&
               std::ranges::all_of(m_moved, [&](const MovedLayer& moved) { return present(moved.id); });
    const LayerNode* node = m_doc.layer(m_layer);
    return node && (!m_onMask || node->mask);
}

void TransformSession::setOptions(const MarqueeOptions& options) {
    MarqueeOptions others = options;
    others.perspective = m_options.perspective;
    const bool perspectiveAlone = others == m_options && options.perspective != m_options.perspective;
    const bool freshGrid = options.warpCells != m_options.warpCells;
    m_options = options;
    m_perspective = std::clamp(options.perspective / 100.0, 0.0, 1.0);
    if (warping() && perspectiveAlone)
        return;  // the grid carries the picture; the perspective acts again on leaving Warp
    if (warping() && freshGrid)
        layWarp(m_warpBase, m_warpBasePerspective);
    if (perspectiveAlone && !m_dragging && m_kind != Kind::Move && !isIdentity()) {
        perspectiveStep();
        return;
    }
    changed();
}

// The Perspective slider moving reshapes the picture as a handle drag does, a step at a time, so each step is drawn as a drag step
// is: by the GPU, or on the CPU in the Dragging quality. Resampling each in the Preview quality on the interface's thread took
// 77 ms a step for a 2000 x 1400 selection in Bicubic (23 ms in Nearest), and the slider fell far behind. settlePreview() brings
// the Preview quality once it stops, the same pixels as resampling there at once.
void TransformSession::perspectiveStep() {
    if (m_gpuEnabled) {
        m_gpuStale = true;
        ++m_gpuSteps;
        return;
    }
    refreshCpu(true);
    m_draftPreview = true;
}

void TransformSession::setMode(TransformMode mode) {
    const bool was = warping();
    m_mode = mode;
    if (warping() == was)
        return;
    if (warping())
        layWarp(m_quad, m_perspective);
    else
        m_quad = m_warp.corners();
    changed();
}

void TransformSession::layWarp(const Quad& base, double perspective) {
    m_warpBase = base;
    m_warpBasePerspective = perspective;
    m_warp = transform::Warp::over(m_box, base, perspective, m_options.warpCells);
    m_quad = m_warp.corners();
}

void TransformSession::setPerspective(double p) {
    p = std::clamp(p, 0.0, 1.0);
    if (p == m_perspective)
        return;
    m_perspective = p;
    changed();
}

bool TransformSession::isIdentity() const {
    if (m_kind == Kind::Move)
        return m_offset.isNull();
    if (warping())
        return nearlyEqual(m_warp, transform::Warp::over(m_box, Quad::of(QRectF(m_box)), 0.0, m_warp.cells));
    return nearlyEqual(m_quad, Quad::of(QRectF(m_box)));  // perspective only acts on a box that is no longer a rectangle
}

void TransformSession::reset() {
    m_quad = Quad::of(QRectF(m_box));
    layWarp(m_quad, 0.0);
    m_offset = {};
    m_dragging = false;
    changed();
}

QPointF TransformSession::centre() const {
    return meanOf(m_quad);
}

QRect TransformSession::coveredArea() const {
    if (m_kind == Kind::Move)
        return m_box | m_box.translated(m_offset);
    if (warping())
        return m_box | transform::landingBounds(m_box, m_warp, m_options.final);
    // The Final quality's soft edge reaches farthest past the quad; the Preview and Dragging ones, never smoother, no farther.
    return m_box | boundsOf(m_quad) | transform::landingBounds(m_box, m_quad, m_options.final, m_perspective);
}

QPointF TransformSession::handlePosition(Handle h) const {
    const int c = int(h) - int(Handle::Corner0);
    if (c >= 0 && c < 4)
        return m_quad.corner[std::size_t(c)];
    const int e = int(h) - int(Handle::Edge0);
    if (e >= 0 && e < 4)
        return (m_quad.corner[std::size_t(e)] + m_quad.corner[std::size_t((e + 1) % 4)]) / 2.0;
    return centre();
}

TransformSession::Handle TransformSession::hitTest(const QPointF& doc, double docPerPixel) const {
    if (m_kind == Kind::Move)
        return Handle::Inside;
    const double r = kHandleRadius * docPerPixel;
    const auto near = [&](const QPointF& p) { return std::hypot(p.x() - doc.x(), p.y() - doc.y()) <= r; };
    for (int i = 0; i < 4; ++i)
        if (near(m_quad.corner[std::size_t(i)]))
            return Handle(int(Handle::Corner0) + i);
    for (int i = 0; i < 4; ++i)
        if (near(handlePosition(Handle(int(Handle::Edge0) + i))))
            return Handle(int(Handle::Edge0) + i);
    const QPolygonF poly({m_quad.corner[0], m_quad.corner[1], m_quad.corner[2], m_quad.corner[3]});
    return poly.containsPoint(doc, Qt::OddEvenFill) ? Handle::Inside : Handle::Outside;
}

TransformSession::WarpHit TransformSession::warpHitTest(const QPointF& doc, double docPerPixel) const {
    WarpHit hit;
    double nearest = kHandleRadius * docPerPixel;
    for (std::size_t i = 0; i < m_warp.point.size(); ++i)
        if (const double d = std::hypot(m_warp.point[i].x() - doc.x(), m_warp.point[i].y() - doc.y()); d <= nearest) {
            nearest = d;
            hit = {WarpHit::Kind::Point, int(i)};
        }
    if (hit.kind != WarpHit::Kind::None)
        return hit;
    const transform::WarpSurface surface(m_warp);
    const int n = m_warp.cells;
    for (int c = n * n - 1; c >= 0; --c) {
        const int i = c % n, j = c / n;
        if (ringOf(surface, double(i) / n, double(j) / n, double(i + 1) / n, double(j + 1) / n, kWarpStepsPerCell)
                .containsPoint(doc, Qt::WindingFill))
            return {WarpHit::Kind::Cell, c};
    }
    return hit;
}

std::function<QPointF(const QPointF&)> TransformSession::floatingLanding() const {
    if (warping())
        return transform::pointLanding(m_box, m_warp);
    return transform::pointLanding(m_box, floatingQuad(), m_perspective);
}

QPolygonF TransformSession::floatingOutline() const {
    if (warping())
        return ringOf(transform::WarpSurface(m_warp), 0.0, 0.0, 1.0, 1.0, kWarpStepsPerCell * m_warp.cells);
    const Quad q = floatingQuad();
    return QPolygonF({q.corner[0], q.corner[1], q.corner[2], q.corner[3]});
}

void TransformSession::beginWarpDrag(const WarpHit& hit, const QPointF& start) {
    beginDrag(Handle::None, start);
    m_warpHit = hit;
    m_dragWarp = m_warp;
}

void TransformSession::dragWarp(const QPointF& delta) {
    if (m_warpHit.kind == WarpHit::Kind::None)
        return;
    m_warp = m_dragWarp;
    if (m_warpHit.kind == WarpHit::Kind::Point) {
        m_warp.point[std::size_t(m_warpHit.index)] += delta;
    } else {
        const int n = m_warp.cells, i = m_warpHit.index % n, j = m_warpHit.index / n;
        // A grid of one cell moves whole, as a drag inside the box does: by whole pixels, so the picture isn't softened.
        const QPointF by = n == 1 ? QPointF(std::round(delta.x()), std::round(delta.y())) : delta;
        for (const QPoint corner : {QPoint(0, 0), QPoint(1, 0), QPoint(1, 1), QPoint(0, 1)})
            m_warp.at(i + corner.x(), j + corner.y()) += by;
    }
    m_quad = m_warp.corners();
    changed();
}

void TransformSession::beginDrag(Handle h, const QPointF& start) {
    m_dragging = true;
    if (!m_dragBusy)
        m_dragBusy.emplace();
    m_handle = h;
    m_dragStart = start;
    m_dragQuad = m_quad;
    m_dragOffset = m_offset;
}

void TransformSession::dragTo(const QPointF& pos, Qt::KeyboardModifiers mods) {
    if (!m_dragging)
        return;
    const QPointF delta = pos - m_dragStart;
    if (m_kind == Kind::Move) {
        m_offset = m_dragOffset + QPoint(int(std::lround(delta.x())), int(std::lround(delta.y())));
        changed();
        return;
    }
    if (warping()) {
        dragWarp(delta);
        return;
    }
    const bool shift = mods & Qt::ShiftModifier;
    const Handle h = m_handle;
    Quad q = m_dragQuad;
    if (h == Handle::None) {
        return;
    }
    if (h == Handle::Inside) {
        // By whole pixels, as a Move: the smooth qualities would soften a layer only slid by a fraction of one.
        q = translated(m_dragQuad, QPointF(std::round(delta.x()), std::round(delta.y())));
    } else if (m_mode == TransformMode::Rotate) {
        const QPointF c = meanOf(m_dragQuad);
        const QPointF a = m_dragStart - c, b = pos - c;
        if (std::hypot(a.x(), a.y()) > 1e-6 && std::hypot(b.x(), b.y()) > 1e-6) {
            double deg = (std::atan2(b.y(), b.x()) - std::atan2(a.y(), a.x())) * 180.0 / std::numbers::pi;
            if (shift)
                deg = std::round(deg / kSnapDegrees) * kSnapDegrees;
            q = m_dragQuad.transformed(QTransform().translate(c.x(), c.y()).rotate(deg).translate(-c.x(), -c.y()));
        }
    } else if (m_mode == TransformMode::Resize) {
        q = resized(m_dragQuad, h, pos, shift);
    } else {  // Freeform, Deform
        const int c = int(h) - int(Handle::Corner0);
        const int e = int(h) - int(Handle::Edge0);
        if (c >= 0 && c < 4) {
            q.corner[std::size_t(c)] += delta;
        } else if (e >= 0 && e < 4) {
            const std::size_t i = std::size_t(e), j = std::size_t((e + 1) % 4);
            QPointF move = delta;
            if (m_mode == TransformMode::Freeform) {  // stretch: only the part of the drag across the edge
                const QPointF edge = m_dragQuad.corner[j] - m_dragQuad.corner[i];
                QPointF n(edge.y(), -edge.x());
                const double len = std::hypot(n.x(), n.y());
                if (len < 1e-9)
                    return;
                n /= len;
                const QPointF mid = (m_dragQuad.corner[i] + m_dragQuad.corner[j]) / 2.0;
                if (dot(n, mid - meanOf(m_dragQuad)) < 0)
                    n = -1.0 * n;
                move = dot(delta, n) * n;
            }
            q.corner[i] += move;
            q.corner[j] += move;
        }
    }
    m_quad = q;
    changed();
}

void TransformSession::endDrag() {
    if (!m_dragging)
        return;
    m_dragging = false;
    m_dragBusy.reset();
    m_handle = Handle::None;
    m_warpHit = {};
    if (!m_gpuEnabled || m_gpuStale)
        refreshCpu(false);  // back to the Preview quality
}

// The layer moves under its own mask, which is on and stays where it is, or a layer inside the folder does (setGpuPreview).
bool TransformSession::underStillMask() const {
    const LayerNode* node = m_layers.find(m_layer);
    return node && holdsStillMask(*node);
}

void TransformSession::setGpuPreview(bool on) {
    on = on && m_moved.empty() && !m_onMask && !inMaskedFolder(m_layers, m_layer) && !underStillMask();
    if (on == m_gpuEnabled)
        return;
    m_gpuEnabled = on;
    if (!on && m_gpuStale)
        refreshCpu(false);
}

// The folder as one layer, its layers and its mask made into a picture once, which the GPU then draws as it draws a lifted layer: a
// step costs the same however many layers are inside.
FloatingPreview TransformSession::floatingFolder() const {
    LayerNode picture;
    if (m_styled) {
        picture.pixels = withStyles(*m_folder);
    } else {
        std::vector<const LayerNode*> inside;
        for (const LayerNode& child : m_folder->children)
            inside.push_back(&child);
        picture.pixels = Compositor::flatten(inside, m_doc.size());
        picture.mask = m_folder->mask;
        picture.props.maskEnabled = m_folder->props.maskEnabled;
        bakeMask(picture);
    }
    LayerStack tree = m_layers;
    LayerNode empty;
    empty.props = m_folder->props;
    empty.props.kind = LayerKind::Raster;
    empty.props.mode = BlendMode::Normal;  // Pass Through is a folder's alone
    *tree.find(m_layer) = std::move(empty);
    return buildFloatingPreview(tree, m_layer, TiledImage(m_doc.size()), picture.pixels, m_box, m_doc.background(), m_stylesReach);
}

const FloatingPreview& TransformSession::floatingPreview() {
    if (!m_floating && m_folder)
        m_floating = floatingFolder();
    if (!m_floating) {
        // The GPU draws the lifted pixels through the quad; a mask moves with them, so it is multiplied in for the preview.
        const LayerStack tree = styledTree();
        const LayerNode* node = tree.find(m_layer);
        LayerNode masked;
        masked.pixels = m_part;
        masked.mask = m_originalMask;
        masked.props.maskEnabled = node && node->props.maskEnabled;
        bakeMask(masked);
        if (node && m_styled) {
            masked.mask.reset();
            masked.props.styles = node->props.styles;
            masked.pixels = withStyles(masked);
        }
        m_floating = buildFloatingPreview(tree, m_layer, m_rest, masked.pixels, m_box, m_doc.background(), m_stylesReach);
    }
    return *m_floating;
}

transform::Quad TransformSession::floatingQuad() const {
    if (m_kind == Kind::Move)
        return Quad::of(QRectF(m_box.translated(m_offset)));
    return m_quad;
}

transform::Interpolation TransformSession::floatingQuality() const {
    if (m_kind == Kind::Move)
        return transform::Interpolation::Nearest;
    return transform::interactiveQuality(m_options.final, m_options.preview, m_options.dragging, true);
}

// A folder waits for the drag's end: resampling every layer inside took 1.26 s for ten of 3000 x 3000, which froze the drag each time
// the pointer rested, where a step takes the GPU 0.8 ms.
void TransformSession::settlePreview() {
    if (m_folder && m_dragging)
        return;
    if (m_gpuStale || m_draftPreview)
        refreshCpu(false);
}

void TransformSession::changed() {
    // Dragging with the GPU preview on: only the quad moved, the owner draws it. (Back at the untransformed shape the
    if (m_gpuEnabled && m_dragging && !isIdentity()) {
        m_gpuStale = true;
        ++m_gpuSteps;
        return;
    }
    refreshCpu(m_dragging);
}

void TransformSession::refreshCpu(bool dragQuality) {
    m_gpuStale = false;
    m_draftPreview = false;
    ++m_cpuPreviews;
    for (const MovedLayer& moved : m_moved) {
        LayerNode* layer = m_layers.find(moved.id);
        if (!layer)
            continue;  // followUnderlay never copies a tree without it; a layer gone all the same is not reached for
        if (!layer->isFolder())
            layer->pixels = transform::moveExactly(moved.pixels, moved.box, transform::Turn::None, m_offset);
        if (moved.mask)
            layer->mask = transform::carryMask(
                *moved.mask, moved.box,
                [&](const SelectionMask& m) { return transform::moveExactly(m, moved.box, transform::Turn::None, m_offset); },
                [&](const SelectionMask& like, const std::vector<TileCoord>& tiles) {
                    return transform::landingOf(like, moved.box, transform::Turn::None, m_offset, tiles);
                });
    }
    LayerNode* node = m_layers.find(m_layer);
    if (!m_moved.empty()) {
        // Done above.
    } else if (!node) {
        // As for the layers moved together: never copied without it, and not reached for if gone all the same.
    } else if (m_folder) {
        *node = *m_folder;
        const transform::Interpolation q =
            transform::interactiveQuality(m_options.final, m_options.preview, m_options.dragging, dragQuality);
        if (!isIdentity() && warping())
            transform_edits::transformWhole(*node, m_box, m_warp, q);
        else if (!isIdentity())
            transform_edits::transformWhole(*node, m_box, m_quad, q, m_perspective);
    } else if (isIdentity()) {
        if (m_onMask)
            node->mask = m_maskOriginal;
        else
            node->pixels = m_original;
        if (m_originalMask)
            node->mask = m_originalMask;
        m_selection = m_originalSelection;
    } else if (m_kind == Kind::Move) {
        if (m_onMask)
            node->mask = transform::composeOver(m_maskRest, transform::moveExactly(m_maskPart, m_box, transform::Turn::None, m_offset));
        else
            node->pixels = transform::composeOver(m_rest, transform::moveExactly(m_part, m_box, transform::Turn::None, m_offset));
        if (m_originalMask)
            node->mask = transform::carryMask(
                *m_originalMask, m_box,
                [&](const SelectionMask& m) { return transform::moveExactly(m, m_box, transform::Turn::None, m_offset); },
                [&](const SelectionMask& like, const std::vector<TileCoord>& tiles) {
                    return transform::landingOf(like, m_box, transform::Turn::None, m_offset, tiles);
                });
        if (m_originalSelection) {
            SelectionMask moved = transform::moveExactly(*m_originalSelection, m_box, transform::Turn::None, m_offset);
            m_selection = moved.isEmpty() ? std::nullopt : std::optional<SelectionMask>(std::move(moved));
        }
    } else {
        const transform::Interpolation q =
            transform::interactiveQuality(m_options.final, m_options.preview, m_options.dragging, dragQuality);
        const bool warp = warping();
        const auto pixels = [&](const TiledImage& p) {
            return warp ? transform::resample(p, m_box, m_warp, q) : transform::resample(p, m_box, m_quad, q, m_perspective);
        };
        const auto mask = [&](const SelectionMask& m) {
            return warp ? transform::resample(m, m_box, m_warp, q) : transform::resample(m, m_box, m_quad, q, m_perspective);
        };
        if (m_onMask)
            node->mask = transform::composeOver(m_maskRest, mask(m_maskPart));
        else
            node->pixels = transform::composeOver(m_rest, pixels(m_part));
        if (m_originalMask)
            node->mask = transform::carryMask(
                *m_originalMask, m_box,
                [&](const SelectionMask& m) {
                    return warp ? transform::resampleCarried(m, m_box, m_warp, q)
                                : transform::resampleCarried(m, m_box, m_quad, q, m_perspective);
                },
                [&](const SelectionMask& like, const std::vector<TileCoord>& tiles) {
                    return warp ? transform::landingOf(like, m_box, m_warp, q, tiles)
                                : transform::landingOf(like, m_box, m_quad, q, m_perspective, tiles);
                });
        if (m_originalSelection) {
            SelectionMask moved = mask(*m_originalSelection);
            m_selection = moved.isEmpty() ? std::nullopt : std::optional<SelectionMask>(std::move(moved));
        }
    }
    m_dragTree.reset();
    putStyles(!dragQuality || isIdentity());
    if (dragQuality && m_kind == Kind::Move && !isIdentity() && !m_styles.empty() && !m_onMask && !m_originalSelection)
        showMovedStyles();
    const QRect covered = coveredArea().marginsAdded(m_stylesReach);
    const QRect area = (m_lastArea | covered).intersected(m_doc.rect());
    m_lastArea = covered;
    m_projection.invalidate(area);
    m_dirty |= area;
}

const QImage& TransformSession::image() {
    return m_projection.image(m_dragTree ? *m_dragTree : m_layers);
}

QRect TransformSession::takeDirty() {
    const QRect r = m_dirty;
    m_dirty = QRect();
    return r;
}

EditResult<> TransformSession::commit() {
    if (isIdentity())
        return EditResult<>::failure(EditError::NoChange);
    // The session is spent after this, so its picture goes first: the document's own, which it may still share, then has no sharer
    // left and is recomposited in place, without a copy.
    m_projection.release();
    if (!m_moved.empty())
        return m_doc.moveLayersExactly(m_selected, m_offset);
    if (m_kind == Kind::Move)
        return m_doc.moveLayerExactly(m_layer, transform::Turn::None, m_offset);
    if (warping())
        return m_doc.warpLayer(m_layer, m_warp, m_options.final);
    return m_doc.transformLayer(m_layer, m_quad, m_options.final, m_perspective);
}

}
