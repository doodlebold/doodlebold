#include "ui/animation/CompositePill.h"

#include "core/animation/Composites.h"
#include "core/document/Document.h"
#include "ui/Theme.h"
#include "ui/animation/CompositeInk.h"
#include "ui/animation/TrackLabels.h"

#include <QAbstractButton>
#include <QFontMetrics>
#include <QPainter>

#include <algorithm>

namespace doodlebold {

namespace {

using Token = Theme::Token;

constexpr Theme::Px kHeight = Theme::compact::kControlLg;
constexpr Theme::Px kButtonHeight = Theme::compact::kControlMd;
constexpr Theme::Px kGap = Theme::kSpace2;       // between its parts
constexpr Theme::Px kLead = Theme::kSpace3;      // before the first
constexpr Theme::Px kDot{8};  // component metric: the quiet pill's dot in the composite's colour, as the approved mock's

// As many digits as `most` has, each the font's widest: no number up to it is wider.
QString widestNumber(int most, const QFontMetrics& metrics) {
    QChar widest = QLatin1Char('0');
    for (char d = '1'; d <= '9'; ++d)
        if (metrics.horizontalAdvance(QLatin1Char(d)) > metrics.horizontalAdvance(widest))
            widest = QLatin1Char(d);
    return QString(QString::number(most).size(), widest);
}

}

// The pill's one button, with round ends: dark on a filled pill, raised on a quiet one.
class CompositePillButton : public QAbstractButton {
public:
    explicit CompositePillButton(QWidget* parent) : QAbstractButton(parent) {
        setObjectName(QStringLiteral("compositePillButton"));
        setFocusPolicy(Qt::NoFocus);  // the canvas keeps the keys
        setAttribute(Qt::WA_Hover);
        setFont(Theme::font(Theme::TextRole::Label));
    }

    void setOnColour(bool on) {
        m_onColour = on;
        update();
    }
    QSize sizeHint() const override { return {fontMetrics().horizontalAdvance(text()) + 2 * Theme::kSpace3, kButtonHeight}; }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const Token rest = m_onColour ? Token::Window : Token::Hover;
        const Token hovered = m_onColour ? Token::Hover : Token::Pressed;
        p.setPen(Qt::NoPen);
        p.setBrush(Theme::color(isDown() ? Token::Pressed : underMouse() ? hovered : rest));
        p.drawRoundedRect(QRectF(rect()), height() / 2.0, height() / 2.0);
        p.setPen(Theme::color(Token::Text));
        p.setFont(font());
        p.drawText(rect(), Qt::AlignCenter, text());
    }

private:
    bool m_onColour = false;
};

bool CompositePill::Shown::onlyMovedFrom(const Shown& other) const {
    Shown there = other;
    there.beat = beat;
    there.repeat = repeat;
    return *this == there;
}

CompositePill::CompositePill(Document* doc, QWidget* parent) : QWidget(parent), m_doc(doc), m_button(new CompositePillButton(this)) {
    setObjectName(QStringLiteral("compositePill"));
    setAttribute(Qt::WA_NoMousePropagation);  // presses and the wheel on it are not the canvas window's
    setFocusPolicy(Qt::NoFocus);
    setCursor(Qt::ArrowCursor);
    hide();
    connect(doc, &Document::animationChanged, this, &CompositePill::sync);
    connect(doc, &Document::currentFrameChanged, this, &CompositePill::sync);
    connect(doc, &Document::shownBeatChanged, this, &CompositePill::sync);
    connect(m_button, &QAbstractButton::clicked, this, [this] {
        if (m_shown.editing)
            emit closeRequested();
        else
            emit openRequested(m_shown.composite, m_shown.beat);
    });
    fit();
    sync();
}

QAbstractButton* CompositePill::button() const {
    return m_button;
}

CompositePill::Shown CompositePill::shownIn(const Document& doc) {
    const Animation& a = doc.animation();
    const int beat = doc.shownBeat();
    if (const CompositeHandle open = a.composite(a.openComposite())) {
        const int beats = std::max(1, a.totalBeats());  // the timeline is the composite's own meanwhile
        return {open->id, true, open->name, track_labels::colour(*open), beats, 1, std::min(beat, beats - 1), 0};
    }
    const AnimationTrack* t = a.track();
    if (!t || t->hidden || t->frames.empty() || !t->showsAt(beat))
        return {};
    const int block = t->frameAtBeat(beat);
    const CompositeHandle on = a.composite(t->frames[static_cast<std::size_t>(block)].composite);
    if (!on)
        return {};
    const int beats = on->beats();
    return {on->id,
            false,
            on->name,
            track_labels::colour(*on),
            beats,
            (t->holdOf(block) + beats - 1) / beats,
            animation_ops::compositeBeat(a, *t, beat),
            (beat - t->startBeat(block)) / beats};
}

void CompositePill::sync() {
    if (!m_doc)
        return;
    const Shown now = shownIn(*m_doc);
    if (now == m_shown)
        return;
    const bool moved = now.onlyMovedFrom(m_shown);
    m_shown = now;
    if (moved) {
        update(m_place);
        return;
    }
    if (const QColor ink = m_shown.editing ? composite_ink::inkOn(m_shown.colour) : QColor(); ink != m_ink) {
        m_ink = ink;
        m_pencil = {};
    }
    if (isWanted())
        fit();
    emit changed();
}

void CompositePill::setRoom(int width) {
    if (width == m_room)
        return;
    m_room = width;
    fit();
}

QString CompositePill::title(const QString& name) const {
    return m_shown.editing ? tr("Editing %1").arg(name) : name;
}

QString CompositePill::place(const QString& beat, const QString& repeat) const {
    const QString frame = tr("Frame %1 of %2").arg(beat, QString::number(m_shown.beats));
    return m_shown.editing ? frame : tr("%1 · Repeat %2 of %3").arg(frame, repeat, QString::number(m_shown.repeats));
}

QString CompositePill::text() const {
    if (m_place.isEmpty())
        return m_cutTitle;
    return QStringLiteral("%1 · %2").arg(m_cutTitle, place(QString::number(m_shown.beat + 1), QString::number(m_shown.repeat + 1)));
}

// Each part's place, from the left, and the pill's size round them.
void CompositePill::fit() {
    const QFontMetrics strong(Theme::font(Theme::TextRole::BodyStrong)), body(Theme::font(Theme::TextRole::Body));
    m_button->setOnColour(m_shown.editing);
    m_button->setText(m_shown.editing ? tr("Back to Timeline") : tr("Open"));
    m_button->setToolTip(m_button->text());
    const QSize button = m_button->sizeHint();
    const int mark = m_shown.editing ? Theme::kIconMd : kDot;
    const int inset = (kHeight - kButtonHeight) / 2;
    const int titleRoom = m_room - (kLead + mark + 2 * kGap + button.width() + inset);
    const QString widest = place(widestNumber(m_shown.beats, body), widestNumber(m_shown.repeats, body));
    int numbers = body.horizontalAdvance(widest);

    m_cutTitle = title(strong.elidedText(m_shown.name, Qt::ElideRight, composite_ink::kNameWidth));
    if (strong.horizontalAdvance(m_cutTitle) + kGap + numbers > titleRoom)
        numbers = 0;
    if (strong.horizontalAdvance(m_cutTitle) > titleRoom) {
        const int nameRoom = titleRoom - strong.horizontalAdvance(title(QString()));
        const QString name = strong.elidedText(m_shown.name, Qt::ElideRight, std::max(0, nameRoom));
        m_cutTitle = name.isEmpty() || strong.horizontalAdvance(name) > nameRoom ? QString() : title(name);
    }

    int x = kLead;
    const auto next = [&x](int width, int height) {
        const QRect at(x, (kHeight - height) / 2, width, height);
        if (width > 0)
            x += width + kGap;
        return at;
    };
    m_mark = next(mark, mark);
    m_title = next(strong.horizontalAdvance(m_cutTitle), kHeight);
    m_place = next(numbers, kHeight);
    m_button->setGeometry(next(button.width(), button.height()));
    resize(m_button->geometry().right() + 1 + inset, kHeight);
    update();
}

void CompositePill::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(m_shown.editing ? m_shown.colour : Theme::color(Token::Base));
    p.drawRoundedRect(QRectF(rect()), height() / 2.0, height() / 2.0);
    if (m_shown.editing) {
        if (m_pencil.isNull() || m_pencil.devicePixelRatio() != devicePixelRatioF())
            m_pencil = composite_ink::icon(QStringLiteral("tool-pencil"), m_mark.size(), devicePixelRatioF(), m_ink);
        p.drawPixmap(m_mark.topLeft(), m_pencil);
    } else {
        p.setBrush(m_shown.colour);
        p.drawEllipse(m_mark);
    }
    p.setFont(Theme::font(Theme::TextRole::BodyStrong));
    p.setPen(m_shown.editing ? m_ink : Theme::color(Token::Text));
    p.drawText(m_title, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, m_cutTitle);
    if (m_place.isEmpty())
        return;
    p.setFont(Theme::font(Theme::TextRole::Body));
    p.setPen(m_shown.editing ? m_ink : Theme::color(Token::TextMuted));
    p.drawText(m_place, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine,
               place(QString::number(m_shown.beat + 1), QString::number(m_shown.repeat + 1)));
}

}
