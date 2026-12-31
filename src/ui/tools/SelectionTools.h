#pragma once

#include "core/layers/LayerStack.h"
#include "core/selection/WandWorker.h"
#include "core/tools/FixedTool.h"
#include "ui/tools/CanvasTool.h"

#include <QObject>
#include <QPoint>
#include <QPolygonF>

#include <memory>
#include <optional>

namespace doodlebold {

// A press inside the selection moves the selected pixels instead (with the option on, or Ctrl+Shift at any time), or with "Move
// the Outline Only" on only the selection's outline. Shift pressed during the drag makes it a square; Shift at the press adds to
// the selection.
class MarqueeTool : public CanvasTool {
public:
    using CanvasTool::CanvasTool;
    void press(const ToolPointer& p) override;
    void move(const ToolPointer& p) override;
    void release(const ToolPointer& p) override;
    bool keyPress(QKeyEvent* e) override;
    bool isActive() const override { return m_state != State::Idle; }
    void cancel() override;
    void paintOverlay(QPainter& painter, const QTransform& docToWidget) override;
    Qt::CursorShape cursor(const QPointF& doc) const override;
    bool hidesSelection() const override;
    QPoint outlineShift() const override { return m_state == State::MovingOutline ? m_outlineShift : QPoint(); }
    void modifiersChanged(Qt::KeyboardModifiers mods) override;

    QRect dragRect() const;

private:
    enum class State {
        Idle,
        Selecting,
        Moving,
        MovingOutline
    };
    State m_state = State::Idle;
    void followShift(bool held);
    void followPointerShift(const ToolPointer& p);
    QPoint corner() const;

    QPoint m_anchor, m_current;
    QPointF m_pressWidget;
    bool m_dragged = false;  // past the drag distance (pastDragDistance); till then the press is a tap
    Qt::KeyboardModifiers m_mods;
    bool m_shiftHeld = false;
    bool m_squareArmed = false;  // Shift has been up since the press: held now, it squares the drag
    QPointF m_outlineFrom;       // where a move of the outline alone was pressed
    QPoint m_outlineShift;
};

// A plain press inside the selection that is then dragged moves the selected pixels, always (Ctrl+Shift from anywhere), as the
// Marquee's "Drag to Move the Selection" does; with "Move the Outline Only" on (shared with the Marquee) only the outline.
class LassoTool : public CanvasTool {
public:
    using CanvasTool::CanvasTool;
    void press(const ToolPointer& p) override;
    void move(const ToolPointer& p) override;
    void release(const ToolPointer& p) override;
    void doubleClick(const ToolPointer& p) override;
    bool keyPress(QKeyEvent* e) override;
    bool isActive() const override { return m_started || m_movePress || m_moving || m_movingOutline; }
    void cancel() override;
    void paintOverlay(QPainter& painter, const QTransform& docToWidget) override;
    bool hidesSelection() const override;
    QPoint outlineShift() const override { return m_movingOutline ? m_outlineShift : QPoint(); }
    Qt::CursorShape cursor(const QPointF& doc) const override;

    const QPolygonF& path() const { return m_path; }

private:
    // Mouse positions snap to the pixel centre (the lasso vertices); pen positions keep
    // their sub-pixel precision.
    void addPoint(const QPointF& docPos, PointerKind kind);
    void pressPath(const ToolPointer& p);
    void startMove(const QPointF& from);
    void close();

    QPolygonF m_path;
    bool m_freehand = false;
    PointerKind m_kind = PointerKind::Mouse;
    QPointF m_cursor;
    bool m_started = false;
    bool m_down = false;
    QPointF m_pressWidget;
    qsizetype m_pathAtPress = 0;  // the path's points at the press, all a tap keeps
    bool m_dragged = false;       // as the Marquee's
    Qt::KeyboardModifiers m_mods;
    std::optional<ToolPointer> m_movePress;  // a plain press inside the selection, not yet a drag
    bool m_moving = false;
    bool m_movingOutline = false;  // a move of the outline alone ("Move the Outline Only")
    QPointF m_outlineFrom;
    QPoint m_outlineShift;
};

// A click selects. Until another click, any other change to the selection or the canvas, or another tool, the settings changed after
// it work the same click out again, within its undo step.
class WandTool : public CanvasTool {
public:
    explicit WandTool(ToolHost& host);
    void press(const ToolPointer& p) override;
    void move(const ToolPointer&) override {}
    void release(const ToolPointer&) override {}
    bool isActive() const override { return false; }
    void cancel() override { forgetClick(); }

private:
    struct Click {
        QPoint seed;
        LayerId layer;                        // the current one then: Current Layer still means it after another is chosen
        std::optional<SelectionMask> before;  // what was selected
        selection::CombineMode combine = selection::CombineMode::Replace;
        WandToolOptions options;  // it was last worked out with
        std::optional<TiledImage> merged;  // the visible layers together, once they were asked for
        int mergeKey = 0;
    };

    std::optional<TiledImage> sourceOf(Click& click);
    void setSelection(SelectionMask selection, selection::CombineMode mode);
    void followOptions();
    void landTuning();
    void forgetClick();

    std::optional<Click> m_click;
    bool m_selecting = false;  // the change to the undo stack is this tool's own
    QObject m_context;  // what the worker's news and the document's are queued to; it outlives the worker
    std::unique_ptr<selection::WandWorker> m_worker;  // once a click has been tuned
};

}
