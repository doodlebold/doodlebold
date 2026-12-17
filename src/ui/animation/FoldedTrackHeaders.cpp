#include "ui/animation/FoldedTrackHeaders.h"

#include "core/document/Document.h"
#include "ui/animation/FrameStrip.h"
#include "ui/animation/TrackHeaders.h"

#include <QHelpEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QToolTip>

#include <algorithm>

namespace doodlebold {

namespace {

using Theme::Token;

// A chip, px square at most (a folded row, thinner, takes a smaller one), with the small radius of the mock's chips.
constexpr Theme::Px kChip{22};  // component metric: a folded header's chip
constexpr Theme::Px kChipRadius = Theme::kRadiusSm;
// The least room between a chip and its row's edges, px, so the chips of rows that touch stay apart.
constexpr Theme::Px kChipMargin = Theme::kSpaceHair;
// The current track's outline: the accent, as wide as the headers' frame round the current row, one border's width off the
// chip, as the mock's.
constexpr Theme::Px kOutline = Theme::kBorderStrong;
constexpr Theme::Px kOutlineGap = Theme::kBorder;

}

FoldedTrackHeaders::FoldedTrackHeaders(FrameStrip* strip, QWidget* parent) : QWidget(parent), m_strip(strip) {
    setObjectName(QStringLiteral("foldedTrackHeaders"));
    setFixedWidth(kWidth);
    connect(strip, &FrameStrip::layoutChanged, this, qOverload<>(&QWidget::update));
}

void FoldedTrackHeaders::setDocument(Document* doc) {
    if (m_doc)
        m_doc->disconnect(this);
    m_doc = doc;
    if (doc)
        connect(doc, &Document::animationChanged, this, qOverload<>(&QWidget::update));
    update();
}

void FoldedTrackHeaders::setOffset(int y) {
    m_offset = y;
    update();
}

QSize FoldedTrackHeaders::sizeHint() const {
    return {kWidth, 0};  // as tall as the lanes beside it
}

int FoldedTrackHeaders::trackCount() const {
    return m_doc ? std::max(1, m_doc->animation().trackCount()) : 0;
}

QString FoldedTrackHeaders::trackName(int track) const {
    const Animation& a = m_doc->animation();
    return a.tracks.empty() ? TrackHeaders::tr("Track 1") : a.tracks[static_cast<std::size_t>(track)].name;
}

QRect FoldedTrackHeaders::chipRect(int track) const {
    if (track < 0 || track >= trackCount())
        return {};
    const QRect slot = m_strip->slotRect(track).translated(0, -m_offset);
    const int side = std::clamp<int>(slot.height() - 2 * kChipMargin, 0, kChip);
    return QRect(width() / 2 - side / 2, slot.center().y() - side / 2, side, side);
}

int FoldedTrackHeaders::trackAt(const QPoint& pos) const {
    for (int t = 0; t < trackCount(); ++t) {
        const QRect slot = m_strip->slotRect(t).translated(0, -m_offset);
        if (pos.y() >= slot.top() && pos.y() <= slot.bottom())
            return t;
    }
    return -1;
}

void FoldedTrackHeaders::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.fillRect(rect(), Theme::color(Token::Base));
    if (!m_doc)
        return;
    p.setRenderHint(QPainter::Antialiasing);
    for (int t = 0; t < trackCount(); ++t)
        paintChip(p, t);
}

// The chip in the track's label colour, as its header row's ground; a track without a label has the raised controls' fill.
void FoldedTrackHeaders::paintChip(QPainter& p, int track) {
    const QRect chip = chipRect(track);
    if (chip.isEmpty() || !chip.intersects(rect()))
        return;
    const Animation& a = m_doc->animation();
    const AnimationTrack* t = a.tracks.empty() ? nullptr : &a.tracks[static_cast<std::size_t>(track)];
    const bool current = !t || (t->hasFrames() && track == a.currentTrack);
    const QColor labelled = TrackHeaders::labelGround(t ? t->label : 0, current);
    const QColor ground = labelled.isValid() ? labelled : Theme::color(Token::Hover);
    p.setPen(Qt::NoPen);
    p.setBrush(ground);
    p.drawRoundedRect(QRectF(chip), kChipRadius, kChipRadius);
    if (current) {
        const double away = kOutlineGap + kOutline / 2.0;
        const double radius = kChipRadius + away;
        p.setPen(QPen(Theme::color(Token::Accent), kOutline));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(QRectF(chip).adjusted(-away, -away, away, away), radius, radius);
    }
    p.setPen(t && t->hidden ? Theme::color(Token::TextDisabled) : TrackHeaders::inkOn(ground));
    p.setFont(Theme::font(Theme::TextRole::Label));
    p.drawText(chip, Qt::AlignCenter, trackName(track).left(1).toUpper());
}

void FoldedTrackHeaders::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton || !m_doc)
        return;
    if (const int t = trackAt(event->position().toPoint()); t >= 0 && rect().contains(event->position().toPoint()))
        emit trackClicked(t);
}

bool FoldedTrackHeaders::event(QEvent* event) {
    if (event->type() != QEvent::ToolTip || !m_doc)
        return QWidget::event(event);
    const auto* help = static_cast<QHelpEvent*>(event);
    if (const int t = trackAt(help->pos()); t >= 0)
        QToolTip::showText(help->globalPos(), tr("%1: click to make it the current track").arg(trackName(t)), this);
    else
        QToolTip::hideText();
    return true;
}

}
