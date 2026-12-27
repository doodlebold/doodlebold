#include "ui/PointingTip.h"

#include "ui/Theme.h"

#include <QEvent>
#include <QLayout>
#include <QPainter>
#include <QPainterPath>
#include <QScreen>
#include <QWindow>

#include <algorithm>

namespace doodlebold {

namespace {

constexpr Theme::Px kArrow{6};         // component metric: the arrow's height, and half its width where it leaves the box
constexpr Theme::Px kWidestText{256};  // component metric: where the text wraps, just past the canvas limit's sentence on one line
constexpr int kTextFlags = Qt::AlignLeft | Qt::AlignVCenter | Qt::TextWordWrap;

QMargins textPadding() {
    return {Theme::compact::kPadding, Theme::kSpace2, Theme::compact::kPadding, Theme::kSpace2};
}

QFont textFont() {
    return Theme::font(Theme::TextRole::Body);
}

// The box round the text, with the arrow's room above and below, so that the tip keeps its size on either side of its target.
QSize tipSize(const QString& text) {
    const QSize words = QFontMetrics(textFont()).boundingRect(QRect(0, 0, kWidestText, QWIDGETSIZE_MAX), kTextFlags, text).size();
    return words.grownBy(textPadding()) + QSize(0, 2 * kArrow);
}

// Where the compositor puts the tip, on Wayland, where a window isn't told its place on the screen and can't choose it: centred under
// `anchor`, or above it where there is no room below, and moved sideways to stay on the screen. Qt has no public call for it; other
// platforms leave these alone. The adjustments are xdg_positioner's constraint_adjustment bits.
void letCompositorPlace(QWindow* window, const QRect& anchor) {
    constexpr uint kSlideX = 1, kFlipY = 8;
    window->setProperty("_q_waylandPopupAnchorRect", anchor);
    window->setProperty("_q_waylandPopupAnchor", QVariant::fromValue(Qt::Edges(Qt::BottomEdge)));
    window->setProperty("_q_waylandPopupGravity", QVariant::fromValue(Qt::Edges(Qt::BottomEdge)));
    window->setProperty("_q_waylandPopupConstraintAdjustment", kSlideX | kFlipY);
}

}

PointingTip::PointingTip(QWidget* target)
    : QWidget(target->window(), Qt::ToolTip | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint | Qt::WindowDoesNotAcceptFocus |
                                    Qt::WindowTransparentForInput),
      m_target(target) {
    setObjectName(QStringLiteral("pointingTip"));
    setAttribute(Qt::WA_ShowWithoutActivating);
    setAttribute(Qt::WA_TranslucentBackground);
    target->installEventFilter(this);
    target->window()->installEventFilter(this);
}

void PointingTip::setText(const QString& text) {
    if (text == m_text)
        return;
    m_text = text;
    m_target->setAccessibleDescription(text);
    if (!text.isEmpty() && tipSize(text) != size()) {
        hide();  // shown again at its new size: a compositor places a tip only as it appears
        resize(tipSize(text));
    }
    update();
    refresh();
}

QRect PointingTip::targetArea() const {
    return {m_target->mapToGlobal(QPoint(0, 0)), m_target->size()};
}

bool PointingTip::isUnder() const {
    return geometry().center().y() > targetArea().center().y();
}

QRect PointingTip::bubble() const {
    return rect().adjusted(0, kArrow, 0, -kArrow);
}

QPoint PointingTip::point() const {
    const int clear = Theme::kRadiusSm + kArrow;  // the arrow leaves the box's straight side
    const int x = std::clamp(targetArea().center().x() - this->x(), clear, std::max(clear, width() - clear));
    return {x, isUnder() ? 0 : height()};
}

void PointingTip::refresh() {
    const QWidget* dialog = parentWidget();
    if (m_text.isEmpty() || !dialog->isVisible() || !dialog->isActiveWindow()) {
        hide();
        return;
    }
    if (isVisible())
        return;  // where it is: a compositor may have put it above, and only it knows
    place();
    show();
}

void PointingTip::place() {
    const QWidget* dialog = parentWidget();
    const QRect target = targetArea(), screen = dialog->screen()->availableGeometry();
    // Centred on the target, but no further to the side than the dialog's fields and buttons go.
    const QRect inside = dialog->rect().marginsRemoved(dialog->layout()->contentsMargins()).translated(dialog->mapToGlobal(QPoint(0, 0)));
    const int wanted = std::max(inside.left(), std::min(target.center().x() - width() / 2, inside.right() + 1 - width()));
    winId();  // its QWindow, which takes the properties before it is shown
    letCompositorPlace(windowHandle(),
                       QRect(wanted + width() / 2, target.top(), 1, target.height()).translated(-dialog->mapToGlobal(QPoint(0, 0))));
    const int x = std::max(screen.left(), std::min(wanted, screen.right() + 1 - width()));
    const int under = target.bottom() + 1, above = target.top() - height();
    const bool fits = under + height() - kArrow <= screen.bottom() + 1;
    move(x, fits || above + kArrow < screen.top() ? under : above);
}

bool PointingTip::eventFilter(QObject* watched, QEvent* event) {
    switch (event->type()) {
    case QEvent::Move:
    case QEvent::Resize:
        if (isVisible())
            place();
        break;
    case QEvent::WindowActivate:
    case QEvent::WindowDeactivate:
    case QEvent::Hide:
        if (watched == parentWidget())
            refresh();
        break;
    default: break;
    }
    return false;
}

// The arrow depends on where the tip is.
void PointingTip::moveEvent(QMoveEvent* event) {
    QWidget::moveEvent(event);
    update();
}

void PointingTip::paintEvent(QPaintEvent*) {
    const double inset = Theme::kBorder / 2.0;
    const QRectF box = QRectF(bubble()).adjusted(inset, inset, -inset, -inset);
    const QPointF tip = point();
    const double base = isUnder() ? box.top() : box.bottom(), into = isUnder() ? inset : -inset;
    QPainterPath shape, arrow;
    shape.addRoundedRect(box, Theme::kRadiusSm, Theme::kRadiusSm);
    // The arrow starts a line's width inside the box, so that the two join without a seam.
    arrow.addPolygon(QPolygonF({QPointF(tip.x() - kArrow, base + into), QPointF(tip.x() - kArrow, base), QPointF(tip.x(), tip.y() + into),
                                QPointF(tip.x() + kArrow, base), QPointF(tip.x() + kArrow, base + into)}));
    arrow.closeSubpath();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(Theme::color(Theme::Token::BorderStrong), Theme::kBorder));
    p.setBrush(Theme::color(Theme::Token::Base));
    p.drawPath(shape.united(arrow));
    p.setPen(Theme::color(Theme::Token::Text));
    p.setFont(textFont());
    p.drawText(bubble().marginsRemoved(textPadding()), kTextFlags, m_text);
}

}
