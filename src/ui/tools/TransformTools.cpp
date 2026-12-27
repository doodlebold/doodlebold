#include "ui/tools/TransformTools.h"

#include "core/document/TransformSession.h"
#include "ui/Theme.h"

#include <QKeyEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPen>

#include <cmath>
#include <numbers>

namespace doodlebold {

void MoveTool::press(const ToolPointer& p) {
    if (!host().startMoveSession())
        return;
    host().session()->beginDrag(TransformSession::Handle::Inside, p.doc);
    m_dragging = true;
}

// The session can go under a drag: copy, cut, paste and the layer turns commit it before they run. The drag then just ends.
void MoveTool::move(const ToolPointer& p) {
    TransformSession* s = host().session();
    if (!m_dragging || !s)
        return;
    s->dragTo(p.doc, p.modifiers);
    host().toolChanged();
}

void MoveTool::release(const ToolPointer&) {
    if (!m_dragging)
        return;
    m_dragging = false;
    if (TransformSession* s = host().session()) {
        s->endDrag();
        host().finishSession(true);
    }
}

bool MoveTool::keyPress(QKeyEvent* e) {
    if (e->key() == Qt::Key_Escape && m_dragging) {
        cancel();
        return true;
    }
    return false;
}

void MoveTool::cancel() {
    if (!m_dragging)
        return;
    m_dragging = false;
    if (TransformSession* s = host().session())
        s->endDrag();
    host().finishSession(false);
}

void TransformTool::press(const ToolPointer& p) {
    TransformSession* s = host().session();
    if (!s)
        return;
    if (s->warping())
        s->beginWarpDrag(s->warpHitTest(p.doc, host().docPerPixel()), p.doc);
    else
        s->beginDrag(s->hitTest(p.doc, host().docPerPixel()), p.doc);
    m_dragging = true;
}

void TransformTool::move(const ToolPointer& p) {
    TransformSession* s = host().session();
    if (!s || !m_dragging)
        return;
    s->dragTo(p.doc, p.modifiers);
    host().toolChanged();
}

void TransformTool::release(const ToolPointer&) {
    TransformSession* s = host().session();
    if (!m_dragging)
        return;
    m_dragging = false;
    if (s) {
        s->endDrag();
        host().toolChanged();
    }
}

bool TransformTool::keyPress(QKeyEvent* e) {
    if (m_dragging && e->key() != Qt::Key_Escape)
        return false;
    switch (e->key()) {
    case Qt::Key_Return:
    case Qt::Key_Enter: host().finishSession(true); return true;
    case Qt::Key_Escape:
        cancel();
        host().finishSession(false);
        return true;
    default: return false;
    }
}

void TransformTool::cancel() {
    if (TransformSession* s = host().session(); s && m_dragging)
        s->endDrag();
    m_dragging = false;
}

Qt::CursorShape TransformTool::cursor(const QPointF& doc) const {
    const TransformSession* s = host().session();
    if (!s)
        return Qt::ArrowCursor;
    if (s->warping()) {  // a point is placed exactly; a cell moves as the inside of a box does
        using W = TransformSession::WarpHit::Kind;
        const W hit = s->warpHitTest(doc, host().docPerPixel()).kind;
        return hit == W::Point ? Qt::CrossCursor : hit == W::Cell ? Qt::SizeAllCursor : Qt::ArrowCursor;
    }
    using H = TransformSession::Handle;
    const H h = s->hitTest(doc, host().docPerPixel());
    if (h == H::Inside)
        return Qt::SizeAllCursor;
    if (s->mode() == TransformMode::Rotate)
        return Qt::CrossCursor;
    switch (h) {
    case H::Corner0:
    case H::Corner2: return Qt::SizeFDiagCursor;
    case H::Corner1:
    case H::Corner3: return Qt::SizeBDiagCursor;
    case H::Edge0:
    case H::Edge2: return Qt::SizeVerCursor;
    case H::Edge1:
    case H::Edge3: return Qt::SizeHorCursor;
    default: return Qt::ArrowCursor;
    }
}

namespace {

// The transform box's look, in screen pixels (the canvas overlay draws at screen resolution, whatever the zoom). The line is
// the same in every mode; the handles tell which mode is on (the approved mock of 2026-12-18).
constexpr double kUnderWidth = 3.0;  // the dark line under the box's accent line, so it shows on any picture
constexpr double kLineWidth = 1.0;   // the box's accent line, the handles' outline and the warp lines
constexpr double kSquareHalf = 4.0;  // Resize: half the side of its eight squares, as before
constexpr double kCornerCircle = 4.5;  // Freeform: the corners' circles' radius, a square's size
constexpr double kEdgeCircle = 3.5;    // Freeform: the edges' smaller circles, which move an edge
constexpr double kDiamondHalf = 5.5;   // Deform: half the corners' diamonds' diagonal, a little over a square's
constexpr double kBarHalfLength = 7.0;     // Deform: half the length of the bars along the edges, which skew the box
constexpr double kBarHalfThickness = 2.5;  // Deform: half their thickness
constexpr double kBarRounding = 2.0;       // Deform: their corners' radius
constexpr double kRotateCorner = 3.0;  // Rotate: the corners' small circles, marks rather than handles (a drag anywhere turns)
constexpr double kStalkLength = 22.0;  // Rotate: from the top edge's middle out to the turn handle
constexpr double kKnobRadius = 5.5;    // Rotate: the turn handle
constexpr double kTurnArcRadius = 3.0;     // Rotate: the turning arrow's arc in the handle
constexpr double kTurnArcWidth = 1.5;      // its stroke, a little heavier than the line so it reads at that size
constexpr int kTurnArcSpan16 = 270 * 16;   // its sweep, in Qt's 1/16 degrees: three quarters of a turn
constexpr double kCrossHalf = 6.0;     // Rotate: half the arms of the cross at the centre it turns about
// Deform's warp lines divide the box into this many parts each way, through the picture's own mapping.
constexpr int kWarpParts = 4;
// How see-through the warp lines are: 70 % opaque, as the mock, so they guide without hiding the picture.
constexpr float kWarpOpacity = 0.7F;
// Points along each warp line: blended towards the projective mapping it may bend a little, and this many keep it smooth.
constexpr int kWarpSamples = 16;
// Warp: its grid points' circles' radius, a little under Freeform's corners' so a 10 × 10 grid's 121 stay apart on a box of
// ordinary size. They take the pointer within TransformSession::kHandleRadius, as every handle does, and a cell anywhere inside
// its curved sides.
constexpr double kGridPointRadius = 3.5;

void handlePen(QPainter& painter) {
    painter.setPen(QPen(Theme::color(Theme::Token::AntDark), kLineWidth));
    painter.setBrush(Theme::color(Theme::Token::AccentText));
}

void square(QPainter& painter, const QPointF& at) {
    painter.drawRect(QRectF(at.x() - kSquareHalf, at.y() - kSquareHalf, 2 * kSquareHalf, 2 * kSquareHalf));
}

void circle(QPainter& painter, const QPointF& at, double radius) {
    painter.drawEllipse(at, radius, radius);
}

void diamond(QPainter& painter, const QPointF& at) {
    painter.drawPolygon(QPolygonF(
        {at + QPointF(0, -kDiamondHalf), at + QPointF(kDiamondHalf, 0), at + QPointF(0, kDiamondHalf), at + QPointF(-kDiamondHalf, 0)}));
}

// A bar along the edge from a to b, at its middle.
void bar(QPainter& painter, const QPointF& a, const QPointF& b) {
    painter.save();
    painter.translate((a + b) / 2.0);
    painter.rotate(std::atan2(b.y() - a.y(), b.x() - a.x()) * 180.0 / std::numbers::pi);
    painter.drawRoundedRect(QRectF(-kBarHalfLength, -kBarHalfThickness, 2 * kBarHalfLength, 2 * kBarHalfThickness), kBarRounding,
                            kBarRounding);
    painter.restore();
}

// A line drawn as the box's is: dark under, `colour` over.
void lined(QPainter& painter, const QLineF& line, const QColor& colour) {
    painter.setPen(QPen(Theme::color(Theme::Token::AntDark), kUnderWidth));
    painter.drawLine(line);
    painter.setPen(QPen(colour, kLineWidth));
    painter.drawLine(line);
}

// Rotate's turn handle, on a stalk out from the middle of the edge from a to b, away from the centre.
void turnHandle(QPainter& painter, const QPointF& a, const QPointF& b, const QPointF& centre) {
    const QPointF mid = (a + b) / 2.0;
    QPointF out(b.y() - a.y(), a.x() - b.x());
    const double length = std::hypot(out.x(), out.y());
    if (length <= 0.0)
        return;
    out /= length;
    if (QPointF::dotProduct(out, mid - centre) < 0)
        out = -out;
    const QPointF knob = mid + out * kStalkLength;
    lined(painter, QLineF(mid, knob), Theme::color(Theme::Token::Accent));
    handlePen(painter);
    circle(painter, knob, kKnobRadius);
    painter.setPen(QPen(Theme::color(Theme::Token::Accent), kTurnArcWidth));
    painter.setBrush(Qt::NoBrush);
    painter.drawArc(QRectF(knob.x() - kTurnArcRadius, knob.y() - kTurnArcRadius, 2 * kTurnArcRadius, 2 * kTurnArcRadius), 0,
                    kTurnArcSpan16);
}

void centreCross(QPainter& painter, const QPointF& c) {
    const QColor light = Theme::color(Theme::Token::AccentText);
    lined(painter, QLineF(c - QPointF(kCrossHalf, 0), c + QPointF(kCrossHalf, 0)), light);
    lined(painter, QLineF(c - QPointF(0, kCrossHalf), c + QPointF(0, kCrossHalf)), light);
}

// Lines dividing the box into kWarpParts each way, and its diagonal from the top left, carried as the picture is, so they bunch where it
// recedes.
void warpLines(QPainter& painter, const TransformSession& s, const QTransform& docToWidget) {
    const QRectF box(s.sourceBounds());
    const auto land = transform::pointLanding(s.sourceBounds(), s.quad(), s.perspective());
    QColor colour = Theme::color(Theme::Token::Accent);
    colour.setAlphaF(kWarpOpacity);
    painter.setPen(QPen(colour, kLineWidth));
    painter.setBrush(Qt::NoBrush);
    // Within the box's outline: where the box folds (a corner pulled past the diagonal) the mapping carries them past it.
    const transform::Quad q = s.quad();
    QPainterPath outline;
    outline.addPolygon(docToWidget.map(QPolygonF({q.corner[0], q.corner[1], q.corner[2], q.corner[3]})));
    painter.save();
    painter.setClipPath(outline, Qt::IntersectClip);
    QPolygonF diagonal;
    for (int i = 0; i <= kWarpSamples; ++i)
        diagonal << docToWidget.map(land(box.topLeft() + QPointF(box.width(), box.height()) * (double(i) / kWarpSamples)));
    painter.drawPolyline(diagonal);
    for (int part = 1; part < kWarpParts; ++part) {
        const double t = double(part) / kWarpParts;
        QPolygonF across, down;
        for (int i = 0; i <= kWarpSamples; ++i) {
            const double along = double(i) / kWarpSamples;
            across << docToWidget.map(land(box.topLeft() + QPointF(along * box.width(), t * box.height())));
            down << docToWidget.map(land(box.topLeft() + QPointF(t * box.width(), along * box.height())));
        }
        painter.drawPolyline(across);
        painter.drawPolyline(down);
    }
    painter.restore();
}

// Warp's grid lines inside the box, each along the surface the picture is carried by, see-through as Deform's warp lines; and a
// circle at every point.
void warpGrid(QPainter& painter, const TransformSession& s, const QTransform& docToWidget) {
    const transform::WarpSurface surface(s.warp());
    const int n = s.warp().cells, steps = n * TransformSession::kWarpStepsPerCell;
    QColor colour = Theme::color(Theme::Token::Accent);
    colour.setAlphaF(kWarpOpacity);
    painter.setPen(QPen(colour, kLineWidth));
    painter.setBrush(Qt::NoBrush);
    for (int line = 1; line < n; ++line) {
        QPolygonF across, down;
        for (int k = 0; k <= steps; ++k) {
            across << docToWidget.map(surface.at(double(k) / steps, double(line) / n));
            down << docToWidget.map(surface.at(double(line) / n, double(k) / steps));
        }
        painter.drawPolyline(across);
        painter.drawPolyline(down);
    }
    handlePen(painter);
    for (const QPointF& p : s.warp().point)
        circle(painter, docToWidget.map(p), kGridPointRadius);
}
}

void TransformTool::paintOverlay(QPainter& painter, const QTransform& docToWidget) {
    const TransformSession* s = host().session();
    if (!s)
        return;
    using H = TransformSession::Handle;
    QPolygonF box;
    if (s->warping())
        box = docToWidget.map(s->floatingOutline());  // its sides curve with the surface
    else
        for (const QPointF& c : s->quad().corner)
            box << docToWidget.map(c);
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(Theme::color(Theme::Token::AntDark), kUnderWidth));
    painter.drawPolygon(box);
    painter.setPen(QPen(Theme::color(Theme::Token::Accent), kLineWidth));
    painter.drawPolygon(box);
    if (s->kind() == TransformSession::Kind::Transform) {
        const auto at = [&](H h) { return docToWidget.map(s->handlePosition(h)); };
        const auto corner = [&](int i) { return at(H(int(H::Corner0) + i)); };
        const auto edge = [&](int i) { return at(H(int(H::Edge0) + i)); };
        switch (s->mode()) {
        case TransformMode::Resize:
            handlePen(painter);
            for (int i = 0; i < 4; ++i) {
                square(painter, corner(i));
                square(painter, edge(i));
            }
            break;
        case TransformMode::Freeform:
            handlePen(painter);
            for (int i = 0; i < 4; ++i) {
                circle(painter, corner(i), kCornerCircle);
                circle(painter, edge(i), kEdgeCircle);
            }
            break;
        case TransformMode::Deform:
            warpLines(painter, *s, docToWidget);
            handlePen(painter);
            for (int i = 0; i < 4; ++i) {
                diamond(painter, corner(i));
                bar(painter, corner(i), corner((i + 1) % 4));
            }
            break;
        case TransformMode::Rotate:
            centreCross(painter, at(H::None));
            turnHandle(painter, corner(0), corner(1), at(H::None));
            handlePen(painter);
            for (int i = 0; i < 4; ++i)
                circle(painter, corner(i), kRotateCorner);
            break;
        case TransformMode::Warp: warpGrid(painter, *s, docToWidget); break;
        }
    }
    painter.restore();
}

}
