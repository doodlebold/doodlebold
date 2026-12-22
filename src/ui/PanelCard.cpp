#include "ui/PanelCard.h"

#include "ui/Theme.h"

#include <QHelpEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QToolTip>
#include <QVBoxLayout>

#include <algorithm>

namespace doodlebold {

namespace {

// The card's padding past the gap round it: the edge to the content is the compact padding in all.
int inset() {
    return Theme::compact::kPadding - Theme::kSpace1;
}

// ‹ and ›, drawn as the track headers' chevrons are: the small icon's size, the glyphs' line width, inset in their box.
constexpr Theme::Px kChevron = Theme::kIconSm;
constexpr Theme::PxF kChevronPen = Theme::kGlyphStroke;
constexpr Theme::Px kChevronInset{3};  // component metric: the chevron's inset in its box, as the track headers'
// The chevron's open end, a share of its box's width from its point: the track headers' chevrons' shape, pointing sideways.
constexpr double kChevronDepth = 0.5;
// The collapsed bar's parts, from its top: › this far down, then the name after the same gap.
constexpr Theme::Px kBarGap = Theme::kSpace2;
}

PanelCard::PanelCard(const QString& title, QWidget* content, QWidget* parent)
    : QWidget(parent), m_content(content), m_title(new QLabel(title.toUpper(), this)) {
    m_title->setObjectName(QStringLiteral("cardTitle"));
    m_title->setFont(Theme::font(Theme::TextRole::Overline));
    const int edge = Theme::metric(Theme::Metric::CardGap) + inset();
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(edge, edge, edge, edge);
    layout->setSpacing(Theme::kSpaceHair);
    m_title->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
    layout->addWidget(m_title);
    // A panel that asks for no more than its size hint (vertical policy Maximum: the Color panel, exactly as tall as its views)
    // takes no stretch, and so makes the card no taller than the panel plus the chrome: no empty space under it.
    const bool fitsItsHint = content->sizePolicy().verticalPolicy() == QSizePolicy::Maximum;
    layout->addWidget(content, fitsItsHint ? 0 : 1);
    layout->setSizeConstraint(QLayout::SetMaximumSize);
    content->setParent(this);
}

QRect PanelCard::cardRect() const {
    const int gap = Theme::metric(Theme::Metric::CardGap);
    return rect().adjusted(gap + m_edge.left(), gap + m_edge.top(), -(gap + m_edge.right()), -(gap + m_edge.bottom()));
}

void PanelCard::setEdgeGap(const QMargins& gap) {
    const QMargins edgeGap(std::max(0, gap.left()), std::max(0, gap.top()), std::max(0, gap.right()), std::max(0, gap.bottom()));
    if (edgeGap == m_edge)
        return;
    m_edge = edgeGap;
    const int edge = Theme::metric(Theme::Metric::CardGap) + inset();
    layout()->setContentsMargins(QMargins(edge, edge, edge, edge) + m_edge);
    update();
}

void PanelCard::setOutline(const QColor& colour) {
    if (colour == m_outline)
        return;
    m_outline = colour;
    update();
}

void PanelCard::setCollapsible(bool collapsible) {
    m_collapsible = collapsible;
    update();
}

int PanelCard::collapsedWidth() {
    return PanelCard::kCollapsedBar + 2 * Theme::metric(Theme::Metric::CardGap);
}

// Collapsed, the title and panel are hidden and the card is the bar's width; open, the panel's sizes rule again.
void PanelCard::setCollapsed(bool collapsed) {
    if (collapsed == m_collapsed)
        return;
    m_collapsed = collapsed;
    m_title->setVisible(!collapsed);
    m_content->setVisible(!collapsed);
    if (collapsed) {
        layout()->setSizeConstraint(QLayout::SetDefaultConstraint);
        setFixedWidth(collapsedWidth());
    } else {
        setMinimumWidth(0);
        setMaximumWidth(QWIDGETSIZE_MAX);
        layout()->setSizeConstraint(QLayout::SetMaximumSize);
    }
    update();
}

QRect PanelCard::collapseRect() const {
    if (!m_collapsible || m_collapsed)
        return {};
    const QRect title = m_title->geometry();
    return QRect(cardRect().right() - inset() - kChevron + 1, title.center().y() - kChevron / 2, kChevron, kChevron);
}

QRect PanelCard::barRect() const {
    return m_collapsed ? cardRect() : QRect();
}

void PanelCard::mouseReleaseEvent(QMouseEvent* event) {
    const QPoint pos = event->position().toPoint();
    if (event->button() == Qt::LeftButton && barRect().contains(pos))
        emit openRequested();
    else if (event->button() == Qt::LeftButton && collapseRect().contains(pos))
        emit collapseRequested();
    else
        QWidget::mouseReleaseEvent(event);
}

bool PanelCard::event(QEvent* event) {
    if (event->type() != QEvent::ToolTip)
        return QWidget::event(event);
    const auto* help = static_cast<QHelpEvent*>(event);
    if (barRect().contains(help->pos()))
        QToolTip::showText(help->globalPos(), tr("Open the panel at the width it had"), this);
    else if (collapseRect().contains(help->pos()))
        QToolTip::showText(help->globalPos(), tr("Collapse the panel to a bar"), this);
    else
        QToolTip::hideText();
    return true;
}

QSize PanelCard::chrome() const {
    const QMargins m = layout()->contentsMargins();
    return {m.left() + m.right(), m.top() + m.bottom() + m_title->sizeHint().height() + layout()->spacing()};
}

void PanelCard::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    if (m_collapsed) {
        paintBar(p);
        return;
    }
    const double radius = Theme::metric(Theme::Metric::CardRadius);
    const int edge = m_outline.isValid() ? Theme::kBorderStrong : Theme::kBorder;
    const double half = edge / 2.0;  // the edge is crisp with its middle half its width inside
    QPainterPath card;
    card.addRoundedRect(QRectF(cardRect()).adjusted(half, half, -half, -half), radius, radius);
    p.fillPath(card, Theme::color(Theme::Token::Surface));
    p.setPen(QPen(m_outline.isValid() ? m_outline : Theme::color(Theme::Token::Border), edge));
    p.drawPath(card);
    if (m_collapsible)
        paintChevron(p, collapseRect(), false);
}

// The bar: a card with full round ends, › at its top and the name on its side under it, read from the top down.
void PanelCard::paintBar(QPainter& p) const {
    const QRectF bar = QRectF(barRect());
    const double half = Theme::kBorder / 2.0;
    const double radius = bar.width() / 2.0 - half;
    p.setBrush(Theme::color(Theme::Token::Surface));
    p.setPen(QPen(Theme::color(Theme::Token::Border), Theme::kBorder));
    p.drawRoundedRect(bar.adjusted(half, half, -half, -half), radius, radius);
    const QRect chevron(barRect().center().x() - kChevron / 2, barRect().top() + kBarGap, kChevron, kChevron);
    paintChevron(p, chevron, true);
    const int top = chevron.bottom() + 1 + kBarGap;
    p.save();
    p.translate(barRect().center().x(), top);
    p.rotate(90);
    p.setFont(m_title->font());
    p.setPen(Theme::color(Theme::Token::TextMuted));
    const QFontMetrics fm(m_title->font());
    const int length = barRect().bottom() - top - kBarGap;
    p.drawText(QRect(0, -fm.height() / 2, std::max(0, length), fm.height()), Qt::AlignLeft | Qt::AlignVCenter,
               fm.elidedText(m_title->text(), Qt::ElideRight, std::max(0, length)));
    p.restore();
}

// › opens (on the bar), ‹ collapses (on the title row).
void PanelCard::paintChevron(QPainter& p, const QRect& r, bool opens) const {
    const QRectF box = QRectF(r).adjusted(kChevronInset, kChevronInset, -kChevronInset, -kChevronInset);
    QPainterPath path;
    const double tip = opens ? box.right() : box.left();
    const double back = opens ? tip - box.width() * kChevronDepth : tip + box.width() * kChevronDepth;
    path.moveTo(back, box.top());
    path.lineTo(tip, box.center().y());
    path.lineTo(back, box.bottom());
    p.setPen(QPen(Theme::color(Theme::Token::TextMuted), kChevronPen, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    p.drawPath(path);
}

}
