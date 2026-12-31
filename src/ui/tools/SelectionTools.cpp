#include "ui/tools/SelectionTools.h"

#include "core/document/Document.h"
#include "core/document/TransformSession.h"
#include "core/selection/MagicWand.h"
#include "core/tools/ToolBox.h"
#include "ui/tools/SelectionOverlay.h"

#include <QApplication>
#include <QCoreApplication>
#include <QKeyEvent>
#include <QPainter>
#include <QUndoStack>

#include <algorithm>
#include <cmath>
#include <utility>

namespace doodlebold {

namespace {

QString tr(const char* text) {
    return QCoreApplication::translate("SelectionTools", text);
}

QPointF pixelCentre(const QPoint& p) {
    return QPointF(p.x() + 0.5, p.y() + 0.5);
}

void report(ToolHost& host, const EditResult<>& r) {
    if (!r && r.error() != EditError::NoChange)
        host.toolMessage(describe(r.error()));
}

bool isMoveGesture(Qt::KeyboardModifiers mods) {
    return (mods & Qt::ControlModifier) && (mods & Qt::ShiftModifier) && !(mods & Qt::AltModifier);
}

// A press with none of the keys that combine selections (or, with Ctrl+Shift, move from anywhere): inside the selection, it moves it.
bool isPlain(Qt::KeyboardModifiers mods) {
    return !(mods & (Qt::ShiftModifier | Qt::AltModifier | Qt::ControlModifier));
}

bool selectedAt(const Document& doc, const QPointF& docPos) {
    return doc.selection() && doc.selection()->at(int(std::floor(docPos.x())), int(std::floor(docPos.y()))) > 0;
}

// A press of the Rectangle or the Lasso is a drag, which selects, once the pointer has gone Qt's start-drag distance from it on
// screen; short of that it's a tap, which never selects. A pen's tap wanders a few pixels before it lifts, and a mouse's can too.
// Qt's distance is the platform's (and the user's) own line between a click and a drag, which the Layers panel and the tool tray
// already use; measured on screen, so a tap is a tap at any zoom.
bool pastDragDistance(const QPointF& pressWidget, const QPointF& widget) {
    return QLineF(pressWidget, widget).length() >= QApplication::startDragDistance();
}

// "Move the Outline Only", shared by the Rectangle and the Lasso: on, a drag that would move the selected pixels moves only the
// selection's outline, while there is a selection to move.
bool movesOutlineOnly(ToolHost& host) {
    return host.toolBox()->fixedOptions().marquee.moveOutlineOnly && host.toolDocument()->selection();
}

// How far a drag of the outline alone has gone, in whole pixels, as the pixels' own move.
QPoint outlineShiftOf(const QPointF& from, const QPointF& to) {
    const QPointF d = to - from;
    return QPoint(int(std::lround(d.x())), int(std::lround(d.y())));
}

// The selection moved by `shift`, one undo step; the pixels stay.
void commitOutlineMove(ToolHost& host, const QPoint& shift) {
    Document* doc = host.toolDocument();
    if (!shift.isNull() && doc->selection())
        report(host, doc->setSelection(transform::moveExactly(*doc->selection(), doc->rect(), transform::Turn::None, shift),
                                       selection::CombineMode::Replace, tr("Move Selection")));
    host.toolChanged();
}
}

QPoint ToolPointer::pixel() const {
    return QPoint(int(std::floor(doc.x())), int(std::floor(doc.y())));
}

selection::CombineMode combineModeFor(Qt::KeyboardModifiers mods) {
    const bool shift = mods & Qt::ShiftModifier, alt = mods & Qt::AltModifier;
    if (shift && alt)
        return selection::CombineMode::Intersect;
    if (shift)
        return selection::CombineMode::Add;
    if (alt)
        return selection::CombineMode::Subtract;
    return selection::CombineMode::Replace;
}

void MarqueeTool::press(const ToolPointer& p) {
    m_mods = p.modifiers;
    Document* doc = host().toolDocument();
    const MarqueeOptions& options = host().toolBox()->fixedOptions().marquee;
    if (isMoveGesture(p.modifiers) || (options.cutAndMove && isPlain(p.modifiers) && selectedAt(*doc, p.doc))) {
        if (movesOutlineOnly(host())) {
            m_state = State::MovingOutline;
            m_outlineFrom = p.doc;
            m_outlineShift = QPoint();
            return;
        }
        if (host().startMoveSession()) {
            host().session()->beginDrag(TransformSession::Handle::Inside, p.doc);
            m_state = State::Moving;
        }
        return;
    }
    m_state = State::Selecting;
    m_anchor = m_current = p.pixel();
    m_pressWidget = p.widget;
    m_dragged = false;
    m_shiftHeld = p.modifiers & Qt::ShiftModifier;
    m_squareArmed = !m_shiftHeld;  // Shift at the press is Add; it squares only once let go and pressed again
    host().toolChanged();
}

void MarqueeTool::move(const ToolPointer& p) {
    if (m_state == State::Selecting) {
        m_current = p.pixel();
        m_dragged = m_dragged || pastDragDistance(m_pressWidget, p.widget);
        followPointerShift(p);
    } else if (m_state == State::Moving) {
        // The session can go under a drag (copy, cut, paste and the layer turns commit it first); the move then just ends.
        if (TransformSession* s = host().session())
            s->dragTo(p.doc, p.modifiers);
    } else if (m_state == State::MovingOutline) {
        m_outlineShift = outlineShiftOf(m_outlineFrom, p.doc);
    }
    host().toolChanged();
}

void MarqueeTool::release(const ToolPointer& p) {
    const State state = m_state;
    m_state = State::Idle;
    if (state == State::Moving) {
        if (TransformSession* s = host().session()) {
            s->endDrag();
            host().finishSession(true);
        }
        return;
    }
    if (state == State::MovingOutline) {
        commitOutlineMove(host(), std::exchange(m_outlineShift, QPoint()));
        return;
    }
    if (state != State::Selecting)
        return;
    m_current = p.pixel();
    m_dragged = m_dragged || pastDragDistance(m_pressWidget, p.widget);
    followPointerShift(p);
    Document* doc = host().toolDocument();
    const selection::CombineMode mode = combineModeFor(m_mods);
    if (!m_dragged) {
        if (mode == selection::CombineMode::Replace)
            report(host(), doc->deselect());
    } else {
        report(host(), doc->setSelection(selection::marquee(doc->size(), m_anchor, corner()), mode));
    }
    host().toolChanged();
}

bool MarqueeTool::keyPress(QKeyEvent* e) {
    if (e->key() == Qt::Key_Escape && isActive()) {
        cancel();
        return true;
    }
    return false;
}

void MarqueeTool::cancel() {
    // Idle before the session ends: ending it cancels the active tool, which is this one again.
    const State state = m_state;
    m_state = State::Idle;
    m_outlineShift = QPoint();
    if (state == State::Moving) {
        if (TransformSession* s = host().session())
            s->endDrag();
        host().finishSession(false);
    }
    host().toolChanged();
}

// A new selection in Replace mode takes the old one's place from the press; Add, Subtract and Intersect combine with it, so
// it stays shown.
bool MarqueeTool::hidesSelection() const {
    return m_state == State::Selecting && combineModeFor(m_mods) == selection::CombineMode::Replace;
}

void MarqueeTool::modifiersChanged(Qt::KeyboardModifiers mods) {
    if (m_state == State::Selecting)
        followShift(mods & Qt::ShiftModifier);
}

void MarqueeTool::followShift(bool held) {
    m_shiftHeld = held;
    if (!held)
        m_squareArmed = true;
}

// The mouse's events carry the keys. A pen's may not know of Shift held on the keyboard, so for the pen only a Shift it reports
// counts, and the key's own events (modifiersChanged) say when it's let go.
void MarqueeTool::followPointerShift(const ToolPointer& p) {
    const bool shift = p.modifiers & Qt::ShiftModifier;
    if (shift || p.sample.kind == PointerKind::Mouse)
        followShift(shift);
}

// The dragged corner: the pointer's pixel, or with Shift pressed during the drag a square's, from the anchor towards the pointer,
// its side the longer of the two, in the pointer's quadrant. selection::marquee clamps it to the canvas, as it does the rectangle.
QPoint MarqueeTool::corner() const {
    if (!m_shiftHeld || !m_squareArmed)
        return m_current;
    const QPoint d = m_current - m_anchor;
    const int side = std::max(std::abs(d.x()), std::abs(d.y()));
    return m_anchor + QPoint(d.x() < 0 ? -side : side, d.y() < 0 ? -side : side);
}

QRect MarqueeTool::dragRect() const {
    const QPoint c = corner();
    return QRect(QPoint(std::min(m_anchor.x(), c.x()), std::min(m_anchor.y(), c.y())),
                 QPoint(std::max(m_anchor.x(), c.x()), std::max(m_anchor.y(), c.y())));
}

void MarqueeTool::paintOverlay(QPainter& painter, const QTransform& docToWidget) {
    if (m_state != State::Selecting || !m_dragged)  // a tap shows no rectangle: it won't select one
        return;
    const QRect r = dragRect();
    QPainterPath path;
    path.addPolygon(docToWidget.map(QPolygonF(QRectF(r.left(), r.top(), r.width(), r.height()))));
    path.closeSubpath();
    paintAnts(painter, path, 0);
}

Qt::CursorShape MarqueeTool::cursor(const QPointF& doc) const {
    Document* d = host().toolDocument();
    const MarqueeOptions& options = host().toolBox()->fixedOptions().marquee;
    if (options.cutAndMove && selectedAt(*d, doc))
        return Qt::SizeAllCursor;
    return Qt::CrossCursor;
}

void LassoTool::addPoint(const QPointF& docPos, PointerKind kind) {
    const bool pen = kind == PointerKind::Pen || kind == PointerKind::Eraser;
    const QPointF c = pen ? docPos : pixelCentre(QPoint(int(std::floor(docPos.x())), int(std::floor(docPos.y()))));
    if (m_path.isEmpty() || QLineF(m_path.last(), c).length() >= (pen ? 0.25 : 1.0))
        m_path << c;
}

void LassoTool::press(const ToolPointer& p) {
    // A move whose release never came (another tool took over under the drag) leaves nothing behind, as the Marquee's state.
    m_moving = m_movingOutline = false;
    m_movePress.reset();
    if (!m_started && isMoveGesture(p.modifiers)) {
        startMove(p.doc);
        return;
    }
    if (!m_started && isPlain(p.modifiers) && selectedAt(*host().toolDocument(), p.doc)) {
        m_movePress = p;
        host().toolChanged();
        return;
    }
    pressPath(p);
}

// A move starts only once a press inside the selection is a drag: a click there begins a Polygonal outline, and a tap selects
// nothing, as anywhere else.
void LassoTool::startMove(const QPointF& from) {
    if (movesOutlineOnly(host())) {
        m_movingOutline = true;
        m_outlineFrom = from;
        m_outlineShift = QPoint();
        return;
    }
    if (host().startMoveSession()) {
        host().session()->beginDrag(TransformSession::Handle::Inside, from);
        m_moving = true;
    }
}

void LassoTool::pressPath(const ToolPointer& p) {
    if (!m_started) {
        m_started = true;
        m_mods = p.modifiers;
        m_path.clear();
    }
    m_down = true;
    m_dragged = false;
    m_kind = p.sample.kind;
    m_cursor = pixelCentre(p.pixel());
    m_pressWidget = p.widget;
    if (m_path.isEmpty())
        addPoint(p.doc, m_kind);
    m_pathAtPress = m_path.size();
    m_freehand = host().toolBox()->fixedOptions().lasso.mode != LassoMode::Polygonal;
    host().toolChanged();
}

void LassoTool::move(const ToolPointer& p) {
    m_cursor = pixelCentre(p.pixel());
    if (m_movePress && pastDragDistance(m_movePress->widget, p.widget)) {
        const QPointF from = m_movePress->doc;
        m_movePress.reset();
        startMove(from);
    }
    if (m_moving) {
        // As the Marquee's: the session can go under a drag, and the move then just ends.
        if (TransformSession* s = host().session())
            s->dragTo(p.doc, p.modifiers);
    } else if (m_movingOutline) {
        m_outlineShift = outlineShiftOf(m_outlineFrom, p.doc);
    } else if (m_started && m_down && m_freehand) {
        m_dragged = m_dragged || pastDragDistance(m_pressWidget, p.widget);
        addPoint(p.doc, p.sample.kind);
    }
    host().toolChanged();
}

void LassoTool::release(const ToolPointer& p) {
    if (m_movingOutline) {
        m_movingOutline = false;
        commitOutlineMove(host(), std::exchange(m_outlineShift, QPoint()));
        return;
    }
    if (m_moving) {
        m_moving = false;
        if (TransformSession* s = host().session()) {
            s->endDrag();
            host().finishSession(true);
        }
        return;
    }
    if (const std::optional<ToolPointer> click = std::exchange(m_movePress, std::nullopt))
        pressPath(*click);  // inside the selection but no drag: a click, as anywhere else
    if (!m_started || !m_down)
        return;
    m_down = false;
    if (m_freehand) {
        m_dragged = m_dragged || pastDragDistance(m_pressWidget, p.widget);
        if (m_dragged)
            addPoint(p.doc, p.sample.kind);
        else
            m_path.resize(m_pathAtPress);  // a tap: its wobble is no stretch of the path
        m_freehand = false;
    }
    const LassoMode mode = host().toolBox()->fixedOptions().lasso.mode;
    if (mode == LassoMode::Freeform) {
        close();
        return;
    }
    // Polygonal: the vertex goes where the button was released. Polygonal + Freeform: after a freehand stretch the
    // path already ends there; a plain click adds a vertex.
    addPoint(p.doc, p.sample.kind);
    host().toolChanged();
}

void LassoTool::doubleClick(const ToolPointer&) {
    if (m_started)
        close();
}

bool LassoTool::keyPress(QKeyEvent* e) {
    if (e->key() == Qt::Key_Escape && isActive()) {
        cancel();
        return true;
    }
    if (m_started && (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter)) {
        close();
        return true;
    }
    return false;
}

void LassoTool::cancel() {
    // Idle before the session ends, as the Marquee's: ending it cancels the active tool, this one again.
    const bool moving = std::exchange(m_moving, false);
    m_movingOutline = false;
    m_outlineShift = QPoint();
    m_movePress.reset();
    m_started = m_down = m_freehand = false;
    m_path.clear();
    if (moving) {
        if (TransformSession* s = host().session())
            s->endDrag();
        host().finishSession(false);
    }
    host().toolChanged();
}

Qt::CursorShape LassoTool::cursor(const QPointF& doc) const {
    if (!m_started && selectedAt(*host().toolDocument(), doc))
        return Qt::SizeAllCursor;
    return Qt::CrossCursor;
}

void LassoTool::close() {
    const QPolygonF path = m_path;
    const Qt::KeyboardModifiers mods = m_mods;
    const bool wasFreehandClick = !m_dragged && path.size() < 3;
    m_started = m_down = false;
    m_path.clear();
    Document* doc = host().toolDocument();
    const LassoOptions& options = host().toolBox()->fixedOptions().lasso;
    const selection::CombineMode mode = combineModeFor(mods);
    if (path.size() >= 3) {
        report(host(), doc->setSelection(selection::polygon(doc->size(), path), mode));
    } else if (wasFreehandClick && options.mode == LassoMode::Freeform && mode == selection::CombineMode::Replace) {
        report(host(), doc->deselect());
    }
    host().toolChanged();
}

// As the Marquee's (MarqueeTool::hidesSelection), from the first press to the path's close.
bool LassoTool::hidesSelection() const {
    return m_started && combineModeFor(m_mods) == selection::CombineMode::Replace;
}

void LassoTool::paintOverlay(QPainter& painter, const QTransform& docToWidget) {
    if (!m_started || m_path.size() < 1)
        return;
    QPolygonF shown = m_path;
    const LassoMode mode = host().toolBox()->fixedOptions().lasso.mode;
    if (mode != LassoMode::Freeform || !m_down)
        shown << m_cursor;
    QPainterPath path;
    path.addPolygon(docToWidget.map(shown));
    paintAnts(painter, path, 0);
}

namespace {

selection::WandOptions wandSearch(const WandToolOptions& o) {
    selection::WandOptions wand;
    wand.mode = o.mode;
    wand.colourThreshold = o.colourThreshold;
    wand.transparencyRange = o.transparencyRange;
    wand.gapTolerance = o.gapTolerance;
    wand.antialias = o.antialias;
    return wand;
}

// A key of its own for each click, so its tuning joins its undo step and no other.
int nextWandKey() {
    constexpr int kFirstKey = 0x57410000;  // "WA" in its upper half: apart from the keys of other edits that merge
    static int key = kFirstKey;
    return ++key;
}

}

WandTool::WandTool(ToolHost& host) : CanvasTool(host) {
    QObject::connect(host.toolBox(), &ToolBox::fixedOptionsChanged, &m_context, [this] { followOptions(); });
    Document* doc = host.toolDocument();
    QObject::connect(doc->undoStack(), &QUndoStack::indexChanged, &m_context, [this] {
        if (!m_selecting)
            forgetClick();
    });
    QObject::connect(doc, &Document::currentFrameChanged, &m_context, [this] { forgetClick(); });
}

void WandTool::press(const ToolPointer& p) {
    Document* doc = host().toolDocument();
    const QPoint seed = p.pixel();
    if (!doc->rect().contains(seed))
        return;
    forgetClick();
    Click click{seed, doc->currentLayerId(), doc->selection(), combineModeFor(p.modifiers), host().toolBox()->fixedOptions().wand,
                {},   nextWandKey()};
    const std::optional<TiledImage> source = sourceOf(click);
    if (!source)
        return;
    m_click = std::move(click);
    setSelection(selection::magicWand(*source, seed, wandSearch(m_click->options)), m_click->combine);
}

// What the click looks at, or none, with the reason told.
std::optional<TiledImage> WandTool::sourceOf(Click& click) {
    const Document* doc = host().toolDocument();
    if (click.options.source == WandSource::MergedImage) {
        if (!click.merged)
            click.merged = doc->mergedImage();
        return click.merged;
    }
    const LayerNode* layer = doc->layer(click.layer);
    if (!layer || layer->isFolder()) {
        host().toolMessage(tr("The Magic Wand needs a layer with pixels."));
        return std::nullopt;
    }
    return layer->pixels;
}

void WandTool::setSelection(SelectionMask selection, selection::CombineMode mode) {
    m_selecting = true;
    report(host(), host().toolDocument()->setSelection(std::move(selection), mode, {}, m_click->mergeKey));
    m_selecting = false;
    host().toolChanged();
}

// Every open canvas's tools hear the one ToolBox: only the canvas worked in follows it.
void WandTool::followOptions() {
    const WandToolOptions& options = host().toolBox()->fixedOptions().wand;
    if (!m_click || options == m_click->options || !host().isCurrentCanvas())
        return;
    m_click->options = options;
    std::optional<TiledImage> source = sourceOf(*m_click);
    if (!source)
        return;
    if (!m_worker)
        m_worker = std::make_unique<selection::WandWorker>(
            [this] { QMetaObject::invokeMethod(&m_context, [this] { landTuning(); }, Qt::QueuedConnection); });
    m_worker->want({std::move(*source), m_click->seed, wandSearch(options), m_click->before, m_click->combine});
}

void WandTool::landTuning() {
    std::vector<selection::WandWorker::Done> done = m_worker->takeDone();
    if (m_click && !done.empty() && done.back().selection)
        setSelection(std::move(*done.back().selection), selection::CombineMode::Replace);  // combined already
}

void WandTool::forgetClick() {
    m_click.reset();
    if (m_worker)
        m_worker->drop();
}
}
