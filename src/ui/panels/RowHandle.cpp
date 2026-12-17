#include "ui/panels/RowHandle.h"

#include "ui/Theme.h"

#include <QMouseEvent>
#include <QPainter>

#include <cmath>

namespace doodlebold {

namespace {

constexpr Theme::Px kGripWidth{36};     // px: the grip's length (component metric)
constexpr Theme::Px kGripThickness{4};  // px: the grip's thickness (component metric)

}

RowHandle::RowHandle(QWidget* parent) : QWidget(parent) {
    setCursor(Qt::SplitVCursor);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
}

QSize RowHandle::sizeHint() const {
    return {kGripWidth, Theme::kPanelSectionGap};
}

void RowHandle::paintGrip(QPainter& painter, const QRectF& area, bool active) {
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(Theme::color(active ? Theme::Token::Accent : Theme::Token::BorderStrong));
    const QRectF grip(area.center().x() - kGripWidth / 2.0, area.center().y() - kGripThickness / 2.0, kGripWidth, kGripThickness);
    painter.drawRoundedRect(grip, kGripThickness / 2.0, kGripThickness / 2.0);
}

void RowHandle::paintEvent(QPaintEvent*) {
    QPainter p(this);
    paintGrip(p, rect(), m_hover || m_dragging);
}

void RowHandle::enterEvent(QEnterEvent*) {
    m_hover = true;
    update();
}

void RowHandle::leaveEvent(QEvent*) {
    m_hover = false;
    update();
}

void RowHandle::mousePressEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton) {
        event->ignore();
        return;
    }
    m_dragging = true;
    m_startY = event->globalPosition().y();
    update();
    emit dragStarted();
}

void RowHandle::mouseMoveEvent(QMouseEvent* event) {
    if (m_dragging)
        emit dragged(int(std::lround(event->globalPosition().y() - m_startY)));
}

void RowHandle::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton && m_dragging) {
        m_dragging = false;
        update();
        emit dragFinished();
    }
}

}
