#pragma once

#include "core/paint/QuickShape.h"
#include "ui/tools/CanvasTool.h"

#include <functional>

namespace doodlebold {

// The handles of a snapped stroke. It takes over from the snap on; the handles show and answer once the pen is lifted.
class QuickShapeTool : public CanvasTool {
public:
    QuickShapeTool(ToolHost& host, const QuickShape& shape, std::function<void()> changed);

    QuickShapeEdit& edit() { return m_edit; }
    const QuickShapeEdit& edit() const { return m_edit; }
    bool adjusting() const { return m_adjusting; }
    void setAdjusting(bool on) { m_adjusting = on; }
    // On while the stroke is on its way to the shape: the handles show once it's there.
    void setGliding(bool on) { m_gliding = on; }
    // Whether a press here is for the handles, not the next stroke.
    bool takes(const QPointF& doc) const;

    // The pen still down after the snap, at `doc` and `widget`: moving it resizes and turns the shape.
    void beginHold(const QPointF& doc, const QPointF& widget);
    void holdTo(const QPointF& doc, const QPointF& widget);
    // The view moved, under a held handle or pen too. The shape stays as it is, and goes on from there as the pointer moves: following
    // the pointer to its new place on the canvas could take a box handle past the opposite side, which leaves a shape of 2 px.
    void followView(const QTransform& widgetToDoc);

    void press(const ToolPointer& p) override;
    void move(const ToolPointer& p) override;
    void release(const ToolPointer& p) override;
    bool wantsKey(const QKeyEvent* e) const override;
    bool isActive() const override { return m_edit.isDragging(); }
    void paintOverlay(QPainter& painter, const QTransform& docToWidget) override;
    Qt::CursorShape cursor(const QPointF& doc) const override;

private:
    QPointF heldAt(const QPointF& doc, const QPointF& widget);

    QuickShapeEdit m_edit;
    std::function<void()> m_changed;
    QPointF m_pointer;  // where the pointer was last, on the canvas in document pixels and in the widget
    QPointF m_pointerInWidget;
    QPointF m_viewShift;  // document pixels from the pointer to the place it holds, since the view moved under it
    bool m_adjusting = false;
    bool m_gliding = false;
};

}
