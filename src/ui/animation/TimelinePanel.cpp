#include "ui/animation/TimelinePanel.h"

#include "core/animation/Composites.h"
#include "core/document/Document.h"
#include "ui/ButtonTips.h"
#include "ui/Components.h"
#include "ui/animation/TrackLabels.h"
#include "core/util/AppIdentity.h"
#include "ui/Theme.h"
#include "ui/ValueBar.h"
#include "ui/animation/CompositeInk.h"
#include "ui/animation/CompositeList.h"
#include "ui/animation/FoldedTrackHeaders.h"
#include "ui/animation/FrameStrip.h"
#include "ui/animation/TimeRuler.h"
#include "ui/animation/TrackHeaders.h"

#include <QAbstractButton>
#include <QActionGroup>
#include <QApplication>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLineEdit>
#include <QLabel>
#include <QSettings>
#include <QMenu>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSlider>
#include <QSpinBox>
#include <QLocale>
#include <QToolButton>
#include <QUndoStack>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QWidgetAction>

#include <algorithm>
#include <functional>
#include <map>
#include <optional>
#include <cmath>

namespace doodlebold {

namespace {

// The timeline's questions (hold, speed, a sound's start and end, a track's name) as QInputDialog's, but not to be stretched:
// feedback on the Add Video dialog: "it should not be able to be stretched". Each is as large as its contents.
namespace fixedDialog {

bool run(QInputDialog& d) {
    d.ensurePolished();  // the style sheet's control heights first, or the size is measured short
    d.setFixedSize(d.sizeHint());
    return d.exec() == QDialog::Accepted;
}

int getInt(QWidget* parent, const QString& title, const QString& label, int value, int min, int max, int step, bool* ok) {
    QInputDialog d(parent);
    d.setWindowTitle(title);
    d.setLabelText(label);
    d.setIntRange(min, max);
    d.setIntStep(step);
    d.setIntValue(value);
    *ok = run(d);
    return d.intValue();
}

double getDouble(QWidget* parent, const QString& title, const QString& label, double value, double min, double max, int decimals,
                 bool* ok) {
    QInputDialog d(parent);
    d.setWindowTitle(title);
    d.setLabelText(label);
    d.setDoubleDecimals(decimals);
    d.setDoubleRange(min, max);
    d.setDoubleValue(value);
    *ok = run(d);
    return d.doubleValue();
}

QString getText(QWidget* parent, const QString& title, const QString& label, QLineEdit::EchoMode mode, const QString& text, bool* ok) {
    QInputDialog d(parent);
    d.setWindowTitle(title);
    d.setLabelText(label);
    d.setTextEchoMode(mode);
    d.setTextValue(text);
    *ok = run(d);
    return d.textValue();
}

}

int nextOpacityKey() {
    static int key = 0x0f1d0000;
    return ++key;
}

// The bars' spacing, px: kBarGap between the controls of the top and bottom bars, kBarGroupGap between the mock's groups
// (the Timeline menu and undo / redo; Frame and Play; the right-hand buttons). They were 6 and 14, as the mock spaces them;
// feedback found "alot of empty space, compact it a little more".
constexpr Theme::Px kBarGap = Theme::compact::kControlGap;
constexpr Theme::Px kBarGroupGap = Theme::kSpace2;
// The rows of the panel (bars, video bar, lanes), px apart: the panels' row gap (7) left the "empty space".
constexpr Theme::Px kRowGap = Theme::compact::kStackGap;
// The switches in the menus (Onion Skin, Loop, Show Time) in place of the platform's tick, which feedback found strange
// ("Change it to something else that looks good cross-platform"): a rounded track twice as wide as tall with a knob
// kSwitchInset px in, as the mock's Keyframe switch, drawn so it looks the same everywhere.
constexpr Theme::Px kSwitchWidth{32};  // component metric: the menu switch
constexpr Theme::Px kSwitchHeight{18};  // component metric: the menu switch
constexpr Theme::Px kSwitchInset = Theme::kSpaceHair;
// The mark beside the chosen speed in its menu, px square: a drawn dot in the accent, again in place of the platform's tick.
constexpr Theme::Px kMarkSize = Theme::kIconMd;
constexpr Theme::Px kMarkRadius = Theme::kRadiusXs;
constexpr Theme::PxF kMarkInset{2.5};  // component metric: a label mark's square inside its icon
// The settings key of the frames-or-time choice (feedback: "the choice is saved in settings").
const QString kShowTimeKey = QStringLiteral("timeline/showTime");
// The Height slider, px: master's width for it, when it was in the bottom bar; in the ⋯ menu since 2026-12-15, so the bottom
// bar, with the Rate field, fits one row in a 1280 px window again.
constexpr Theme::Px kHeightSliderWidth{70};  // component metric, described above
// The ⋯ menu's sliders (the onion skin's strength, the tracks' height) and the bottom bar's zoom, px: the mock's zoom slider is
// about 110 px beside a 1774 px wide panel; 100 fitted the 1280 px window until Height came back beside it. Now master's Height
// slider's width, 70, for all of them, keeping the bar compact; where it still doesn't fit, its right half wraps.
constexpr Theme::Px kSliderWidth = kHeightSliderWidth;
// The drawn icons (transport, maximise), px square, and their lines' width.
constexpr Theme::Px kGlyphSize = Theme::kIconMd;
constexpr Theme::PxF kGlyphPen = Theme::kGlyphStroke;
// The track headers' bar's icon buttons, px square: the mock's eye, lock, duplicate and delete, the size of the layers panel's.
constexpr Theme::Px kTrackBarButton = Theme::compact::kControlMd;  // 26 before the compacting
// A wheel's notch in Qt's angle units (1/8 degree; 15 degrees a notch).
constexpr double kWheelNotch = 120.0;
// Ctrl+wheel: each notch makes the frames this many times wider (or narrower): the narrowest to the widest in about a dozen
// notches. 1.1 would need two dozen; 1.5 jumps past the width wanted.
constexpr double kZoomPerNotch = 1.25;
// Ctrl+Shift+wheel: each notch changes the tracks' height by this many percent points: the smallest to the full height in
// seven notches.
constexpr double kHeightPerNotch = 10.0;  // ui-tokens: allow: percent points of height a wheel notch, not a size
// Under this width, px, the track column folds to a strip (FoldedTrackHeaders): it would leave the lanes less than its own
// width. At the narrowest window (745 px here, the side panels taking the rest) the timeline is about 190 px wide.
int compactWidth() {
    return 2 * TrackHeaders::kWidth;
}
// The zoom's − and + buttons: each press this many times narrower or wider, as a notch of Ctrl+wheel.
constexpr double kZoomPerPress = kZoomPerNotch;

// Watches the whole application for the presses and Esc that close the track headers opened over the lanes; apart from the
// panel's own filter, which takes the wheel over its parts only.
class HeadersCloser : public QObject {
public:
    HeadersCloser(std::function<bool(QObject*, QEvent*)> closes, QObject* parent) : QObject(parent), m_closes(std::move(closes)) {}

protected:
    bool eventFilter(QObject* watched, QEvent* event) override { return m_closes(watched, event); }

private:
    std::function<bool(QObject*, QEvent*)> m_closes;
};

enum class Glyph {
    First,
    Previous,
    Play,
    Stop,
    Next,
    Last,
    Maximize
};

// The transport's and the maximise toggle's icons, drawn: the theme's icons have none of them, and the mock's are these
// plain shapes.
QIcon glyphIcon(Glyph glyph) {
    const qreal ratio = qApp->devicePixelRatio();
    QPixmap pixmap(QSize(kGlyphSize, kGlyphSize) * ratio);
    pixmap.setDevicePixelRatio(ratio);
    pixmap.fill(Qt::transparent);
    QPainter p(&pixmap);
    p.setRenderHint(QPainter::Antialiasing);
    const QColor ink = Theme::color(Theme::Token::Text);
    p.setPen(QPen(ink, kGlyphPen, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(ink);
    const double s = kGlyphSize;
    const auto triangle = [&](double left, double right) {  // pointing from left to right (or back when right < left)
        QPainterPath path;
        path.moveTo(left, s * 0.2);
        path.lineTo(right, s * 0.5);
        path.lineTo(left, s * 0.8);
        path.closeSubpath();
        p.drawPath(path);
    };
    switch (glyph) {
    case Glyph::First:
        p.drawLine(QPointF(s * 0.22, s * 0.2), QPointF(s * 0.22, s * 0.8));
        triangle(s * 0.8, s * 0.32);
        break;
    case Glyph::Previous: triangle(s * 0.7, s * 0.3); break;
    case Glyph::Play: triangle(s * 0.3, s * 0.8); break;
    case Glyph::Stop: p.drawRect(QRectF(s * 0.28, s * 0.28, s * 0.44, s * 0.44)); break;
    case Glyph::Next: triangle(s * 0.3, s * 0.7); break;
    case Glyph::Last:
        triangle(s * 0.2, s * 0.68);
        p.drawLine(QPointF(s * 0.78, s * 0.2), QPointF(s * 0.78, s * 0.8));
        break;
    case Glyph::Maximize: {
        p.setBrush(Qt::NoBrush);
        const double a = s * 0.18, b = s * 0.82, l = s * 0.22;  // the corners' brackets
        for (const QPointF& c : {QPointF(a, a), QPointF(b, a), QPointF(a, b), QPointF(b, b)}) {
            const double dx = c.x() < s / 2 ? l : -l, dy = c.y() < s / 2 ? l : -l;
            p.drawPolyline(QPolygonF({QPointF(c.x() + dx, c.y()), c, QPointF(c.x(), c.y() + dy)}));
        }
        break;
    }
    }
    return QIcon(pixmap);
}

// "1.0x", "0.25x", "3.3x": one decimal when that says it, else two.
QString speedText(double speed) {
    const bool tenths = std::abs(speed * 10 - std::round(speed * 10)) < 1e-9;
    return QStringLiteral("%1x").arg(speed, 0, 'f', tenths ? 1 : 2);
}

// A switch, on or off.
QPixmap switchPixmap(bool on) {
    const qreal ratio = qApp->devicePixelRatio();
    QPixmap pixmap(QSize(kSwitchWidth, kSwitchHeight) * ratio);
    pixmap.setDevicePixelRatio(ratio);
    pixmap.fill(Qt::transparent);
    QPainter p(&pixmap);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(Theme::color(on ? Theme::Token::Accent : Theme::Token::BorderStrong));
    p.drawRoundedRect(QRectF(0, 0, kSwitchWidth, kSwitchHeight), kSwitchHeight / 2.0, kSwitchHeight / 2.0);
    const double knob = kSwitchHeight - 2.0 * kSwitchInset;
    p.setBrush(Theme::color(Theme::Token::AccentText));
    p.drawEllipse(QRectF(on ? kSwitchWidth - kSwitchInset - knob : kSwitchInset, kSwitchInset, knob, knob));
    return pixmap;
}

// The chosen item's mark in a menu: a dot in the accent (empty: the others', so the items' text lines up).
QIcon markIcon(bool chosen) {
    const qreal ratio = qApp->devicePixelRatio();
    QPixmap pixmap(QSize(kMarkSize, kMarkSize) * ratio);
    pixmap.setDevicePixelRatio(ratio);
    pixmap.fill(Qt::transparent);
    if (chosen) {
        QPainter p(&pixmap);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        p.setBrush(Theme::color(Theme::Token::Accent));
        p.drawEllipse(QPointF(kMarkSize / 2.0, kMarkSize / 2.0), kMarkRadius, kMarkRadius);
    }
    return QIcon(pixmap);
}

// A swatch of a track's label colour for its menu.
QIcon labelIcon(int label) {
    const qreal ratio = qApp->devicePixelRatio();
    QPixmap pixmap(QSize(kMarkSize, kMarkSize) * ratio);
    pixmap.setDevicePixelRatio(ratio);
    pixmap.fill(Qt::transparent);
    QPainter p(&pixmap);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(Theme::color(Theme::Token::BorderStrong), Theme::kBorder));
    p.setBrush(label ? QBrush(track_labels::colour(label)) : QBrush(Qt::NoBrush));
    const double inset = kMarkInset;
    p.drawRoundedRect(QRectF(inset, inset, kMarkSize - 2 * inset, kMarkSize - 2 * inset), Theme::kRadiusXs, Theme::kRadiusXs);
    return QIcon(pixmap);
}

// The play range's fields: beats from 0, shown as frames ("12f") or as time ("0.50s"), as the ruler shows them. An end field holds
// its last beat but shows where that beat ends, so End − Start reads as the Duration in both units: a range of 25 beats at 24 fps
// from the start reads End 25f or 1.04s, as the ruler marks the place.
class BeatSpinBox : public QSpinBox {
public:
    BeatSpinBox(bool showsEnd, QWidget* parent) : QSpinBox(parent), m_shown(showsEnd ? 1 : 0) {}
    void setUnits(double fps, bool asTime) {
        m_fps = fps;
        m_asTime = asTime;
        setSuffix(QString());  // the text says its unit
        lineEdit()->setText(textFromValue(value()));
        updateGeometry();
    }

protected:
    QString textFromValue(int beat) const override { return TimeRuler::beatLabel(beat + m_shown, m_fps, m_asTime); }
    int valueFromText(const QString& text) const override {
        QString t = text;
        t.remove(prefix());
        t = t.trimmed();
        if (t.endsWith(QLatin1Char('s')))
            return static_cast<int>(std::lround(t.chopped(1).toDouble() * m_fps)) - m_shown;
        if (t.endsWith(QLatin1Char('f')))
            t.chop(1);
        return t.toInt() - m_shown;
    }
    QValidator::State validate(QString&, int&) const override { return QValidator::Acceptable; }

private:
    double m_fps = 12.0;
    bool m_asTime = false;
    int m_shown;  // beats past its value the text shows: 1 for an end, which shows where its beat ends
};

// The bottom bar's frame rate, as Start and End show theirs: "Rate: 24 fps", "Rate: 23.976 fps", no zeros after the point.
class RateSpinBox : public QDoubleSpinBox {
public:
    // Decimals the rate can be typed to: a video's 23.976 fps, as Timeline Settings took it.
    static constexpr int kDecimals = 3;
    explicit RateSpinBox(QWidget* parent) : QDoubleSpinBox(parent) { setDecimals(kDecimals); }

protected:
    QString textFromValue(double fps) const override { return locale().toString(fps, 'f', QLocale::FloatingPointShortest); }
};

}

// The open composite's name on the top bar, on a tag in its colour with the composites' icon.
class CompositeTag : public QLabel {
public:
    explicit CompositeTag(QWidget* parent) : QLabel(parent) {
        const QMargins margins(Theme::kSpace2 + Theme::kIconMd + Theme::kSpace1, 0, Theme::kSpace2, 0);
        // A QFrame works its margins out again from its size as it gets its style, and drops them where they are wider than it is: it
        // is 100 px wide until it is laid out, and they are 108 at 300 % UI size, where the name then was drawn over the icon.
        resize(margins.left() + margins.right() + 1, height());
        setContentsMargins(margins);
    }

    // Whether that is another colour than it had. Invalid while no composite is open.
    bool setColour(const QColor& colour) {
        if (colour == m_colour)
            return false;
        m_colour = colour;
        m_ink = colour.isValid() ? composite_ink::inkOn(colour) : QColor();
        m_icon = {};
        update();
        return true;
    }

protected:
    void paintEvent(QPaintEvent*) override {
        if (m_icon.isNull() || m_icon.devicePixelRatio() != devicePixelRatioF())
            m_icon = composite_ink::icon(QStringLiteral("composite"), QSize(Theme::kIconMd, Theme::kIconMd), devicePixelRatioF(), m_ink);
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        // The label may be taller than the tag: it keeps the bar's height.
        const int tall = std::min<int>(height(), Theme::compact::kControlMd);
        const QRect tag(0, (height() - tall) / 2, width(), tall);
        p.setPen(Qt::NoPen);
        p.setBrush(m_colour);
        p.drawRoundedRect(tag, Theme::kRadiusSm, Theme::kRadiusSm);
        p.drawPixmap(QPoint(Theme::kSpace2, tag.top() + (tall - Theme::kIconMd) / 2), m_icon);
        p.setPen(m_ink);
        p.setFont(font());
        p.drawText(QRect(contentsMargins().left(), tag.top(), width() - contentsMargins().left(), tall),
                   Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, text());
    }

private:
    QColor m_colour;
    QColor m_ink;  // on it
    QPixmap m_icon;
};

TimelinePanel::TimelinePanel(QWidget* parent)
    : QWidget(parent),
      m_strip(new FrameStrip),
      m_headers(new TrackHeaders(m_strip, this)),
      m_folded(new FoldedTrackHeaders(m_strip, this)),
      m_scroll(new QScrollArea(this)) {
    setObjectName(QStringLiteral("timelinePanel"));

    m_scroll->setObjectName(QStringLiteral("timelineScroll"));
    m_scroll->setWidget(m_strip);
    m_scroll->setWidgetResizable(false);
    m_scroll->setFrameShape(QFrame::NoFrame);
    constexpr Theme::Px kLanesRoom{20};  // component metric: the lanes' least room past a frame row and its margins
    m_scroll->setMinimumHeight(FrameStrip::kCellHeight + FrameStrip::kLabelHeight + 4 * FrameStrip::kMargin + kLanesRoom);
    m_scroll->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);

    m_ruler = new TimeRuler(m_strip, this);
    auto* addTrack = makeButton(tr("+ Add Track"), "timelineAddTrackButton", tr("A new track above the current one, drawn over it"));
    addTrack->setProperty("role", "timelineAddRow");
    connect(addTrack, &QPushButton::clicked, this, &TimelinePanel::addTrackRequested);
    // + Add Track has a row of its own under the track rows, beside the lanes' scroll bar: under the rows in the same cell it
    // hid the last of them, which couldn't scroll past it (with six tracks), and was cut off at the bottom.
    addTrack->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    m_side = addTrack;
    auto* lanes = new QGridLayout;
    m_lanes = lanes;
    lanes->setSpacing(0);
    lanes->setVerticalSpacing(kRowGap);
    m_trackBar = makeTrackBar();
    lanes->addWidget(m_trackBar, 0, 0);
    lanes->addWidget(m_ruler, 0, 1);
    lanes->addWidget(m_headers, 1, 0);
    // The folded headers in the same column, shown in place of the headers and their bar in a narrow timeline (foldHeaders).
    m_unfold = makeToolButton(QStringLiteral("»"), "timelineUnfoldHeaders", tr("Open or close the track headers over the lanes"));
    components::toolButton(m_unfold);
    m_unfold->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_unfold->setCheckable(true);
    m_headersCloser = new HeadersCloser([this](QObject* watched, QEvent* event) { return closesHeadersOverLanes(watched, event); }, this);
    connect(m_unfold, &QToolButton::toggled, this, &TimelinePanel::openHeadersOverLanes);
    lanes->addWidget(m_unfold, 0, 0, Qt::AlignCenter);
    lanes->addWidget(m_folded, 1, 0);
    m_unfold->hide();
    m_folded->hide();
    lanes->addWidget(m_scroll, 1, 1);  // as tall as the rows, so the bottom track scrolls into sight above + Add Track
    lanes->addWidget(addTrack, 2, 0);
    lanes->setColumnStretch(1, 1);
    lanes->setRowStretch(1, 1);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(kRowGap);
    layout->addWidget(makeTopBar());
    layout->addLayout(lanes, 1);
    layout->addWidget(makeBottomBar());

    connect(m_strip, &FrameStrip::selectionChanged, this, [this] {
        syncButtons();
        emit selectionChanged();
    });
    connect(m_strip, &FrameStrip::refused, this, &TimelinePanel::refused);
    connect(m_strip, &FrameStrip::openCompositeRequested, this, &TimelinePanel::openCompositeRequested);
    connect(m_strip, &FrameStrip::frameMenuRequested, this, &TimelinePanel::showFrameMenu);
    connect(m_strip, &FrameStrip::soundMenuRequested, this, &TimelinePanel::showSoundMenu);
    connect(m_strip, &FrameStrip::removeSoundsRequested, this, &TimelinePanel::removeSoundsRequested);
    connect(m_strip, &FrameStrip::playRequested, this, &TimelinePanel::playRequested);
    connect(m_strip, &FrameStrip::stepRequested, this, &TimelinePanel::stepFrame);
    connect(m_scroll->verticalScrollBar(), &QScrollBar::valueChanged, m_headers, &TrackHeaders::setOffset);
    connect(m_scroll->horizontalScrollBar(), &QScrollBar::valueChanged, m_ruler, &TimeRuler::setOffset);
    connect(m_scroll->verticalScrollBar(), &QScrollBar::valueChanged, m_folded, &FoldedTrackHeaders::setOffset);
    connect(m_headers, &TrackHeaders::trackClicked, this, &TimelinePanel::goToTrack);
    connect(m_folded, &FoldedTrackHeaders::trackClicked, this, &TimelinePanel::goToTrack);
    connect(m_headers, &TrackHeaders::trackHiddenToggled, this, &TimelinePanel::trackHiddenRequested);
    connect(m_headers, &TrackHeaders::trackLockToggled, this, &TimelinePanel::trackLockedRequested);
    connect(m_headers, &TrackHeaders::renameTrackRequested, this, &TimelinePanel::askTrackName);
    connect(m_headers, &TrackHeaders::trackMenuRequested, this, &TimelinePanel::showTrackMenu);
    connect(m_headers, &TrackHeaders::collapseToggled, this, &TimelinePanel::toggleCollapsed);
    connect(m_headers, &TrackHeaders::deleteTracksRequested, this, [this](const std::vector<int>& tracks) {
        if (m_doc)
            report(m_doc->deleteTracks(tracks));
    });
    // A drag on a sound track's volume bar is one undo step, its release included.
    connect(m_headers, &TrackHeaders::volumeChanged, this, [this](int track, int volume, bool dragging) {
        if (!m_doc)
            return;
        if (dragging && !m_volumeKey)
            m_volumeKey = nextOpacityKey();
        report(m_doc->setTrackVolume(track, volume, m_volumeKey));
        if (!dragging)
            m_volumeKey = 0;
    });
    connect(m_headers, &TrackHeaders::moveTrackRequested, this, [this](int track, int to) {
        if (m_doc)
            report(m_doc->moveTrack(track, to));
    });
    // The wheel scrolls the lanes from over the track headers and the ruler too, and Shift+wheel sideways; with Ctrl it zooms.
    for (QWidget* w : std::initializer_list<QWidget*>{m_headers, m_folded, m_ruler, m_strip, m_scroll->viewport()})
        w->installEventFilter(this);
    m_scroll->installEventFilter(this);  // the headers opened over the lanes follow them (placeHeadersOverLanes)
    // The timeline never asks for more width than the canvases have: its rows of buttons, laid side by side, wanted more than
    // the tiled half of a 2560 px screen, and the main window grew past its tile. In
    // a window that narrow the rows squeeze instead.
    setMinimumWidth(1);
    setDocument(nullptr);
    setShowTime(app_identity::settings().value(kShowTimeKey, false).toBool());
}

QToolButton* TimelinePanel::makeToolButton(const QString& text, const char* name, const QString& tip) {
    auto* b = new QToolButton(this);
    b->setText(text);
    b->setObjectName(QString::fromLatin1(name));
    b->setFocusPolicy(Qt::NoFocus);
    b->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    button_tips::setButtonTip(b, tip);
    return b;
}

// A menu item that is a switch: its text, and the switch at the right, a press anywhere on it turning it; the menu stays open.
// The item is a checkable QAction like any (trigger() turns it), drawn without the platform's tick.
QAction* TimelinePanel::makeSwitch(QMenu* menu, const QString& text, const char* name, const QString& tip) {
    auto* action = new QWidgetAction(menu);
    action->setObjectName(QString::fromLatin1(name));
    action->setText(text);
    action->setCheckable(true);
    auto* row = new QToolButton(menu);
    row->setObjectName(QString::fromLatin1(name) + QStringLiteral("Switch"));
    row->setProperty("role", "menuSwitch");
    row->setText(text);
    row->setCheckable(true);
    button_tips::setButtonTip(row, tip);
    row->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    row->setLayoutDirection(Qt::RightToLeft);  // the switch at the right, as the mock's
    row->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    QIcon icon;
    icon.addPixmap(switchPixmap(false), QIcon::Normal, QIcon::Off);
    icon.addPixmap(switchPixmap(true), QIcon::Normal, QIcon::On);
    row->setIcon(icon);
    row->setIconSize(QSize(kSwitchWidth, kSwitchHeight));
    connect(row, &QToolButton::toggled, action, &QAction::setChecked);
    connect(action, &QAction::toggled, row, [row](bool on) {
        const QSignalBlocker block(row);
        row->setChecked(on);
    });
    m_switches << action;
    action->setDefaultWidget(row);
    menu->addAction(action);
    return action;
}

QAction* TimelinePanel::makeAction(QMenu* menu, const QString& text, const char* name) {
    QAction* a = menu->addAction(text);
    a->setObjectName(QString::fromLatin1(name));
    return a;
}

// A menu button: the menu opens on a press.
static QMenu* menuOf(QToolButton* button) {
    auto* menu = new QMenu(button);
    button->setMenu(menu);
    button->setPopupMode(QToolButton::InstantPopup);
    return menu;
}

// The mock's top bar: Timeline ▾ │ undo redo │ Frame ▾ ▶ Play ▾ ······ Composites │ Export │ + Add │ ⋯
// While a composite is open: ← Timeline, its name, Used 3 times │ … ······ Composites │ ⋯
QWidget* TimelinePanel::makeTopBar() {
    auto* bar = new QWidget(this);
    auto* row = new QHBoxLayout(bar);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(kBarGap);
    m_title = makeTimelineMenu();
    row->addWidget(m_title);
    addOpenComposite(row);
    row->addSpacing(kBarGroupGap);
    m_undo = makeToolButton(QString(), "timelineUndo", tr("Undo"));
    m_undo->setIcon(QIcon(QStringLiteral(":/icons/undo.svg")));
    m_undo->setToolButtonStyle(Qt::ToolButtonIconOnly);
    m_redo = makeToolButton(QString(), "timelineRedo", tr("Redo"));
    m_redo->setIcon(QIcon(QStringLiteral(":/icons/redo.svg")));
    m_redo->setToolButtonStyle(Qt::ToolButtonIconOnly);
    connect(m_undo, &QToolButton::clicked, this, [this] {
        if (m_doc)
            report(m_doc->undo());
    });
    connect(m_redo, &QToolButton::clicked, this, [this] {
        if (m_doc)
            report(m_doc->redo());
    });
    // Undo and redo in one pill, as the mock's.
    auto* history = new QWidget(bar);
    history->setObjectName(QStringLiteral("timelineHistory"));
    history->setProperty("role", "timelineGroup");
    history->setAttribute(Qt::WA_StyledBackground);
    auto* pair = new QHBoxLayout(history);
    pair->setContentsMargins(kBarGap, 0, kBarGap, 0);
    pair->setSpacing(0);
    for (QToolButton* b : {m_undo, m_redo}) {
        b->setParent(history);
        b->setProperty("role", "fixedTool");
        pair->addWidget(b);
    }
    row->addWidget(history);
    row->addSpacing(kBarGroupGap);
    m_secondary << history;
    row->addWidget(makeFrameMenu());
    row->addWidget(makePlayButton());
    row->addStretch(1);
    m_composites = makeToolButton(tr("Composites"), "timelineComposites", tr("Show the composites"));
    m_composites->setIcon(QIcon(QStringLiteral(":/icons/composite.svg")));
    m_composites->setCheckable(true);
    connect(m_composites, &QToolButton::toggled, this, &TimelinePanel::compositesToggled);
    row->addWidget(m_composites);
    auto* exportVideo = makeToolButton(tr("Export"), "timelineExport", tr("Export the animation as a video"));
    connect(exportVideo, &QToolButton::clicked, this, &TimelinePanel::exportRequested);
    row->addWidget(exportVideo);
    m_export = exportVideo;
    m_add = makeAddMenu();
    row->addWidget(m_add);
    row->addWidget(makeMoreMenu());
    return bar;
}

void TimelinePanel::addOpenComposite(QHBoxLayout* row) {
    m_back = makeToolButton(tr("Timeline"), "timelineBack", tr("Back to the timeline"));
    m_back->setIcon(QIcon(QStringLiteral(":/icons/arrow-left.svg")));
    m_back->setAccessibleName(tr("Back to the timeline"));
    connect(m_back, &QToolButton::clicked, this, &TimelinePanel::closeCompositeRequested);
    m_openName = new CompositeTag(this);
    m_openName->setObjectName(QStringLiteral("timelineCompositeName"));
    m_openName->setTextFormat(Qt::PlainText);  // it may come from a file
    m_openName->setFont(Theme::font(Theme::TextRole::BodyStrong));
    m_openUses = components::mutedLabel(QString(), this);
    m_openUses->setObjectName(QStringLiteral("timelineCompositeUses"));
    m_openUses->setWordWrap(false);
    m_openUses->setContentsMargins(Theme::kSpace2 - Theme::kSpace1, 0, 0, 0);  // the label gap from the tag, not the controls'
    for (QWidget* w : std::initializer_list<QWidget*>{m_back, m_openName, m_openUses}) {
        w->hide();
        row->addWidget(w);
    }
}

// What is on the bar: the timeline's own title and buttons, or the open composite's. A narrow timeline keeps only the way back.
void TimelinePanel::syncTopBar() {
    const Animation* a = m_doc ? &m_doc->animation() : nullptr;
    const CompositeHandle open = a ? a->composite(a->openComposite()) : nullptr;
    const bool compact = width() < compactWidth();
    if (m_title->isVisible())
        m_openName->setMinimumHeight(m_title->height());  // the bar keeps its height, and the lanes their place
    m_title->setVisible(!compact && !open);
    m_export->setVisible(!compact && !open);
    m_add->setVisible(!compact && !open);
    m_composites->setToolButtonStyle(compact ? Qt::ToolButtonIconOnly : Qt::ToolButtonTextBesideIcon);
    m_back->setVisible(open != nullptr);
    m_openName->setVisible(open && !compact);
    m_openUses->setVisible(open && !compact);
    const QColor colour = a ? track_labels::ofOpenComposite(*a) : QColor();
    if (m_openName->setColour(colour))
        emit openColourChanged(colour);
    if (open) {
        m_openName->setText(m_openName->fontMetrics().elidedText(open->name, Qt::ElideRight, composite_ink::kNameWidth));
        m_openUses->setText(CompositeList::usesText(animation_ops::blocksOf(*a, open->id)));
    }
    if (!compact)
        fitTopBar();
}

// Where the bar's row is wider than the timeline, Composites keeps its icon alone; then the count and Export go (the File menu has
// it), and an open composite's name is cut shorter.
void TimelinePanel::fitTopBar() {
    QLayout* row = m_composites->parentWidget()->layout();
    const QMargins edges = layout()->contentsMargins();
    const int room = width() - edges.left() - edges.right();
    const auto over = [row, room] {
        row->invalidate();  // with what was just hidden or cut
        return row->sizeHint().width() - room;
    };
    if (over() > 0)
        m_composites->setToolButtonStyle(Qt::ToolButtonIconOnly);
    if (over() > 0) {
        m_openUses->hide();
        m_export->hide();
    }
    if (const int by = over(); by > 0 && !m_openName->isHidden()) {
        const QFontMetrics metrics = m_openName->fontMetrics();
        const QString name = m_openName->text();
        m_openName->setText(metrics.elidedText(name, Qt::ElideRight, std::max(0, metrics.horizontalAdvance(name) - by)));
    }
}

void TimelinePanel::setCompositesShown(bool shown) {
    const QSignalBlocker block(m_composites);
    m_composites->setChecked(shown);
}

bool TimelinePanel::canMakeComposite() const {
    if (!m_doc || m_doc->openCompositeId())
        return false;
    const std::vector<FrameStrip::Cell> cells = m_strip->selectedCells();
    return !cells.empty() && std::ranges::none_of(cells, [this](const FrameStrip::Cell& c) { return m_strip->isBlock(c.track, c.frame); });
}

QWidget* TimelinePanel::makeTimelineMenu() {
    auto* b = makeToolButton(tr("Timeline"), "timelineMenu", tr("The timeline's menu"));
    b->setProperty("role", "timelineTitle");
    QMenu* menu = menuOf(b);
    connect(makeAction(menu, tr("Hide Timeline"), "timelineHide"), &QAction::triggered, this, &TimelinePanel::hideRequested);
    connect(makeAction(menu, tr("Keep Only This Frame …"), "timelineKeepOnly"), &QAction::triggered, this,
            &TimelinePanel::keepOnlyRequested);
    return b;
}

// The frame commands, Delete apart at the foot so it isn't chosen for Add Frame.
QWidget* TimelinePanel::makeFrameMenu() {
    auto* b = makeToolButton(tr("Frame"), "timelineFrameMenu", tr("New, duplicate, hold or delete frames"));
    QMenu* menu = menuOf(b);
    // The key shown beside it is the Animation menu's New Frame's; the item itself has none, so no key is taken twice.
    QAction* newFrame = makeAction(menu, tr("Add Frame") + QStringLiteral("\tShift+N"), "timelineNewFrame");
    connect(makeAction(menu, tr("Add Multiple …"), "timelineAddFrames"), &QAction::triggered, this, &TimelinePanel::addFramesRequested);
    menu->addSeparator();
    // Shift+D is Layer › Duplicate Layer's, which duplicates the frames while the timeline was used last.
    m_duplicate = makeAction(menu, tr("Duplicate") + QStringLiteral("\tShift+D"), "timelineDuplicate");
    m_repeat = makeAction(menu, tr("Repeat …"), "timelineRepeat");
    m_holdFrame = makeAction(menu, tr("Hold …"), "timelineHoldFrame");
    m_holdAlways = addHoldAlways(menu);
    m_holdAlways->setObjectName(QStringLiteral("timelineHoldAlways"));
    menu->addSeparator();
    m_makeComposite = makeAction(menu, tr("Create Composite from Selected"), "timelineMakeComposite");
    menu->addSeparator();
    m_delete = makeAction(menu, tr("Delete"), "timelineDelete");
    connect(newFrame, &QAction::triggered, this, &TimelinePanel::newFrameRequested);
    connect(m_duplicate, &QAction::triggered, this, &TimelinePanel::duplicateRequested);
    connect(m_repeat, &QAction::triggered, this, &TimelinePanel::repeatRequested);
    connect(m_holdFrame, &QAction::triggered, this, &TimelinePanel::askHold);
    connect(m_makeComposite, &QAction::triggered, this, &TimelinePanel::makeCompositeRequested);
    connect(m_delete, &QAction::triggered, this, &TimelinePanel::deleteRequested);
    return b;
}

// Play, the bar's one prominent button; its arrow opens Loop and Play's speed.
QWidget* TimelinePanel::makePlayButton() {
    m_play = makeToolButton(tr("Play"), "timelinePlay", tr("Play the animation (Space)"));
    m_play->setProperty("role", "primary");
    m_play->setIcon(glyphIcon(Glyph::Play));
    auto* menu = new QMenu(m_play);
    m_play->setMenu(menu);
    m_play->setPopupMode(QToolButton::MenuButtonPopup);
    m_loop = makeSwitch(menu, tr("Loop"), "timelineLoop", tr("Play the animation in a loop"));
    menu->addSeparator();
    addSpeeds(menu);
    connect(m_play, &QToolButton::clicked, this, &TimelinePanel::playRequested);
    connect(m_loop, &QAction::toggled, this, &TimelinePanel::loopRequested);
    return m_play;
}

// Play's speed (TimelineView::speed), in Play's menu under its heading: playback only, not an undo step; the frames and Export
// keep the frame rate. The presets, and Custom … for any from TimelineView::kMinSpeed to kMaxSpeed (up to ×10). The chosen one
// has a mark.
void TimelinePanel::addSpeeds(QMenu* menu) {
    auto* heading = new QWidget(menu);
    auto* line = new QHBoxLayout(heading);
    // In from the menu's edges as its items are (the style sheet's QMenu::item padding); the overline's capitals are its font's.
    line->setContentsMargins(Theme::kSpace3, Theme::kSpace1, Theme::kSpace5, Theme::kSpace1);
    line->addWidget(components::sectionHeading(tr("Play speed"), heading));
    auto* headingAction = new QWidgetAction(menu);
    headingAction->setObjectName(QStringLiteral("timelineSpeedHeading"));
    headingAction->setDefaultWidget(heading);
    headingAction->setEnabled(false);  // a heading, not an item to choose
    menu->addAction(headingAction);
    for (double speed : TimelineView::kSpeeds) {
        QAction* a = menu->addAction(speedText(speed));
        a->setObjectName(QStringLiteral("timelineSpeed%1").arg(static_cast<int>(std::lround(speed * 100))));
        a->setData(speed);
        m_speeds << a;
        connect(a, &QAction::triggered, this, [this, speed] { setSpeed(speed); });
    }
    menu->addSeparator();
    m_customSpeed = makeAction(menu, tr("Custom …"), "timelineSpeedCustom");
    connect(m_customSpeed, &QAction::triggered, this, [this] {
        if (!m_doc)
            return;
        if (const std::optional<double> speed = askSpeed(m_doc->animation().view.speed))
            setSpeed(*speed);
    });
    askSpeed = [this](double now) -> std::optional<double> {
        bool ok = false;
        const double speed = fixedDialog::getDouble(this, tr("Play Speed"), tr("Times the frame rate:"), now, TimelineView::kMinSpeed,
                                                    TimelineView::kMaxSpeed, 2, &ok);
        return ok ? std::optional<double>(speed) : std::nullopt;
    };
}

void TimelinePanel::setSpeed(double speed) {
    if (!m_doc)
        return;
    TimelineView view = m_doc->animation().view;
    view.speed = std::clamp(speed, TimelineView::kMinSpeed, TimelineView::kMaxSpeed);
    m_doc->setTimelineView(view);
}

QWidget* TimelinePanel::makeAddMenu() {
    auto* b = makeToolButton(tr("+ Add"), "timelineAddMenu", tr("Add a sound or a video"));
    QMenu* menu = menuOf(b);
    // No + Track here (feedback: "Remove the 'Add Track' option from the '+Add' dropdown"): + Add Track is under the rows.
    connect(makeAction(menu, tr("+ Sound …"), "timelineAddSound"), &QAction::triggered, this, &TimelinePanel::addSoundRequested);
    m_addVideo = makeAction(menu, tr("+ Video …"), "timelineAddVideo");
    connect(m_addVideo, &QAction::triggered, this, &TimelinePanel::addVideoRequested);
    return b;
}

// A label and a slider as one item of a menu.
QWidget* TimelinePanel::sliderRow(const QString& label, QSlider* slider) {
    auto* row = new QWidget(this);
    auto* line = new QHBoxLayout(row);
    line->setContentsMargins(Theme::kPanelSectionGap, Theme::kPanelRowGap / 2, Theme::kPanelSectionGap, Theme::kPanelRowGap / 2);
    line->addWidget(new QLabel(label, row), 1);
    slider->setParent(row);
    slider->setFixedWidth(kSliderWidth);
    line->addWidget(slider);
    return row;
}

// ⋯: the rest. The onion skin and its strength (feedback: "I should be able to adjust the strength of the onion skin"),
// frames or time (Show Time) and Fit.
QWidget* TimelinePanel::makeMoreMenu() {
    auto* b = makeToolButton(QStringLiteral("⋯"), "timelineMore", tr("More"));
    QMenu* menu = menuOf(b);
    m_onion = makeSwitch(menu, tr("Onion Skin"), "timelineOnionSkin", tr("Show the neighbouring frames faintly under this one"));
    connect(m_onion, &QAction::toggled, this, [this](bool on) {
        if (!m_doc)
            return;
        TimelineView view = m_doc->animation().view;
        view.onionSkin = on;
        m_doc->setTimelineView(view);
    });
    m_onionStrength = new QSlider(Qt::Horizontal, this);
    m_onionStrength->setObjectName(QStringLiteral("timelineOnionStrength"));
    m_onionStrength->setRange(TimelineView::kMinOnionOpacity, TimelineView::kMaxOnionOpacity);
    connect(m_onionStrength, &QSlider::valueChanged, this, [this](int value) {
        if (!m_doc)
            return;
        TimelineView view = m_doc->animation().view;
        view.onionOpacity = value;
        m_doc->setTimelineView(view);
    });
    auto* strength = new QWidgetAction(menu);
    strength->setDefaultWidget(sliderRow(tr("Strength"), m_onionStrength));
    menu->addAction(strength);
    connect(makeAction(menu, tr("Onion Skin Settings …"), "timelineOnionSettings"), &QAction::triggered, this,
            &TimelinePanel::onionSettingsRequested);
    menu->addSeparator();
    m_showTime =
        makeSwitch(menu, tr("Show Time"), "timelineShowTime", tr("The ruler, the frames and the play range in seconds instead of frames"));
    connect(m_showTime, &QAction::toggled, this, &TimelinePanel::setShowTime);
    auto* height = new QWidgetAction(menu);
    height->setObjectName(QStringLiteral("timelineHeightRow"));
    height->setDefaultWidget(sliderRow(tr("Height"), makeHeight()));
    menu->addAction(height);
    menu->addSeparator();
    connect(makeAction(menu, tr("Fit All Frames"), "timelineFit"), &QAction::triggered, this,
            [this] { m_zoom->setValue(m_strip->fitBeatWidth(m_scroll->viewport()->width())); });
    return b;
}

// Over the track headers, beside the ruler: the current track's eye, lock, duplicate and delete, as the mock's.
QWidget* TimelinePanel::makeTrackBar() {
    auto* bar = new QWidget(this);
    bar->setObjectName(QStringLiteral("timelineTrackBar"));
    // The ruler's ground and bottom line, so the rows scrolled up under it end at its edge, as the lanes end at the ruler's.
    bar->setAttribute(Qt::WA_StyledBackground);
    bar->setFixedSize(TrackHeaders::kWidth, TimeRuler::kHeight);
    auto* row = new QHBoxLayout(bar);
    row->setContentsMargins(Theme::kPanelColumnGap, 0, Theme::kPanelColumnGap, 0);
    row->setSpacing(Theme::kPanelColumnGap);
    const auto iconButton = [&](const char* icon, const char* name, const QString& tip) {
        QToolButton* b = makeToolButton(QString(), name, tip);
        b->setParent(bar);
        b->setIcon(QIcon(QStringLiteral(":/icons/%1.svg").arg(QLatin1String(icon))));
        b->setFixedSize(kTrackBarButton, kTrackBarButton);
        b->setToolButtonStyle(Qt::ToolButtonIconOnly);
        b->setProperty("role", "fixedTool");
        row->addWidget(b);
        return b;
    };
    m_trackEye = iconButton("visible", "timelineTrackEye", tr("Hide or show the current track"));
    m_trackLock = iconButton("lock", "timelineTrackLock", tr("Lock or unlock the current track"));
    m_trackLock->setCheckable(true);
    m_trackDuplicate = iconButton("layer-duplicate", "timelineTrackDuplicate", tr("Duplicate the current track"));
    m_trackDelete = iconButton("layer-delete", "timelineTrackDelete", tr("Delete the current track"));
    row->addStretch(1);
    const auto current = [this] { return m_doc && !m_doc->animation().tracks.empty() ? m_doc->animation().currentTrack : -1; };
    connect(m_trackEye, &QToolButton::clicked, this, [this, current] {
        if (const int t = current(); t >= 0)
            emit trackHiddenRequested(t, !m_doc->animation().tracks[static_cast<std::size_t>(t)].hidden);
    });
    connect(m_trackLock, &QToolButton::clicked, this, [this, current] {
        if (const int t = current(); t >= 0)
            emit trackLockedRequested(t, !m_doc->animation().tracks[static_cast<std::size_t>(t)].locked);
    });
    connect(m_trackDuplicate, &QToolButton::clicked, this, [this, current] {
        if (const int t = current(); t >= 0)
            emit duplicateTrackRequested(t);
    });
    connect(m_trackDelete, &QToolButton::clicked, this, [this, current] {
        if (const int t = current(); t >= 0)
            emit deleteTrackRequested(t);
    });
    return bar;
}

// The mock's bottom bar: |◀ ◀ ▶ ▶ ▶| │ Start End Duration ······ − zoom + ⛶
// The bottom bar's two halves: the transport, the rate and the play range on the left; the zoom and maximise on the right. In a timeline too narrow for both side by side, the right half goes under the left (resizeEvent), so nothing is
// squeezed past its text.
QWidget* TimelinePanel::makeBottomBar() {
    auto* bar = new QWidget(this);
    m_bottomRows = new QBoxLayout(QBoxLayout::LeftToRight, bar);
    m_bottomRows->setContentsMargins(0, 0, 0, 0);
    m_bottomRows->setSpacing(0);  // each half ends in its stretch: gaps only between controls, so one row fits at 1280 px
    m_bottomLeft = new QWidget(bar);
    m_bottomLeft->setObjectName(QStringLiteral("timelineBottomLeft"));
    auto* left = new QHBoxLayout(m_bottomLeft);
    left->setContentsMargins(0, 0, 0, 0);
    left->setSpacing(0);
    m_transport = makeTransport();
    left->addWidget(m_transport);
    left->addSpacing(kBarGap);
    QWidget* range = makeRange();
    left->addWidget(range);
    left->addStretch(1);
    m_bottomRight = new QWidget(bar);
    m_bottomRight->setObjectName(QStringLiteral("timelineBottomRight"));
    auto* right = new QHBoxLayout(m_bottomRight);
    right->setContentsMargins(0, 0, 0, 0);
    right->setSpacing(0);
    right->addStretch(1);
    m_zoomBox = makeZoom();
    right->addWidget(m_zoomBox);
    m_secondary << m_zoomBox;
    auto* maximize = makeToolButton(QString(), "timelineMaximize", tr("The timeline as tall as the window allows"));
    maximize->setIcon(glyphIcon(Glyph::Maximize));
    maximize->setToolButtonStyle(Qt::ToolButtonIconOnly);
    maximize->setCheckable(true);
    connect(maximize, &QToolButton::toggled, this, &TimelinePanel::maximizeToggled);
    right->addSpacing(kBarGap);
    right->addWidget(maximize);
    m_maximize = maximize;
    m_bottomRows->addWidget(m_bottomLeft, 1);
    m_bottomRows->addWidget(m_bottomRight, 1);
    return bar;
}

QWidget* TimelinePanel::makeTransport() {
    auto* box = new QWidget(this);
    box->setObjectName(QStringLiteral("timelineTransport"));
    box->setProperty("role", "timelineGroup");
    box->setAttribute(Qt::WA_StyledBackground);
    auto* row = new QHBoxLayout(box);
    row->setContentsMargins(kBarGap, 0, kBarGap, 0);
    row->setSpacing(0);
    const auto step = [&](Glyph glyph, const char* name, const QString& tip) {
        QToolButton* b = makeToolButton(QString(), name, tip);
        b->setParent(box);
        b->setIcon(glyphIcon(glyph));
        b->setToolButtonStyle(Qt::ToolButtonIconOnly);
        b->setProperty("role", "fixedTool");
        row->addWidget(b);
        return b;
    };
    connect(step(Glyph::First, "timelineFirst", tr("First Frame")), &QToolButton::clicked, this, &TimelinePanel::firstRequested);
    connect(step(Glyph::Previous, "timelinePrevious", tr("Previous Frame")), &QToolButton::clicked, this,
            &TimelinePanel::previousRequested);
    m_playBottom = step(Glyph::Play, "timelinePlayBottom", tr("Play the animation (Space)"));
    connect(m_playBottom, &QToolButton::clicked, this, &TimelinePanel::playRequested);
    connect(step(Glyph::Next, "timelineNext", tr("Next Frame")), &QToolButton::clicked, this, &TimelinePanel::nextRequested);
    connect(step(Glyph::Last, "timelineLast", tr("Last Frame")), &QToolButton::clicked, this, &TimelinePanel::lastRequested);
    return box;
}

// The frame rate; the play range, in beats from 0 as the ruler counts them, and how long it plays. In a timeline too narrow for
// them they fold behind a button showing them (foldRange), whose menu holds fields of their own beside their names.
QWidget* TimelinePanel::makeRange() {
    auto* group = new QWidget(this);
    auto* both = new QHBoxLayout(group);
    both->setContentsMargins(0, 0, 0, 0);
    both->setSpacing(0);
    m_rangeBox = new QWidget(group);
    auto* row = new QHBoxLayout(m_rangeBox);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(kBarGap);
    m_barRange = makeRangeFields(m_rangeBox, {"timelineRate", "timelineRangeStart", "timelineRangeEnd", "timelineDuration"});
    for (QWidget* field : std::initializer_list<QWidget*>{m_barRange.rate, m_barRange.start, m_barRange.end, m_barRange.duration})
        row->addWidget(field);
    m_rate = m_barRange.rate;
    m_rangeStart = m_barRange.start;
    m_rangeEnd = m_barRange.end;
    m_duration = m_barRange.duration;
    // The bar's fields say what they are ("Rate: 24 fps"); the menu's have their names beside them.
    m_rate->setPrefix(tr("Rate: "));
    m_rangeStart->setPrefix(tr("Start: "));
    m_rangeEnd->setPrefix(tr("End: "));
    both->addWidget(m_rangeBox);

    m_rangeButton = makeToolButton(QString(), "timelineRangeButton", tr("The frame rate and the play range"));
    m_rangeButton->setParent(group);
    m_rangeButton->hide();
    QMenu* menu = menuOf(m_rangeButton);
    auto* fields = new QWidget(menu);
    auto* grid = new QGridLayout(fields);
    // In from the menu's edges as the ⋯ menu's rows are (sliderRow); the names a label's gap from their fields.
    grid->setContentsMargins(Theme::kPanelSectionGap, Theme::kPanelRowGap / 2, Theme::kPanelSectionGap, Theme::kPanelRowGap / 2);
    grid->setHorizontalSpacing(Theme::compact::kLabelGap);
    grid->setVerticalSpacing(Theme::compact::kRowGap);
    m_menuRange = makeRangeFields(fields, {"timelineFoldedRate", "timelineFoldedStart", "timelineFoldedEnd", "timelineFoldedDuration"});
    const std::pair<QString, QWidget*> rows[] = {{tr("Rate"), m_menuRange.rate},
                                                 {tr("Start"), m_menuRange.start},
                                                 {tr("End"), m_menuRange.end},
                                                 {tr("Duration"), m_menuRange.duration}};
    for (int i = 0; i < static_cast<int>(std::size(rows)); ++i) {
        grid->addWidget(components::mutedLabel(rows[i].first, fields), i, 0);
        grid->addWidget(rows[i].second, i, 1);
    }
    auto* action = new QWidgetAction(menu);
    action->setObjectName(QStringLiteral("timelineRangeFields"));
    action->setDefaultWidget(fields);
    menu->addAction(action);
    both->addWidget(m_rangeButton);
    return group;
}

// One set of the fields, named `names` (rate, start, end, duration). Either set changes the animation; syncRange fills both.
TimelinePanel::RangeFields TimelinePanel::makeRangeFields(QWidget* parent, const QStringList& names) {
    RangeFields f;
    f.rate = new RateSpinBox(parent);
    f.rate->setObjectName(names[0]);
    f.rate->setSuffix(tr(" fps"));
    f.rate->setRange(Animation::kMinFps, Animation::kMaxFps);
    f.rate->setKeyboardTracking(false);  // one change, one undo step, when typed
    f.rate->setToolTip(tr("The animation's frame rate: frames a second"));
    connect(f.rate, &QDoubleSpinBox::valueChanged, this, &TimelinePanel::setRate);
    const auto beats = [&](const QString& name, const QString& tip, bool showsEnd) {
        auto* spin = new BeatSpinBox(showsEnd, parent);
        spin->setObjectName(name);
        spin->setKeyboardTracking(false);  // one change when typed, not one a key
        spin->setToolTip(tip);
        return spin;
    };
    f.start = beats(names[1], tr("The first frame Play plays and loops from"), false);
    f.end = beats(names[2], tr("Where Play ends: the end of the last frame it plays"), true);
    for (QSpinBox* spin : {f.start, f.end})
        connect(spin, &QSpinBox::valueChanged, this, [this, f] { setPlayRange(f.start->value(), f.end->value()); });
    // A plain label: frames or time are switched in ⋯ ▸ Show Time only, not by a click here.
    f.duration = new QLabel(parent);
    f.duration->setObjectName(names[3]);
    return f;
}

void TimelinePanel::foldRange(bool folded) {
    m_rangeFolded = folded;
    m_rangeBox->setVisible(!folded);
    m_rangeButton->setVisible(folded);
}

// One row: the rate and the play range fold behind their button where the row with the bar's fields in it is wider than the
// timeline, and come back as soon as it fits. The width is worked out from the parts' own, which don't change with what is shown:
// at every UI size and whatever the fields say. The narrowest timeline (`compact`, the zoom gone) keeps them folded; if even its
// folded row doesn't fit, the right half goes under the left.
void TimelinePanel::fitBottomBar(bool compact) {
    const int sides = m_transport->sizeHint().width() + kBarGap + (compact ? 0 : m_zoomBox->sizeHint().width()) + kBarGap +
                      m_maximize->sizeHint().width();
    const bool folded = compact || width() < sides + m_rangeBox->sizeHint().width();
    foldRange(folded);
    const int row = sides + (folded ? m_rangeButton : m_rangeBox)->sizeHint().width();
    m_bottomRows->setDirection(width() < row ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
}

// The tracks' height: its slider, for the ⋯ menu's Height row (in the bottom bar until 2026-12-15).
QSlider* TimelinePanel::makeHeight() {
    m_laneHeight = new QSlider(Qt::Horizontal, this);
    m_laneHeight->setObjectName(QStringLiteral("timelineTrackHeight"));
    m_laneHeight->setRange(FrameStrip::kMinLaneScale, 100);
    m_laneHeight->setValue(m_strip->laneScale());
    m_laneHeight->setToolTip(tr("The tracks' height: smaller shows more tracks (Ctrl+Shift+wheel)"));
    connect(m_laneHeight, &QSlider::valueChanged, m_strip, &FrameStrip::setLaneScale);
    return m_laneHeight;
}

QWidget* TimelinePanel::makeZoom() {
    auto* box = new QWidget(this);
    auto* row = new QHBoxLayout(box);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(kBarGap);
    m_zoom = new QSlider(Qt::Horizontal, box);
    m_zoom->setObjectName(QStringLiteral("timelineZoom"));
    m_zoom->setRange(FrameStrip::kMinBeatWidth, FrameStrip::kMaxBeatWidth);
    m_zoom->setValue(m_strip->beatWidth());
    m_zoom->setFixedWidth(kSliderWidth);
    m_zoom->setToolTip(tr("The frames' width (Ctrl+wheel)"));
    connect(m_zoom, &QSlider::valueChanged, m_strip, &FrameStrip::setBeatWidth);
    const auto zoomButton = [&](const char* icon, const char* name, const QString& tip, double by) {
        QToolButton* b = makeToolButton(QString(), name, tip);
        b->setParent(box);
        b->setIcon(QIcon(QStringLiteral(":/icons/%1.svg").arg(QLatin1String(icon))));
        b->setToolButtonStyle(Qt::ToolButtonIconOnly);
        b->setProperty("role", "fixedTool");
        connect(b, &QToolButton::clicked, this, [this, by] {
            const int was = m_zoom->value();
            const int wanted = static_cast<int>(std::lround(was * by));
            m_zoom->setValue(wanted != was ? wanted : was + (by > 1 ? 1 : -1));
        });
        return b;
    };
    row->addWidget(zoomButton("zoom-out", "timelineZoomOut", tr("Narrower frames"), 1.0 / kZoomPerPress));
    row->addWidget(m_zoom);
    row->addWidget(zoomButton("zoom-in", "timelineZoomIn", tr("Wider frames"), kZoomPerPress));
    return box;
}

bool TimelinePanel::eventFilter(QObject* watched, QEvent* event) {
    if (watched == m_scroll && (event->type() == QEvent::Resize || event->type() == QEvent::Move))
        placeHeadersOverLanes();
    if (event->type() == QEvent::Wheel) {
        auto* wheel = static_cast<QWheelEvent*>(event);
        if (wheel->modifiers() & Qt::ControlModifier)
            return zoomByWheel(watched, wheel);
        return scrollLanes(watched, wheel);
    }
    return QWidget::eventFilter(watched, event);
}

// How far a wheel event turned, in notches (a mouse's click is one; a touchpad sends fractions). Some systems turn a
// Shift+wheel into a sideways one themselves, so a sideways turn counts when there is no upright one.
double TimelinePanel::wheelNotches(const QWheelEvent* event) {
    const QPoint angle = event->angleDelta();
    return (angle.y() != 0 ? angle.y() : angle.x()) / kWheelNotch;
}

// Feedback: "Ctrl+mouse wheel on the timeline should zoom in and out. Ctrl+shift+mouse wheel should increase/decrease
// height of the timeline". Through the sliders, so they show it. Zooming keeps the beat under the pointer where it is.
bool TimelinePanel::zoomByWheel(QObject* over, QWheelEvent* event) {
    const double notches = wheelNotches(event);
    event->accept();
    if (notches == 0.0)
        return true;
    const int sign = notches > 0 ? 1 : -1;
    if (event->modifiers() & Qt::ShiftModifier) {
        const int step = static_cast<int>(std::lround(notches * kHeightPerNotch));
        m_laneHeight->setValue(m_laneHeight->value() + (step != 0 ? step : sign));
        return true;
    }
    const int was = m_strip->beatWidth();
    int wanted = static_cast<int>(std::lround(was * std::pow(kZoomPerNotch, notches)));
    if (wanted == was)
        wanted += sign;
    // The pointer's place along the lanes, in the strip's pixels. Through the screen, as the ruler and the headers aren't the
    // strip's parents, and Qt 6.5's mapFrom() crashes on a widget that isn't.
    auto* w = qobject_cast<QWidget*>(over);
    const int pointerX =
        w ? m_strip->mapFromGlobal(w->mapToGlobal(event->position())).toPoint().x() : m_strip->xOfBeat(m_doc ? m_doc->beat() : 0);
    const double beat = double(pointerX - FrameStrip::kMargin) / was;
    m_zoom->setValue(wanted);
    const int movedBy = static_cast<int>(std::lround(FrameStrip::kMargin + beat * m_strip->beatWidth())) - pointerX;
    m_scroll->horizontalScrollBar()->setValue(m_scroll->horizontalScrollBar()->value() + movedBy);
    return true;
}

void TimelinePanel::toggleCollapsed(int track) {
    if (!m_doc || track < 0 || track >= m_doc->animation().trackCount())
        return;
    TimelineView view = m_doc->animation().view;
    const int id = m_doc->animation().tracks[static_cast<std::size_t>(track)].id;
    if (!view.collapsed.erase(id))
        view.collapsed.insert(id);
    m_doc->setTimelineView(view);
}

// Over the headers the wheel scrolls the tracks up and down, as over the lanes; with Shift, anywhere, it scrolls along the
// frames (where Qt's own Shift+wheel would page up and down). Over the lanes without Shift the scroll area does it itself.
bool TimelinePanel::scrollLanes(QObject* over, QWheelEvent* event) {
    const bool sideways = event->modifiers() & Qt::ShiftModifier;
    if (!sideways && (over == m_scroll->viewport() || over == m_strip))
        return false;
    // Some systems turn a Shift+wheel into a sideways one themselves.
    const QPoint pixels = event->pixelDelta(), angle = event->angleDelta();
    const int along = pixels.isNull() ? (angle.y() != 0 ? angle.y() : angle.x()) : (pixels.y() != 0 ? pixels.y() : pixels.x());
    QScrollBar* bar = sideways ? m_scroll->horizontalScrollBar() : m_scroll->verticalScrollBar();
    const int step = pixels.isNull() ? along * QApplication::wheelScrollLines() * bar->singleStep() / 120 : along;
    bar->setValue(bar->value() - step);
    event->accept();
    return true;
}

QPushButton* TimelinePanel::makeButton(const QString& text, const char* name, const QString& tip) {
    auto* b = new QPushButton(text, this);
    b->setObjectName(QString::fromLatin1(name));
    b->setFocusPolicy(Qt::NoFocus);
    button_tips::setButtonTip(b, tip);
    return b;
}

// In a timeline too narrow for the track column beside the lanes, the column folds to a strip and the lanes keep the room, and
// the bars keep only Frame, Play (its icon), ⋯, the transport and the rate and play range folded behind their button: the
// Timeline and + Add menus, undo and redo, the speed, Export and the zoom go (the canvas's title bar, the Edit, Animation and File
// menus and Ctrl+wheel still have them), so what stays can be read. Wider, the rate and play range fold while the bottom bar's
// row doesn't fit (fitBottomBar).
void TimelinePanel::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    const bool compact = width() < compactWidth();
    m_side->setVisible(!compact);
    foldHeaders(compact);
    for (QWidget* w : m_secondary)
        w->setVisible(!compact);
    syncTopBar();
    m_play->setToolButtonStyle(compact ? Qt::ToolButtonIconOnly : Qt::ToolButtonTextBesideIcon);
    fitBottomBar(compact);
    m_strip->relayout();
}

// The headers and their bar give way to the folded strip and », or come back in its place.
void TimelinePanel::foldHeaders(bool folded) {
    if (folded == m_headersFolded)
        return;
    openHeadersOverLanes(false);  // while still folded, so it closes
    m_headersFolded = folded;
    if (folded) {
        m_lanes->removeWidget(m_headers);  // over the lanes when » opens it, out of the column
        m_headers->hide();
    } else {
        m_lanes->addWidget(m_headers, 1, 0);
        m_headers->show();
    }
    m_trackBar->setVisible(!folded);
    m_unfold->setVisible(folded);
    m_folded->setVisible(folded);
}

bool TimelinePanel::headersOpenOverLanes() const {
    return m_headersFolded && m_headers->isVisible();
}

// The full headers, as wide as beside the lanes, over the lanes' left side from the strip's edge; » again, Esc or a press
// elsewhere in the window closes them.
void TimelinePanel::openHeadersOverLanes(bool open) {
    if (!m_headersFolded)
        return;
    if (m_unfold->isChecked() != open) {
        m_unfold->setChecked(open);  // its toggled signal comes back here
        return;
    }
    m_unfold->setText(open ? QStringLiteral("«") : QStringLiteral("»"));
    m_headers->setRaised(open);
    if (open) {
        placeHeadersOverLanes();
        m_headers->raise();
        m_headers->show();
        qApp->installEventFilter(m_headersCloser);
    } else {
        m_headers->hide();
        qApp->removeEventFilter(m_headersCloser);
    }
}

void TimelinePanel::placeHeadersOverLanes() {
    if (!m_headersFolded)
        return;
    const QRect lanes = m_scroll->geometry();
    m_headers->setGeometry(lanes.left(), lanes.top(), std::min<int>(TrackHeaders::kWidth, lanes.width()), lanes.height());
}

bool TimelinePanel::closesHeadersOverLanes(QObject* watched, QEvent* event) {
    if (!headersOpenOverLanes() || !watched->isWidgetType())
        return false;
    auto* w = static_cast<QWidget*>(watched);
    if (event->type() == QEvent::KeyPress && static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape && w->window() == window()) {
        openHeadersOverLanes(false);
        return true;
    }
    // A press in the window outside them; not in a menu or dialog the headers opened (a track's menu, Rename).
    const bool press = event->type() == QEvent::MouseButtonPress || event->type() == QEvent::TabletPress;
    if (press && w->window() == window() && w != m_unfold && w != m_headers && !m_headers->isAncestorOf(w))
        openHeadersOverLanes(false);
    return false;
}

void TimelinePanel::goToTrack(int track) {
    const Animation* a = m_doc ? &m_doc->animation() : nullptr;
    if (a && track < a->trackCount() && a->tracks[static_cast<std::size_t>(track)].hasFrames())
        report(m_doc->goToCell(track, a->tracks[static_cast<std::size_t>(track)].frameAtBeat(m_doc->beat())));
}

// Left and Right, alone, step a frame back and forward while the timeline has the keyboard: the track headers' keys come here
// unused, as the ruler's; the lanes' come from the strip (stepRequested), before their scroll area takes them.
void TimelinePanel::keyPressEvent(QKeyEvent* event) {
    if ((event->modifiers() & ~Qt::KeypadModifier) == Qt::NoModifier && (event->key() == Qt::Key_Left || event->key() == Qt::Key_Right)) {
        stepFrame(event->key() == Qt::Key_Left ? -1 : 1);
        return;
    }
    QWidget::keyPressEvent(event);
}

void TimelinePanel::stepFrame(int step) {
    if (step < 0)
        emit previousRequested();
    else
        emit nextRequested();
}

QAbstractButton* TimelinePanel::button(const QString& objectName) const {
    return findChild<QAbstractButton*>(objectName);
}

QAction* TimelinePanel::action(const QString& objectName) const {
    return findChild<QAction*>(objectName);
}

void TimelinePanel::setDocument(Document* doc) {
    if (m_doc) {
        m_doc->disconnect(this);
        m_doc->undoStack()->disconnect(this);
    }
    m_doc = doc;
    m_strip->setDocument(doc);
    m_folded->setDocument(doc);
    m_strip->setSelectionScope(this);
    m_headers->setDocument(doc);
    m_ruler->setDocument(doc);
    if (doc) {
        connect(doc, &Document::animationChanged, this, &TimelinePanel::syncButtons);
        connect(doc, &Document::currentFrameChanged, this, [this] {
            syncButtons();
            // The playhead's beat stays in sight (a long-held frame's cell may be wider than the lanes).
            m_scroll->ensureVisible(m_strip->xOfBeat(m_doc->beat()) + m_strip->beatWidth() / 2, m_strip->cellRect(0).center().y(),
                                    m_strip->beatWidth() * 2, 0);
        });
        connect(doc->undoStack(), &QUndoStack::canUndoChanged, m_undo, &QWidget::setEnabled);
        connect(doc->undoStack(), &QUndoStack::canRedoChanged, m_redo, &QWidget::setEnabled);
    }
    setEnabled(doc != nullptr);
    m_undo->setEnabled(doc && doc->undoStack()->canUndo());
    m_redo->setEnabled(doc && doc->undoStack()->canRedo());
    syncButtons();
}

std::vector<int> TimelinePanel::selectedFrames() const {
    return m_strip->selectedFrames();
}

void TimelinePanel::setPlaying(bool playing) {
    m_play->setText(playing ? tr("Stop") : tr("Play"));
    m_play->setIcon(glyphIcon(playing ? Glyph::Stop : Glyph::Play));
    m_playBottom->setIcon(glyphIcon(playing ? Glyph::Stop : Glyph::Play));
}

void TimelinePanel::syncButtons() {
    const Animation* a = m_doc ? &m_doc->animation() : nullptr;
    // Every track's selected frames (decided 2026-12-15): Delete is off when it would leave a track without frames.
    std::map<int, int> selectedOn;  // track → its frames selected
    for (const FrameStrip::Cell& c : m_strip->selectedCells())
        ++selectedOn[c.track];
    const bool emptiesATrack = std::ranges::any_of(selectedOn, [a](const auto& on) {
        return a->tracks.empty() ? on.second >= a->frameCount() : on.second >= a->tracks[static_cast<std::size_t>(on.first)].frameCount();
    });
    m_delete->setEnabled(a && !emptiesATrack);
    m_duplicate->setEnabled(a != nullptr);
    m_repeat->setEnabled(a != nullptr);
    m_holdFrame->setEnabled(a != nullptr);
    m_makeComposite->setEnabled(canMakeComposite());
    const bool always = holdAlwaysOffered();
    m_holdAlways->setEnabled(always);
    const QSignalBlocker blockAlways(m_holdAlways);
    m_holdAlways->setChecked(always && std::ranges::all_of(m_strip->selectedCells(), [a](const FrameStrip::Cell& c) {
                                 return a->tracks[static_cast<std::size_t>(c.track)].frames.back().holdAlways;
                             }));
    const QSignalBlocker blockOnion(m_onion), blockLoop(m_loop), blockStrength(m_onionStrength);
    m_onion->setChecked(a && a->view.onionSkin);
    m_loop->setChecked(a && a->loop);
    m_onionStrength->setValue(a ? a->view.onionOpacity : TimelineView{}.onionOpacity);
    m_onionStrength->setEnabled(a && a->view.onionSkin);
    syncSwitches();
    const double speed = a ? a->view.speed : 1.0;
    bool preset = false;
    for (QAction* s : m_speeds) {
        s->setIcon(markIcon(s->data().toDouble() == speed));
        preset = preset || s->data().toDouble() == speed;
    }
    m_customSpeed->setIcon(markIcon(!preset));
    m_customSpeed->setText(preset ? tr("Custom …") : tr("Custom (%1) …").arg(speedText(speed)));
    syncTopBar();
    syncTrackBar();
    syncRange();
}

// The track headers' bar acts on the current track: its eye shows whether it is hidden, its lock whether it is locked.
void TimelinePanel::syncTrackBar() {
    const Animation* a = m_doc ? &m_doc->animation() : nullptr;
    const AnimationTrack* t = a && !a->tracks.empty() ? a->track() : nullptr;
    m_trackEye->setIcon(QIcon(t && t->hidden ? QStringLiteral(":/icons/hidden.svg") : QStringLiteral(":/icons/visible.svg")));
    m_trackEye->setEnabled(t != nullptr);
    const QSignalBlocker block(m_trackLock);
    m_trackLock->setChecked(t && t->locked);
    m_trackLock->setEnabled(t != nullptr);
    m_trackDuplicate->setEnabled(t && t->isDrawn());
    m_trackDelete->setEnabled(t && !t->locked && a->trackCount() > 1);
}

// The play range's fields, in beats from 0 as the ruler counts them, and its length.
void TimelinePanel::syncRange() {
    fillRangeFields(m_barRange, true);
    fillRangeFields(m_menuRange, false);
    // "24 fps · 0f–8f": the rate, and the play range as Start and End show it.
    m_rangeButton->setText(
        tr("%1 · %2–%3").arg(m_rate->cleanText() + m_rate->suffix(), m_rangeStart->cleanText(), m_rangeEnd->cleanText()));
}

void TimelinePanel::fillRangeFields(const RangeFields& f, bool inBar) {
    const Animation* a = m_doc ? &m_doc->animation() : nullptr;
    const int last = a ? std::max(0, a->totalBeats() - 1) : 0;
    const QSignalBlocker blockStart(f.start), blockEnd(f.end), blockRate(f.rate);
    f.rate->setValue(a ? a->fps : Animation{}.fps);
    f.start->setRange(0, last);
    f.end->setRange(0, last);
    f.start->setValue(a ? a->playFirst() : 0);
    f.end->setValue(a ? a->playLast() : 0);
    const double fps = a ? a->fps : Animation{}.fps;
    for (QSpinBox* spin : {f.start, f.end})
        static_cast<BeatSpinBox*>(spin)->setUnits(fps, m_showTime->isChecked());
    const int beats = a ? a->playLast() - a->playFirst() + 1 : 0;
    const QString duration = TimeRuler::beatLabel(beats, fps, m_showTime->isChecked());
    f.duration->setText(inBar ? tr("Duration: %1").arg(duration) : duration);
}

// The frame rate, as Timeline Settings set it: one undo step.
void TimelinePanel::setRate(double fps) {
    if (m_doc)
        report(m_doc->setPlayback(fps, m_doc->animation().loop));
    syncRange();
}

// The End field at the animation's last beat follows the animation as it grows (Animation::playEnd -1).
void TimelinePanel::setPlayRange(int start, int end) {
    if (!m_doc)
        return;
    const int last = std::max(0, m_doc->animation().totalBeats() - 1);
    end = std::max(start, end);
    report(m_doc->setPlayRange(start, end >= last ? -1 : end));
    syncRange();
}

// Frames or time, for the ruler, the frames' labels and the play range; kept in the settings.
void TimelinePanel::setShowTime(bool asTime) {
    {
        const QSignalBlocker block(m_showTime);
        m_showTime->setChecked(asTime);
    }
    syncSwitches();
    m_ruler->setShowTime(asTime);
    m_strip->setShowTime(asTime);
    app_identity::settings().setValue(kShowTimeKey, asTime);
    syncRange();
}

// The switches' rows show their items, set above with their signals blocked.
void TimelinePanel::syncSwitches() {
    for (QAction* action : m_switches) {
        auto* row = static_cast<QToolButton*>(static_cast<QWidgetAction*>(action)->defaultWidget());
        const QSignalBlocker block(row);
        row->setChecked(action->isChecked());
    }
}

bool TimelinePanel::showsTime() const {
    return m_showTime->isChecked();
}

void TimelinePanel::showFrameMenu(int frame, const QPoint& globalPos) {
    if (m_strip->selectedCells().size() == 1 && m_strip->isBlock(m_doc->animation().currentTrack, frame)) {
        showBlockMenu(frame, globalPos);
        return;
    }
    QMenu menu(this);
    menu.setObjectName(QStringLiteral("frameMenu"));
    QAction* duplicate = menu.addAction(tr("Duplicate Frame"));
    QAction* hold = menu.addAction(tr("Hold …"));
    QAction* always = addHoldAlways(&menu);
    always->setEnabled(m_holdAlways->isEnabled());
    always->setChecked(m_holdAlways->isChecked());
    QAction* clear = menu.addAction(tr("Clear Frame"));
    menu.addSeparator();
    QAction* make = menu.addAction(m_makeComposite->text());
    make->setEnabled(m_makeComposite->isEnabled());
    menu.addSeparator();
    QAction* remove = menu.addAction(tr("Delete Frame"));
    remove->setEnabled(m_delete->isEnabled());
    QAction* chosen = menu.exec(globalPos);
    if (chosen == duplicate)
        emit duplicateRequested();
    else if (chosen == hold)
        askHold();
    else if (chosen == clear)
        emit clearFramesRequested();
    else if (chosen == make)
        emit makeCompositeRequested();
    else if (chosen == remove)
        emit deleteRequested();
}

// A block chosen alone, on the current track.
void TimelinePanel::showBlockMenu(int block, const QPoint& globalPos) {
    const Animation& a = m_doc->animation();
    const int composite = a.track()->frames[static_cast<std::size_t>(block)].composite;
    const int beat = a.track()->frameAtBeat(a.beat) == block ? animation_ops::compositeBeat(a, *a.track(), a.beat) : 0;
    QMenu menu(this);
    menu.setObjectName(QStringLiteral("blockMenu"));
    QAction* open = menu.addAction(tr("Open Composite"));
    QAction* repeat = menu.addAction(tr("Repeat …"));
    QAction* apart = menu.addAction(tr("Break Apart"));
    QAction* rename = menu.addAction(tr("Rename …"));
    menu.addSeparator();
    QAction* remove = menu.addAction(tr("Delete"));
    remove->setEnabled(m_delete->isEnabled());
    QAction* chosen = menu.exec(globalPos);
    if (chosen == open)
        emit openCompositeRequested(composite, beat);
    else if (chosen == repeat)
        emit repeatRequested();
    else if (chosen == apart)
        emit breakApartRequested(block);
    else if (chosen == rename)
        askCompositeName(composite);
    else if (chosen == remove)
        emit deleteRequested();
}
}

namespace doodlebold {

// Hold Always is offered on tracks' last frames alone, chosen by themselves, one a track (AnimationFrame::holdAlways).
bool TimelinePanel::holdAlwaysOffered() const {
    if (!m_doc || m_doc->animation().tracks.empty())
        return false;
    const Animation& a = m_doc->animation();
    const std::vector<FrameStrip::Cell> cells = m_strip->selectedCells();
    return std::ranges::all_of(cells, [&](const FrameStrip::Cell& c) {
        const AnimationTrack& t = a.tracks[static_cast<std::size_t>(c.track)];
        return c.frame == t.frameCount() - 1;
    });
}

QAction* TimelinePanel::addHoldAlways(QMenu* menu) {
    QAction* always = menu->addAction(tr("Hold Always"));
    always->setCheckable(true);
    always->setToolTip(tr("Show this frame until the timeline's end, however long the other tracks grow"));
    connect(always, &QAction::triggered, this, &TimelinePanel::holdAlwaysRequested);
    return always;
}

void TimelinePanel::askHold() {
    if (!m_doc)
        return;
    bool ok = false;
    const int now = m_doc->animation().holdOf(selectedFrames().front());
    const std::vector<FrameStrip::Cell> cells = m_strip->selectedCells();
    const bool blocks = std::ranges::any_of(cells, [this](const FrameStrip::Cell& c) { return m_strip->isBlock(c.track, c.frame); });
    const int most = blocks ? AnimationFrame::kMaxBlockBeats : AnimationFrame::kMaxHold;  // each frame keeps to its own limit
    const int hold = fixedDialog::getInt(this, tr("Hold Frame"), tr("Beats to hold the selected frames for:"), now, 1, most, 1, &ok);
    if (ok)
        emit holdSetRequested(hold);
}

void TimelinePanel::showSoundMenu(int id, const QPoint& globalPos) {
    if (!m_doc)
        return;
    QMenu menu(this);
    menu.setObjectName(QStringLiteral("soundMenu"));
    QAction* start = menu.addAction(tr("Start At …"));
    QAction* end = menu.addAction(tr("End At …"));
    const auto clipIt =
        std::find_if(m_doc->animation().sounds.begin(), m_doc->animation().sounds.end(), [id](const SoundClip& c) { return c.id == id; });
    const bool muted = clipIt != m_doc->animation().sounds.end() && clipIt->muted;
    QAction* mute = menu.addAction(muted ? tr("Unmute") : tr("Mute"));
    menu.addSeparator();
    QAction* remove = menu.addAction(tr("Remove Sound"));
    QAction* chosen = menu.exec(globalPos);
    if (chosen == remove) {
        emit removeSoundRequested(id);
        return;
    }
    if (chosen == mute) {
        report(m_doc->setSoundMuted(id, !muted));
        return;
    }
    if (chosen != start && chosen != end)
        return;
    const Animation& a = m_doc->animation();
    const auto clip = std::ranges::find_if(a.sounds, [id](const SoundClip& c) { return c.id == id; });
    if (clip == a.sounds.end())
        return;
    bool ok = false;
    if (chosen == start) {
        const double seconds = fixedDialog::getDouble(this, tr("Sound Start"), tr("Start the sound at (seconds):"),
                                                      clip->startSeconds(a.fps), 0.0, 24.0 * 3600.0, 2, &ok);
        if (ok)
            emit soundStartRequested(id, seconds);
        return;
    }
    const double latest = clip->startSeconds(a.fps) + clip->seconds - clip->trimStart;
    const double seconds =
        fixedDialog::getDouble(this, tr("Sound End"), tr("End the sound at (seconds):"), clip->endSeconds(a.fps), 0.0, latest, 2, &ok);
    if (ok)
        emit soundEndRequested(id, seconds);
}

}

namespace doodlebold {

template <typename T> void TimelinePanel::report(const T& result) {
    if (!result && result.error() != EditError::NoChange)
        emit refused(describe(result.error()));
}

void TimelinePanel::askTrackName(int track) {
    if (!m_doc || track < 0 || track >= m_doc->animation().trackCount())
        return;
    bool ok = false;
    const QString name = fixedDialog::getText(this, tr("Rename Track"), tr("Track name:"), QLineEdit::Normal,
                                              m_doc->animation().tracks[static_cast<std::size_t>(track)].name, &ok);
    if (ok)
        report(m_doc->renameTrack(track, name));
}

void TimelinePanel::askCompositeName(int id) {
    const CompositeHandle composite = m_doc ? m_doc->animation().composite(id) : nullptr;
    if (!composite)
        return;
    bool ok = false;
    const QString name = fixedDialog::getText(this, tr("Rename Composite"), tr("Composite name:"), QLineEdit::Normal, composite->name, &ok);
    if (ok)
        report(m_doc->renameComposite(id, name));
}

// A drawn track's opacity in its menu, as a layer's is in the layers panel: a drag is one undo step, a typed or stepped value one
// each. A locked track's is shown but can't be changed.
QWidgetAction* TimelinePanel::trackOpacityRow(QMenu* menu, int track) {
    const AnimationTrack& t = m_doc->animation().tracks[static_cast<std::size_t>(track)];
    auto* row = new QWidget(menu);
    auto* line = new QHBoxLayout(row);
    line->setContentsMargins(Theme::kPanelSectionGap, Theme::kPanelRowGap / 2, Theme::kPanelSectionGap, Theme::kPanelRowGap / 2);
    auto* bar = new ValueBar(row);
    bar->setObjectName(QStringLiteral("trackOpacityBar"));
    bar->setLabel(tr("Opacity"));
    bar->setRange(0, AnimationTrack::kFullOpacity);
    bar->setSuffix(QStringLiteral("%"));
    bar->setValue(t.opacity);
    bar->setEnabled(!t.locked);
    line->addWidget(bar);
    auto dragKey = std::make_shared<int>(0);  // while the bar is dragged
    connect(bar, &ValueBar::dragStarted, row, [dragKey] { *dragKey = nextOpacityKey(); });
    connect(bar, &ValueBar::dragFinished, row, [dragKey] { *dragKey = 0; });
    connect(bar, &ValueBar::valueChanged, row, [this, track, dragKey](double value) {
        if (m_doc)
            report(m_doc->setTrackOpacity(track, static_cast<int>(std::lround(value)), *dragKey));
    });
    auto* action = new QWidgetAction(menu);
    action->setDefaultWidget(row);
    return action;
}

void TimelinePanel::showTrackMenu(int track, const QPoint& globalPos) {
    if (!m_doc || track < 0 || track >= m_doc->animation().trackCount())
        return;
    const Animation& a = m_doc->animation();
    const AnimationTrack& t = a.tracks[static_cast<std::size_t>(track)];
    QMenu menu(this);
    menu.setObjectName(QStringLiteral("trackMenu"));
    QAction* rename = menu.addAction(tr("Rename …"));
    QAction* up = menu.addAction(tr("Move Up"));
    QAction* down = menu.addAction(tr("Move Down"));
    up->setEnabled(track + 1 < a.trackCount());
    down->setEnabled(track > 0);
    menu.addSeparator();
    // A sound track hidden is silent: its row's speaker says Mute.
    const bool sound = t.kind == TrackKind::Sound;
    QAction* hide =
        menu.addAction(sound ? (t.hidden ? tr("Unmute Track") : tr("Mute Track")) : (t.hidden ? tr("Show Track") : tr("Hide Track")));
    QAction* lock = menu.addAction(t.locked ? tr("Unlock Track") : tr("Lock Track"));
    QAction* fold = menu.addAction(a.view.collapsed.contains(t.id) ? tr("Expand Track") : tr("Collapse Track"));
    // The track's label colour, to sort tracks by (feedback: "similar to how after effects does it").
    QMenu* colours = menu.addMenu(tr("Label Colour"));
    colours->setObjectName(QStringLiteral("trackLabelMenu"));
    std::map<QAction*, int> labels;
    for (int label = 0; label <= AnimationTrack::kLabels; ++label) {
        QAction* c = colours->addAction(labelIcon(label), track_labels::name(label));
        c->setObjectName(QStringLiteral("trackLabel%1").arg(label));
        if (label == t.label)
            c->setText(c->text() + QStringLiteral("  ✓"));
        labels[c] = label;
    }
    if (t.isDrawn())
        menu.addAction(trackOpacityRow(&menu, track));
    menu.addSeparator();
    QAction* clear = menu.addAction(tr("Clear Track"));
    QAction* remove = menu.addAction(tr("Delete Track"));
    const auto framesTracks = std::count_if(a.tracks.begin(), a.tracks.end(), [](const AnimationTrack& o) { return o.isDrawn(); });
    remove->setEnabled(!(t.isDrawn() && framesTracks < 2) && !t.locked);
    if (clear)
        clear->setEnabled(!t.locked);
    // Kept before the menu runs: playing on under it replaces the document's state, and `t` with it.
    const bool wasHidden = t.hidden, wasLocked = t.locked;
    QAction* chosen = menu.exec(globalPos);
    if (!chosen)
        return;
    if (chosen == rename)
        askTrackName(track);
    else if (chosen == up)
        report(m_doc->moveTrack(track, track + 1));
    else if (chosen == down)
        report(m_doc->moveTrack(track, track - 1));
    else if (chosen == hide)
        emit trackHiddenRequested(track, !wasHidden);
    else if (chosen == lock)
        emit trackLockedRequested(track, !wasLocked);
    else if (chosen == fold)
        toggleCollapsed(track);
    else if (const auto it = labels.find(chosen); it != labels.end())
        report(m_doc->setTrackLabel(track, it->second));
    else if (chosen == clear)
        emit clearTrackRequested(track);
    else if (chosen == remove)
        emit deleteTrackRequested(track);
}

}
