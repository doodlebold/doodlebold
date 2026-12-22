#include "ui/animation/FrameStrip.h"

#include "core/animation/AnimationOps.h"
#include "core/animation/AnimationVideo.h"
#include "core/animation/Composites.h"
#include "core/document/Document.h"
#include "core/util/CanvasIdle.h"
#include "ui/Components.h"
#include "ui/Theme.h"
#include "ui/animation/TimeRuler.h"
#include "ui/animation/CompositeInk.h"
#include "ui/animation/TrackLabels.h"
#include "ui/tools/SelectionOverlay.h"

#include <QApplication>
#include <QPlainTextEdit>
#include <QTextEdit>
#include <QLineEdit>
#include <QAbstractSpinBox>
#include <QContextMenuEvent>
#include <QDialog>
#include <QIcon>
#include <QDateTime>
#include <QKeyEvent>
#include <QMenuBar>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QToolTip>

#include <algorithm>
#include <cmath>
#include <numeric>

namespace doodlebold {

namespace {

using Theme::Token;

constexpr double kHiddenOpacity = 0.35;
// The frames' outlines, px: the current frame's, a selected frame's, and a frame its track shows at the playhead. The
// redesign asked for stronger selection borders: they were 2, 1 and 1, and a selected frame looked like any other.
constexpr Theme::Px kCurrentBorder{3};  // kept at 3's request above, a step past Theme::kBorderStrong (component metric)
constexpr Theme::Px kSelectedBorder = Theme::kBorderStrong;
constexpr Theme::Px kShownBorder = Theme::kBorder;
// The playhead's line across the lanes, px, and its band's alpha over the playhead's beat (0-255) with several tracks. With
// one track no line was drawn, and a more visible playhead was asked for; the band's 36 is as it was.
constexpr Theme::Px kPlayheadWidth = Theme::kBorderStrong;
constexpr int kPlayheadBandAlpha = 36;  // component metric, described above
// A sound lane's own ground, alpha over the timeline's (0-255), so the lane reads as one even where it has no clip.
constexpr int kSoundLaneAlpha = 60;  // component metric, described above
// A clip shorter than this, px (a folded lane's), shows only its body: no waveform, name or trim handles.
constexpr Theme::Px kClipDetailHeight{18};  // component metric, described above
// A folded lane's frames and clips, px: kFoldedInset from the lane's top and bottom (kClipInset's 3 would leave a hairline of
// kCollapsedLaneHeight), with corners of kFoldedRadius, a thin bar's.
constexpr Theme::Px kFoldedInset{1};  // component metric
constexpr Theme::Px kFoldedRadius = Theme::kRadiusXs;
// A labelled track's lane tint, alpha 0-255: enough to tell the colour, faint enough not to colour the drawings' white. By
// eye: 34 read as a coloured lane rather than a hint of one; 18 was faint beside a row that is its colour whole (feedback:
// "color the entire block"), so 26, to match it.
constexpr int kLabelTintAlpha = 26;  // component metric, described above
// The lanes' tint inside a composite, in its colour, alpha 0-255: the approved mock's. Stronger than a label's, as it tells the
// whole timeline apart, not one track.
constexpr int kOpenTintAlpha = 34;  // component metric, described above
// The dark ground of a hold's ×N chip on a thumbnail and its text: readable on any drawing, so not themed (data colours).
constexpr QRgb kChipGround = qRgba(30, 30, 34, 200);
constexpr QRgb kChipText = 0xffffffff;
// The faint line between a held frame's repeated pictures, over the drawing: black at this alpha (component metric).
constexpr int kHoldLineAlpha = 40;
// A clip's name chip over its waveform: black at these alphas, selected and not (component metrics).
constexpr int kClipChipAlpha = 90;  // component metric, described above
constexpr int kClipChipAlphaIdle = 60;  // component metric, described above

// The strip's drawn details, px at 100 % (component metrics), each read at the UI size.
// From this beat width cells are kGap apart; narrower ones are a pixel apart. At 34 a frame's own beat numbers fit.
constexpr Theme::Px kGapLeastBeat{24};        // component metric, described above
constexpr Theme::Px kPerFrameLeastBeat{34};   // component metric, described above
constexpr Theme::Px kLabelEvery{30};          // component metric: the least room between two beat numbers of narrow cells
constexpr Theme::Px kLeastCellWidth{2};       // component metric: a cell is never narrower
constexpr Theme::Px kLeastClipWidth{10};      // component metric: nor a clip, which ends kClipGap short of the next beat
constexpr Theme::Px kClipGap{2};              // component metric, described above
constexpr Theme::Px kLeastMediaHeight{22};    // component metric: a sound lane at the smallest lane scale
constexpr Theme::Px kDragStart{6};            // component metric: how far a pressed frame moves before it is dragged
constexpr Theme::Px kClickSlop{4};            // component metric: a release this near the press is a click
constexpr Theme::Px kHoldLineInset{4};        // component metric: a hold's line between pictures, short of the cell's ends
constexpr Theme::Px kBadgeLeastCell{30};      // component metric: a cell this wide shows its hold's ×N chip
constexpr Theme::Px kBadgeRight{12};          // component metric: the chip's right edge plus its padding from the cell's
constexpr Theme::Px kBadgeBottom{17};         // component metric: the chip's top from the cell's bottom
constexpr Theme::Px kBadgePad{8};             // component metric: the chip's padding round its text, across
constexpr Theme::Px kBadgeHeight{14};         // component metric: the chip's height
constexpr Theme::Px kBlockBadgeRight{11};     // component metric: a block's chip from the cell's right edge, clear of its grip
constexpr Theme::Px kBlockNameInset{5};       // component metric: a block's icon and name from the cell's ends
// The bar at a block's right edge that says it can be dragged, below its name strip (component metrics).
constexpr Theme::Px kGripWidth{3};            // component metric, described above
constexpr Theme::Px kGripRight{3};            // component metric: from the cell's right edge
constexpr Theme::Px kGripTop{3};              // component metric: from the name strip
constexpr Theme::Px kGripBottom{6};           // component metric: from the cell's bottom
// A block's repeats, dimmed: the timeline's ground over their pictures at this alpha (0-255), the mock's 30 %.
constexpr int kRepeatDimAlpha = 77;  // component metric, described above
constexpr Theme::Px kLoadingMost{18};         // component metric: the loading arc's largest side
constexpr Theme::Px kLoadingInset{4};         // component metric: its room inside the cell
constexpr Theme::Px kLoadingLeast{6};         // component metric: below this side it isn't drawn
constexpr Theme::Px kHeldEndHeight{6};        // component metric: the bar past a shorter track's last frame
constexpr Theme::Px kLabelTop{2};             // component metric: the beat numbers below the cells
constexpr Theme::PxF kLabelDot{2.5};          // component metric: a drawn frame's dot beside its number, radius
constexpr Theme::Px kWaveInset{3};            // component metric: a clip's waveform inside the clip, up and down
constexpr Theme::Px kTrimX{4};                // component metric: a trim handle's line from the clip's end
constexpr Theme::Px kTrimY{7};                // component metric: and from its top and bottom
constexpr Theme::Px kTrimLeastClip{30};       // component metric: a clip this wide shows its right trim handle
constexpr Theme::Px kNameInsetX{12};          // component metric: a clip's name chip from the clip's ends
constexpr Theme::Px kNameInsetY{4};           // component metric: and from its top
constexpr Theme::Px kChipPadX{8};             // component metric: the name chip's padding round its text, across
constexpr Theme::Px kChipPadY{2};             // component metric: and up and down
// The lane composites are dragged over: the accent at this alpha (0-255), the approved mock's lane colour.
constexpr int kDropLaneAlpha = 43;  // component metric, described above
constexpr Theme::Px kDropMarkReach{2};        // component metric: the drop mark past the cells, above and below
constexpr Theme::Px kRepaintReach{2};         // component metric: a new thumbnail's repaint past its cell (the outlines)

int nextMergeKey() {
    static int key = 0x4e1d0000;
    return ++key;
}

quint64 mix(quint64 h, quint64 v) {
    return (h ^ v) * 0x100000001b3ULL;
}

quint64 hashNode(quint64 h, const LayerNode& n) {
    const LayerProps& p = n.props;
    h = mix(h, p.id.value());
    h = mix(h, quint64(p.opacity) << 8 | quint64(p.visible) << 1 | quint64(p.clipping));
    h = mix(h, quint64(p.mode));
    for (const auto& [coord, tile] : n.pixels.tiles())
        h = mix(h, reinterpret_cast<quintptr>(tile.get()) ^ (quint64(quint32(coord.x)) << 32 | quint32(coord.y)));
    if (n.mask)
        h = mix(h, quint64(n.mask->tiles().size()) | quint64(p.maskEnabled) << 40);
    for (const LayerNode& c : n.children)
        h = hashNode(h, c);
    return h;
}

// Delete or Backspace alone: with Alt (Fill's Alt+Delete) or Ctrl it is another command's key, not the frames'.
bool isDelete(const QKeyEvent* e) {
    return (e->key() == Qt::Key_Delete || e->key() == Qt::Key_Backspace) && (e->modifiers() & ~Qt::KeypadModifier) == Qt::NoModifier;
}

bool isFrameClipboardKey(const QKeyEvent* e) {
    return e->matches(QKeySequence::Copy) || e->matches(QKeySequence::Cut) || e->matches(QKeySequence::Paste);
}

bool isPlay(const QKeyEvent* e) {
    return e->key() == Qt::Key_Space && e->modifiers() == Qt::NoModifier;
}

// Left or Right alone: a frame back or forward, as , and . (the timeline's own keys; Shift with them moves the selection's edge).
int frameStep(const QKeyEvent* e) {
    if ((e->modifiers() & ~Qt::KeypadModifier) != Qt::NoModifier)
        return 0;
    return e->key() == Qt::Key_Left ? -1 : e->key() == Qt::Key_Right ? 1 : 0;
}

bool isPress(QEvent::Type type) {
    return type == QEvent::MouseButtonPress || type == QEvent::MouseButtonDblClick || type == QEvent::TabletPress ||
           type == QEvent::TouchBegin;
}

// A menu or a dialog belongs to what opened it: a press there doesn't say what was used last. Nor does one on the menu bar, which
// opens a menu: Edit's Copy and the Frames menu act on the frames chosen.
bool inMenuOrDialog(const QWidget* w) {
    const QWidget* window = w->window();
    return window->windowType() == Qt::Popup || qobject_cast<const QDialog*>(window) != nullptr ||
           qobject_cast<const QMenuBar*>(w) != nullptr;
}

// The part of `image` that fills `target` keeping its proportions, cut from its middle.
QRectF coverSource(const QImage& image, const QRect& target) {
    const double scale = std::max(double(target.width()) / image.width(), double(target.height()) / image.height());
    const QSizeF size(target.width() / scale, target.height() / scale);
    return QRectF(QPointF((image.width() - size.width()) / 2, (image.height() - size.height()) / 2), size);
}

int frameIdOf(const Animation& a, int track, int frame) {
    if (track < 0 || track >= a.trackCount())
        return 0;
    const AnimationTrack& t = a.tracks[static_cast<std::size_t>(track)];
    return frame >= 0 && frame < t.frameCount() ? t.frames[static_cast<std::size_t>(frame)].id : 0;
}

bool isRelease(QEvent::Type type) {
    return type == QEvent::MouseButtonRelease || type == QEvent::TabletRelease || type == QEvent::TouchEnd;
}

// Where on the screen a press (isPress) is.
QPointF pressPoint(const QEvent* e) {
    const auto* pointer = static_cast<const QPointerEvent*>(e);
    return pointer->points().isEmpty() ? QPointF() : pointer->points().first().globalPosition();
}

// Shift with an arrow, nothing else held: the keys that move the selection's far edge (FrameStrip::extendSelection).
bool isExtendKey(const QKeyEvent* e) {
    const int key = e->key();
    const bool arrow = key == Qt::Key_Left || key == Qt::Key_Right || key == Qt::Key_Up || key == Qt::Key_Down;
    return arrow && (e->modifiers() & ~Qt::KeypadModifier) == Qt::ShiftModifier;
}

// A widget the user types into, whose arrows are its own.
bool takesArrows(const QWidget* w) {
    return qobject_cast<const QLineEdit*>(w) || qobject_cast<const QAbstractSpinBox*>(w) || qobject_cast<const QTextEdit*>(w) ||
           qobject_cast<const QPlainTextEdit*>(w);
}

bool trackHidden(const Animation& a, int track) {
    return track >= 0 && track < a.trackCount() && a.tracks[static_cast<std::size_t>(track)].hidden;
}

// Whether a cell this tall, px, has room for the pencil chip above the ×N chip's room (kBadgeBottom from its bottom), so the two
// never meet. A shorter cell leaves the pencil out, with a hold or without; the current frame's outline still marks it.
bool roomForPencil(int cellHeight) {
    return cellHeight > FrameStrip::kPencilInset + FrameStrip::kPencilChip + kBadgeBottom;
}

}

FrameStrip::FrameStrip(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("frameStrip"));
    setMouseTracking(true);
    setFocusPolicy(Qt::ClickFocus);
    m_thumbTimer.setSingleShot(true);
    m_thumbTimer.setInterval(0);
    connect(&m_thumbTimer, &QTimer::timeout, this, &FrameStrip::makeNextThumbnail);
    // Thumbnails wait for the canvas to be idle (canvas_idle); then a repaint finds the cells an edit left stale.
    connect(&canvas_idle::notifier(), &canvas_idle::Notifier::becameIdle, this, [this] {
        if (!m_doc)
            return;
        update();
        m_thumbTimer.start(0);
    });
    m_antsTimer.setInterval(kAntStepMs);
    connect(&m_antsTimer, &QTimer::timeout, this, &FrameStrip::moveAnts);
    // While pictures are read, the loading signs turn; it stops when nothing is left to read.
    m_spinTimer.setInterval(60);
    connect(&m_spinTimer, &QTimer::timeout, this, [this] {
        if (m_wanted.empty())
            m_spinTimer.stop();
        update();
    });
    connect(&m_compositeThumbs, &CompositeThumbnails::made, this, [this] {
        update();
        emit thumbnailsChanged();
    });
    placeFrames();
    qApp->installEventFilter(this);
}

bool FrameStrip::eventFilter(QObject* watched, QEvent* event) {
    if (isPress(event->type()) && watched->isWidgetType())
        noteUse(static_cast<QWidget*>(watched), pressPoint(event));
    else if (isRelease(event->type()))
        m_pressedWidget = nullptr;  // the press is over: a new one at the same place counts
    // Shift+arrows are the frames' while the timeline was used last, wherever the keyboard went (the canvas takes it on hover),
    // as Delete is; seen once, as the key comes to the widget with the keyboard.
    if (event->type() == QEvent::KeyPress && framesChosen() && isExtendKey(static_cast<QKeyEvent*>(event)) &&
        watched == QApplication::focusWidget() && !takesArrows(static_cast<QWidget*>(watched)) &&
        !inMenuOrDialog(static_cast<QWidget*>(watched))) {
        extendSelection(static_cast<QKeyEvent*>(event)->key());
        return true;
    }
    return QWidget::eventFilter(watched, event);
}

// Which was used last, the timeline or the rest of the window, follows every press: the mouse's, and the pen's and a finger's,
// which reach the canvas without a mouse press (with only the mouse's, a pen's stroke on the canvas left Delete with the
// timeline). A press anywhere in the timeline gives it the keyboard too, for Space and Delete,
// as its buttons don't take it. A press counts where it lands: one a widget doesn't take (a greyed one, a label) is handed on to
// its parents, out to the window, and those don't count again.
// Several frames selected end with a press anywhere else (the tools, the canvas, a bar): the frame the canvas shows is left, its
// outline solid (decided 2026-12-15).
void FrameStrip::noteUse(QWidget* w, QPointF at) {
    const bool handedOn = m_pressedWidget && at == m_pressedAt && w->isAncestorOf(m_pressedWidget);
    m_pressedWidget = w;
    m_pressedAt = at;
    QWidget* scope = m_scope ? m_scope.data() : this;
    const bool kept = framesChosen() && m_selected.size() > 1 &&
                      std::ranges::any_of(m_keepers, [w](const QPointer<QWidget>& k) { return k && (k == w || k->isAncestorOf(w)); });
    if (handedOn || !isVisible() || inMenuOrDialog(w) || kept)
        return;
    if (m_popup && (w == m_popup || m_popup->isAncestorOf(w))) {
        setSelectionActive(false);
        return;
    }
    const bool inTimeline = w == scope || scope->isAncestorOf(w);
    if (!inTimeline && m_selected.size() > 1)
        unpickFrames();
    setSelectionActive(inTimeline);
    // A part of the timeline that takes the keyboard itself (the track rows, for Del on their tracks) keeps it.
    const bool takesKeys = w != this && (w->focusPolicy() & Qt::ClickFocus);
    if (m_selectionActive && !takesKeys && QApplication::focusWidget() != this && !scope->isAncestorOf(QApplication::focusWidget()))
        setFocus(Qt::MouseFocusReason);
}

void FrameStrip::setSelectionActive(bool active) {
    m_selectionActive = active;
    noteFramesChosen();
}

void FrameStrip::noteFramesChosen() {
    if (framesChosen() == m_framesChosen)
        return;
    m_framesChosen = framesChosen();
    if (m_framesChosen)
        m_antsTimer.start();
    else
        m_antsTimer.stop();
    update();
    emit framesChosenChanged(m_framesChosen);
}

void FrameStrip::hideEvent(QHideEvent* event) {
    setSelectionActive(false);
    QWidget::hideEvent(event);
}

FrameStrip::~FrameStrip() {
    if (m_thumbWorker.joinable())
        m_thumbWorker.join();
}

void FrameStrip::setDocument(Document* doc) {
    if (m_doc == doc)
        return;
    if (m_doc)
        m_doc->disconnect(this);
    m_doc = doc;
    ++m_thumbGeneration;
    m_thumbs.clear();
    m_selected.clear();
    m_selectedSounds.clear();
    setSelectionActive(false);  // the timeline now shows another canvas
    m_wanted.clear();
    m_wantedSet.clear();
    m_compositeThumbs.setDocument(doc);
    if (doc) {
        connect(doc, &Document::animationChanged, this, [this] {
            placeFrames();
            pruneSelection();
            relayout();
        });
        connect(doc, &Document::shownBeatChanged, this, qOverload<>(&QWidget::update));  // a scrub showing previews
        connect(doc, &Document::currentFrameChanged, this, [this] {
            pruneSelection();
            const int id = m_doc->animation().frameId(m_doc->currentFrame());
            if (!m_selected.contains(id)) {
                selectFrames({m_doc->currentFrame()});
                m_framesPicked = false;
            }
            update();
        });
        // The current frame's thumbnail follows the painting, a moment after it, once the canvas is idle (makeNextThumbnail).
        connect(doc, &Document::imageChanged, this, [this] {
            if (!m_thumbTimer.isActive()) {
                m_thumbTimer.setInterval(kThumbDelayMs);
                m_thumbTimer.start();
            }
        });
    }
    placeFrames();
    pruneSelection();
    relayout();
}

void FrameStrip::setSoundPeaks(PeaksSource peaks) {
    m_peaks = std::move(peaks);
    update();
}

void FrameStrip::setLaneScale(int percent) {
    percent = std::clamp(percent, kMinLaneScale, 100);
    if (percent == m_laneScale)
        return;
    m_laneScale = percent;
    placeFrames();
    relayout();
}

int FrameStrip::cellHeight() const {
    return kCellHeight * m_laneScale / 100;
}

// The beat numbers under the frames, left out when the lanes are made small.
int FrameStrip::labelHeight() const {
    return m_laneScale >= 70 ? kLabelHeight : 0;
}

int FrameStrip::mediaHeight() const {
    return std::max<int>(kLeastMediaHeight, kSoundLaneHeight * m_laneScale / 100);
}

void FrameStrip::setBeatWidth(int px) {
    px = std::clamp<int>(px, kMinBeatWidth, kMaxBeatWidth);
    if (px == m_beatWidth)
        return;
    m_beatWidth = px;
    relayout();
}

int FrameStrip::fitBeatWidth(int width) const {
    const int beats = m_doc ? m_doc->animation().totalBeats() : 1;
    return std::clamp<int>((width - 2 * kMargin) / std::max(1, beats), kMinBeatWidth, kMaxBeatWidth);
}

std::vector<int> FrameStrip::selectedFrames() const {
    std::vector<int> out;
    if (!m_doc)
        return out;
    const Animation& a = m_doc->animation();
    for (int i = 0; i < a.frameCount(); ++i)
        if (m_selected.contains(a.frameId(i)))
            out.push_back(i);
    if (out.empty())
        out.push_back(m_doc->currentFrame());
    return out;
}

std::vector<FrameStrip::Cell> FrameStrip::selectedCells() const {
    std::vector<Cell> out;
    if (!m_doc)
        return out;
    const Animation& a = m_doc->animation();
    for (int t = 0; t < a.trackCount(); ++t)
        for (int i = 0; i < a.tracks[static_cast<std::size_t>(t)].frameCount(); ++i)
            if (m_selected.contains(frameIdOf(a, t, i)))
                out.push_back({t, i});
    if (out.empty())
        out.push_back({currentTrack(), m_doc->currentFrame()});
    return out;
}

// Shift+arrows then grow or shrink them from the first to the last (Ctrl+A: the whole track).
void FrameStrip::selectFrames(const std::vector<int>& frames) {
    m_framesPicked = true;
    m_selected.clear();
    if (m_doc)
        for (int f : frames)
            m_selected.insert(m_doc->animation().frameId(f));
    if (m_doc && !frames.empty() && !m_doc->animation().tracks.empty())
        setRange({currentTrack(), frames.front()}, {currentTrack(), frames.back()});
    update();
    emit selectionChanged();
}

void FrameStrip::selectAllFrames() {
    if (!m_doc)
        return;
    std::vector<int> all(static_cast<std::size_t>(m_doc->frameCount()));
    std::iota(all.begin(), all.end(), 0);
    selectFrames(all);
}

std::vector<int> FrameStrip::selectedSounds() const {
    std::vector<int> out;
    if (m_doc)
        for (const SoundClip& c : m_doc->animation().sounds)
            if (m_selectedSounds.contains(c.id))
                out.push_back(c.id);
    return out;
}

void FrameStrip::selectSounds(std::set<int> ids) {
    if (ids == m_selectedSounds)
        return;
    m_selectedSounds = std::move(ids);
    update();
    noteFramesChosen();
    emit soundSelectionChanged();
}

// Frames that are gone are let go; with none left, the current frame is selected. The current frame kept selected, not picked,
// follows the playhead (an undo puts the frames back with the playhead elsewhere among them).
void FrameStrip::pruneSelection() {
    if (!m_doc)
        return;
    const Animation& a = m_doc->animation();
    std::set<int> alive;
    for (const AnimationTrack& t : a.tracks)
        for (const AnimationFrame& f : t.frames)
            alive.insert(f.id);
    std::erase_if(m_selected, [&](int id) { return !alive.contains(id); });
    if (m_selected.empty() || !a.isAnimation() || !m_framesPicked) {
        m_selected = {a.frameId(a.currentFrame())};
        m_framesPicked = false;
    }
    std::set<int> sounds = m_selectedSounds;
    std::erase_if(sounds, [this](int id) { return !sound(id); });
    selectSounds(std::move(sounds));
    emit selectionChanged();
}

int FrameStrip::trackCount() const {
    return m_doc ? std::max(1, m_doc->animation().trackCount()) : 1;
}

int FrameStrip::currentTrack() const {
    return m_doc && !m_doc->animation().tracks.empty() ? m_doc->animation().currentTrack : 0;
}

void FrameStrip::placeFrames() {
    const int count = trackCount();
    m_starts.assign(static_cast<std::size_t>(count), std::vector<int>{0, 1});
    if (m_doc && !m_doc->animation().tracks.empty()) {
        const Animation& a = m_doc->animation();
        for (std::size_t t = 0; t < a.tracks.size(); ++t) {
            std::vector<int>& s = m_starts[t];
            s.assign(1, 0);
            s.reserve(a.tracks[t].frames.size() + 1);
            for (const AnimationFrame& f : a.tracks[t].frames)
                s.push_back(s.back() + f.hold);
        }
    }
    // The top track first, down to the bottom one.
    m_laneTops.assign(static_cast<std::size_t>(count), 0);
    int y = kMargin;
    for (int t = count - 1; t >= 0; --t) {
        m_laneTops[static_cast<std::size_t>(t)] = y;
        y += laneHeight(t) + kTrackGap;
    }
    emit layoutChanged();
}

bool FrameStrip::hasCells(int track) const {
    return kindOf(track) != TrackKind::Sound;
}

TrackKind FrameStrip::kindOf(int track) const {
    if (!m_doc || track < 0 || track >= m_doc->animation().trackCount())
        return TrackKind::Frames;
    return m_doc->animation().tracks[static_cast<std::size_t>(track)].kind;
}

int FrameStrip::laneHeight(int track) const {
    if (collapsed(track))
        return kCollapsedLaneHeight;
    return kindOf(track) == TrackKind::Frames ? cellHeight() + labelHeight() : mediaHeight();
}

void FrameStrip::setShowTime(bool asTime) {
    m_showTime = asTime;
    update();
}

bool FrameStrip::collapsed(int track) const {
    if (!m_doc || track < 0 || track >= m_doc->animation().trackCount())
        return false;
    return m_doc->animation().view.collapsed.contains(m_doc->animation().tracks[static_cast<std::size_t>(track)].id);
}

int FrameStrip::snapBeat(int beat, const std::set<int>& skipClips, int skipTrack) const {
    return snapTarget(beat, skipClips, skipTrack).value_or(beat);
}

// Moves and holds go by whole beats, so snapping changes them only where kSnapDistance is more than half a beat: zoomed out,
// where a beat is too narrow to hit. A trimmed end goes to the pixel, and snaps at any zoom.
std::optional<int> FrameStrip::snapTarget(double beat, const std::set<int>& skipClips, int skipTrack) const {
    if (!m_doc)
        return std::nullopt;
    const Animation& a = m_doc->animation();
    std::optional<int> best;
    double nearest = double(kSnapDistance) / m_beatWidth;  // in beats
    const auto consider = [&](int target) {
        if (const double d = std::abs(target - beat); d <= nearest) {
            nearest = d;
            best = target;
        }
    };
    for (int t = 0; t < static_cast<int>(m_starts.size()); ++t)
        if (hasCells(t) && t != skipTrack)
            for (int start : m_starts[static_cast<std::size_t>(t)])
                consider(start);
    for (const SoundClip& c : a.sounds) {
        if (skipClips.contains(c.id))
            continue;
        consider(c.startBeat);
        consider(static_cast<int>(std::lround(c.endSeconds(a.fps) * a.fps)));
    }
    consider(a.beat);
    return best;
}

QRect FrameStrip::slotRect(int track) const {
    return QRect(0, laneTop(track) - kTrackGap / 2, width(), laneHeight(track) + kTrackGap);
}

const std::vector<int>& FrameStrip::starts(int track) const {
    return m_starts[static_cast<std::size_t>(std::clamp(track, 0, static_cast<int>(m_starts.size()) - 1))];
}

std::pair<int, int> FrameStrip::framesBetween(int track, int x0, int x1) const {
    const std::vector<int>& s = starts(track);
    const int count = static_cast<int>(s.size()) - 1;
    const auto frameOf = [&](int x) {
        const int beat = static_cast<int>(std::floor(double(x - kMargin) / m_beatWidth));
        return static_cast<int>(std::ranges::upper_bound(s, beat) - s.begin()) - 1;
    };
    return {std::max(0, frameOf(x0)), std::min(count - 1, frameOf(x1))};
}

int FrameStrip::laneTop(int track) const {
    if (track < 0 || track >= static_cast<int>(m_laneTops.size()))
        return kMargin;
    return m_laneTops[static_cast<std::size_t>(track)];
}

int FrameStrip::trackAtY(int y) const {
    for (int t = 0; t < static_cast<int>(m_laneTops.size()); ++t) {
        const QRect slot = slotRect(t);
        if (y >= slot.top() && y <= slot.bottom())
            return t;
    }
    return -1;
}

QSize FrameStrip::sizeHint() const {
    int beats = 1;
    for (const std::vector<int>& s : m_starts)
        beats = std::max(beats, s.back());
    int right = xOfBeat(beats + 1);
    if (m_doc)
        for (const SoundClip& c : m_doc->animation().sounds)
            right = std::max(right, soundRect(c.id).right() + kMargin);
    const int bottom = m_laneTops.empty() ? kMargin : laneTop(0) + laneHeight(0);
    return {right + kMargin, bottom + kMargin};
}

QSize FrameStrip::minimumSizeHint() const {
    return {kMargin * 2 + m_beatWidth, kMargin * 2 + cellHeight()};
}

void FrameStrip::relayout() {
    resize(sizeHint().expandedTo(parentWidget() ? parentWidget()->size() : QSize()));
    updateGeometry();
    update();
    emit layoutChanged();
}

int FrameStrip::cellHeightOf(int track) const {
    if (collapsed(track))
        return kCollapsedLaneHeight;
    return cellHeight();
}

QRect FrameStrip::cellRect(int track, int frame) const {
    const std::vector<int>& s = starts(track);
    if (!m_doc || frame < 0 || frame + 1 >= static_cast<int>(s.size()))
        return {};
    const auto f = static_cast<std::size_t>(frame);
    const int gap = m_beatWidth >= kGapLeastBeat ? kGap : 1;
    const int width = (s[f + 1] - s[f]) * m_beatWidth - gap;
    return QRect(xOfBeat(s[f]), laneTop(track), std::max<int>(kLeastCellWidth, width), cellHeightOf(track));
}

QRect FrameStrip::cellRect(int frame) const {
    return cellRect(currentTrack(), frame);
}

QRect FrameStrip::labelRect(int track, int frame) const {
    const QRect cell = cellRect(track, frame);
    return QRect(cell.left(), cell.bottom() + 1, cell.width(), collapsed(track) ? 0 : labelHeight());
}

QRect FrameStrip::labelRect(int frame) const {
    return labelRect(currentTrack(), frame);
}

const SoundClip* FrameStrip::sound(int id) const {
    if (!m_doc)
        return nullptr;
    for (const SoundClip& c : m_doc->animation().sounds)
        if (c.id == id)
            return &c;
    return nullptr;
}

QRect FrameStrip::soundRect(int id) const {
    const SoundClip* c = sound(id);
    if (!c)
        return {};
    const Animation& a = m_doc->animation();
    const int track = a.indexOfTrack(c->track);
    const int w = std::max<int>(kLeastClipWidth, static_cast<int>(std::lround(c->playedSeconds() * a.fps * m_beatWidth)) - kClipGap);
    const int inset = collapsed(track) ? kFoldedInset : kClipInset;
    return QRect(xOfBeat(c->startBeat), laneTop(track) + inset, w, laneHeight(track) - 2 * inset);
}

FrameStrip::Cell FrameStrip::cellAt(const QPoint& pos) const {
    const int track = m_doc ? trackAtY(pos.y()) : -1;
    if (track < 0 || !hasCells(track))
        return {};
    const auto [first, last] = framesBetween(track, pos.x(), pos.x());
    if (first > last || !cellRect(track, first).adjusted(0, 0, kGap, 0).contains(pos))
        return {};
    return {track, first};
}

bool FrameStrip::onRightEdge(int track, int frame, const QPoint& pos) const {
    const QRect r = cellRect(track, frame);
    return frame >= 0 && pos.y() >= r.top() && pos.y() <= r.bottom() && std::abs(pos.x() - r.right()) <= kEdgeGrip;
}

bool FrameStrip::onRightEdge(int frame, const QPoint& pos) const {
    return onRightEdge(currentTrack(), frame, pos);
}

bool FrameStrip::isBlock(int track, int frame) const {
    if (!m_doc || track < 0 || track >= m_doc->animation().trackCount())
        return false;
    const AnimationTrack& t = m_doc->animation().tracks[static_cast<std::size_t>(track)];
    return frame >= 0 && frame < t.frameCount() && t.frames[static_cast<std::size_t>(frame)].isBlock();
}

int FrameStrip::soundAt(const QPoint& pos) const {
    if (!m_doc)
        return 0;
    for (const SoundClip& c : m_doc->animation().sounds)
        if (soundRect(c.id).contains(pos))
            return c.id;
    return 0;
}

FrameStrip::SoundPart FrameStrip::soundPartAt(int id, const QPoint& pos) const {
    const QRect r = soundRect(id);
    if (!r.contains(pos))
        return SoundPart::None;
    if (r.width() < 4 * kEdgeGrip || r.height() < kClipDetailHeight)
        return SoundPart::Body;
    if (pos.x() - r.left() < kEdgeGrip)
        return SoundPart::Start;
    if (r.right() - pos.x() < kEdgeGrip)
        return SoundPart::End;
    return SoundPart::Body;
}

int FrameStrip::dropIndex(int track, int x, const std::vector<int>& moving) const {
    if (!m_doc)
        return 0;
    // The frames that stay, up to the one whose middle is past x.
    const int count = static_cast<int>(starts(track).size()) - 1;
    const auto [first, last] = framesBetween(track, x, x);
    int upTo = first > last ? (x < kMargin ? 0 : count) : first;
    if (upTo < count && x >= cellRect(track, upTo).center().x())
        ++upTo;
    const auto movingBefore = std::ranges::lower_bound(moving, upTo) - moving.begin();
    return upTo - static_cast<int>(movingBefore);
}

bool FrameStrip::event(QEvent* event) {
    // Ctrl+A and Space belong to the timeline while it has the keyboard, not to the menus, and so does Delete while the
    // timeline was used last, and Copy, Cut and Paste while frames are chosen; after a press elsewhere they go to the window's
    // commands, as they do wherever the keyboard is.
    if (event->type() == QEvent::ShortcutOverride) {
        const auto* key = static_cast<QKeyEvent*>(event);
        if (key->matches(QKeySequence::SelectAll) || isPlay(key) || (isDelete(key) && m_selectionActive) ||
            (isFrameClipboardKey(key) && framesChosen())) {
            event->accept();
            return true;
        }
    }
    if (event->type() == QEvent::ToolTip) {
        const auto* help = static_cast<QHelpEvent*>(event);
        const Cell cell = cellAt(help->pos());
        if (isBlock(cell.track, cell.frame) && onRightEdge(cell.track, cell.frame, help->pos())) {
            QToolTip::showText(help->globalPos(), components::tipHtml(tr("Drag to repeat")), this);
            return true;
        }
    }
    if (event->type() == QEvent::Show) {
        refreshIcons();
        fitTitles();
    }
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    if (event->type() == QEvent::DevicePixelRatioChange) {  // another display scale, or the window moved to a screen of another
        refreshIcons();
        fitTitles();
    }
#endif
    return QWidget::event(event);
}

void FrameStrip::keyPressEvent(QKeyEvent* event) {
    if (event->matches(QKeySequence::SelectAll)) {
        setSelectionActive(true);
        selectAllFrames();
    } else if (isPlay(event)) {
        if (!event->isAutoRepeat())
            emit playRequested();
    } else if (const int step = frameStep(event)) {
        emit stepRequested(step);  // not the lanes' scroll, which the key would reach next
    } else if (!m_selectedSounds.empty() && isDelete(event) && m_selectionActive) {
        emit removeSoundsRequested(selectedSounds());
    } else if (isDelete(event) && m_selectionActive) {
        emit deleteFramesRequested();
    } else if (event->matches(QKeySequence::Copy) && framesChosen()) {
        emit copyFramesRequested();
    } else if (event->matches(QKeySequence::Cut) && framesChosen()) {
        emit cutFramesRequested();
    } else if (event->matches(QKeySequence::Paste) && framesChosen()) {
        emit pasteFramesRequested();
    } else {
        QWidget::keyPressEvent(event);
    }
}

void FrameStrip::mousePressEvent(QMouseEvent* event) {
    if (!m_doc || event->button() != Qt::LeftButton)
        return;
    setSelectionActive(true);
    const QPoint pos = event->position().toPoint();
    const Qt::KeyboardModifiers mods = event->modifiers();
    m_pressPos = m_dragPos = pos;
    m_mergeKey = nextMergeKey();
    m_dragFrames = false;
    m_dragGroup.clear();
    m_dragSound = 0;
    m_dragTrackShift = 0;
    if (const int id = soundAt(pos)) {
        pressSound(id, soundPartAt(id, pos), mods);
        return;
    }
    const Cell cell = cellAt(pos);
    m_dragCell = cell;
    if (cell.valid() && onRightEdge(cell.track, cell.frame, pos)) {
        selectSound(0);
        makeTrackCurrent(cell.track);
        m_drag = Drag::Hold;
    } else if (cell.valid()) {
        pressFrame(cell, mods);
    } else {
        // A box picks frames and clips on every track; with Ctrl, added to those selected.
        makeTrackCurrent(trackAtY(pos.y()));
        m_drag = Drag::Box;
        const bool add = mods & Qt::ControlModifier;
        m_boxBase = add && m_framesPicked ? m_selected : std::set<int>{};
        m_boxBaseSounds = add ? m_selectedSounds : std::set<int>{};
        if (!add)
            selectSound(0);
    }
}

// A plain press on a selected frame, while more than it is selected (frames of any track, clips), drags all of them: a click
// without a drag leaves it alone selected, on the release. Ctrl+click and Shift+click keep the clips selected.
void FrameStrip::pressFrame(Cell cell, Qt::KeyboardModifiers mods) {
    const int id = frameIdOf(m_doc->animation(), cell.track, cell.frame);
    const bool group = mods == Qt::NoModifier && m_framesPicked && m_selected.contains(id) && groupChosen();
    if (mods == Qt::NoModifier && !group)
        selectSound(0);
    clickFrame(cell, mods);
    m_drag = mods == Qt::NoModifier ? Drag::Pending : Drag::None;
    m_dragFrames = true;
    if (group)
        startClipGroup();
}

bool FrameStrip::groupChosen() const {
    return (m_framesPicked ? m_selected.size() : 0) + m_selectedSounds.size() > 1;
}

// The selected clips where the drag starts, to move them by as much as it goes.
void FrameStrip::startClipGroup() {
    m_dragGroup.clear();
    m_dragTrackShift = 0;
    for (const int chosen : selectedSounds())
        if (const SoundClip* o = sound(chosen))
            m_dragGroup.push_back({o->id, o->startBeat, o->track});
}

// The current frame stays selected, as it always is, but not picked: it doesn't go with the clips.
void FrameStrip::unpickFrames() {
    if (!m_doc)
        return;
    m_selected = {m_doc->animation().frameId(m_doc->currentFrame())};
    m_framesPicked = false;
    update();
    emit selectionChanged();
}

// Ctrl+click adds or removes a clip and Shift+click adds one, without dragging; the frames picked stay. A plain press on a
// selected clip, while more is selected, drags all of it (a click without a drag leaves it alone selected, on the release);
// on any other clip, or on a clip's end, it is that clip alone.
void FrameStrip::pressSound(int id, SoundPart part, Qt::KeyboardModifiers mods) {
    if (mods & (Qt::ControlModifier | Qt::ShiftModifier)) {
        std::set<int> ids = m_selectedSounds;
        if ((mods & Qt::ControlModifier) && ids.contains(id))
            ids.erase(id);
        else
            ids.insert(id);
        selectSounds(std::move(ids));
        m_drag = Drag::None;
        return;
    }
    const bool group = part == SoundPart::Body && m_selectedSounds.contains(id) && groupChosen();
    if (!group) {
        selectSound(id);
        unpickFrames();
    }
    const SoundClip* c = sound(id);
    m_dragSound = id;
    m_dragStartBeat = c->startBeat;
    m_dragTrimStart = c->trimStart;
    m_dragTrimEnd = c->trimEnd;
    startClipGroup();
    m_dragFrames = group && m_framesPicked;
    if (group)
        m_drag = Drag::Sounds;
    else
        m_drag = part == SoundPart::Start ? Drag::TrimStart : part == SoundPart::End ? Drag::TrimEnd : Drag::Sound;
}

// Another track becomes the current one without moving the playhead.
void FrameStrip::makeTrackCurrent(int track) {
    if (track < 0 || track == currentTrack() || !m_doc || m_doc->animation().tracks.empty() || !hasCells(track))
        return;
    const int frame = m_doc->animation().tracks[static_cast<std::size_t>(track)].frameAtBeat(m_doc->beat());
    if (const auto went = m_doc->goToCell(track, frame); !went && went.error() != EditError::NoChange)
        emit refused(describe(went.error()));
}

// A plain click on a frame selects it alone, unless it is selected already (a drag may follow); Ctrl+click adds or removes a
// frame of any track; Shift+click selects the frames from the last one clicked (rangeAnchor) up to it, along their track
// (another track's: it is added). The frame's track becomes the current one and the playhead goes to it.
void FrameStrip::clickFrame(Cell cell, Qt::KeyboardModifiers mods) {
    const Animation& a = m_doc->animation();
    const int id = frameIdOf(a, cell.track, cell.frame);
    const Cell anchor = mods & Qt::ShiftModifier ? rangeAnchor() : cell;
    if (!m_framesPicked && (mods & (Qt::ControlModifier | Qt::ShiftModifier)))
        m_selected.clear();  // the current frame was selected, not picked
    if (mods & Qt::ControlModifier) {
        if (m_selected.contains(id) && m_selected.size() > 1)
            m_selected.erase(id);
        else
            m_selected.insert(id);
    } else if (mods & Qt::ShiftModifier) {
        if (anchor.track != cell.track) {
            m_selected.insert(id);
        } else {
            m_selected.clear();
            for (int i = std::min(anchor.frame, cell.frame); i <= std::max(anchor.frame, cell.frame); ++i)
                m_selected.insert(frameIdOf(a, cell.track, i));
        }
    } else if (!m_selected.contains(id)) {
        m_selected = {id};
    }
    m_framesPicked = true;
    if (a.tracks.empty()) {
        update();
        emit selectionChanged();
        return;
    }
    const std::set<int> chosen = m_selected;
    if (const auto went = m_doc->goToCell(cell.track, cell.frame); !went && went.error() != EditError::NoChange)
        emit refused(describe(went.error()));
    m_selected = chosen;  // going to the frame may have pruned it to the frame alone
    m_framesPicked = true;
    setRange(anchor, cell);
    update();
    emit selectionChanged();
}

void FrameStrip::setRange(Cell anchor, Cell edge) {
    m_anchor = frameIdOf(m_doc->animation(), anchor.track, anchor.frame);
    setEdge(edge);
    m_rangeSelection = m_selected;
}

// Whether the anchor and edge are still for the selection as it is: nothing else has changed it since they were set.
bool FrameStrip::rangeHolds() const {
    return cellOfId(m_anchor) && trackOfId(m_edgeTrack) >= 0 && m_selected == m_rangeSelection;
}

// The anchor while it holds; else the frame the canvas shows.
FrameStrip::Cell FrameStrip::rangeAnchor() const {
    return rangeHolds() ? *cellOfId(m_anchor) : Cell{currentTrack(), m_doc->currentFrame()};
}

std::optional<FrameStrip::Cell> FrameStrip::cellOfId(int id) const {
    if (!m_doc)
        return std::nullopt;
    const Animation& a = m_doc->animation();
    for (int t = 0; t < a.trackCount(); ++t)
        if (const int i = a.tracks[static_cast<std::size_t>(t)].indexOfFrame(id); i >= 0 && hasCells(t))
            return Cell{t, i};
    return std::nullopt;
}

int FrameStrip::trackOfId(int id) const {
    if (!m_doc)
        return -1;
    const std::vector<AnimationTrack>& tracks = m_doc->animation().tracks;
    const auto it = std::ranges::find_if(tracks, [id](const AnimationTrack& t) { return t.id == id; });
    return it == tracks.end() ? -1 : static_cast<int>(it - tracks.begin());
}

// From the animation itself, not the frames' places: it runs as the current frame changes, which may come before the places are
// made again for new frames or tracks.
void FrameStrip::setEdge(Cell cell) {
    const Animation& a = m_doc->animation();
    if (cell.track < 0 || cell.track >= a.trackCount())
        return;
    const AnimationTrack& t = a.tracks[static_cast<std::size_t>(cell.track)];
    m_edgeTrack = t.id;
    m_edgeBeat = t.startBeat(cell.frame);
}

// The frames of the drawn tracks from the anchor's to the edge's whose beats reach into the beats from the anchor's frame to the
// edge's: a block, as a spreadsheet selects one. The edge reaches to the end of the frame at its beat, or one beat past a track's
// end, where it has none.
std::set<int> FrameStrip::block(Cell anchor, int edgeTrack, int edgeBeat) const {
    const Animation& anim = m_doc->animation();
    const AnimationTrack& edge = anim.tracks[static_cast<std::size_t>(edgeTrack)];
    const int edgeFrame = edge.frameAtBeat(edgeBeat);
    const bool edgeOnFrame = edge.showsAt(edgeBeat);
    const int edgeFirst = edgeOnFrame ? starts(edgeTrack)[static_cast<std::size_t>(edgeFrame)] : edgeBeat;
    const int edgeEnd = edgeOnFrame ? starts(edgeTrack)[static_cast<std::size_t>(edgeFrame) + 1] : edgeBeat + 1;
    const int first = std::min(starts(anchor.track)[static_cast<std::size_t>(anchor.frame)], edgeFirst);
    const int end = std::max(starts(anchor.track)[static_cast<std::size_t>(anchor.frame) + 1], edgeEnd);
    std::set<int> out;
    for (int t = std::min(anchor.track, edgeTrack); t <= std::max(anchor.track, edgeTrack); ++t) {
        if (t != anchor.track && t != edgeTrack && !anim.tracks[static_cast<std::size_t>(t)].isDrawn())
            continue;
        const std::vector<int>& s = starts(t);
        for (std::size_t i = 0; i + 1 < s.size(); ++i)
            if (s[i] < end && s[i + 1] > first)
                out.insert(frameIdOf(anim, t, static_cast<int>(i)));
    }
    return out;
}

// Shift+Left and Right move the far edge to the frame before or after it on its track (from past the track's end, Left goes to
// its last frame), Shift+Up and Down to the drawn track above or below, keeping its beat; the selection is the block from the
// anchor (the frame clicked last, without Shift) to it. It grows and shrinks as the edge goes; the playhead stays (decided
// 2026-12-15).
void FrameStrip::extendSelection(int key) {
    if (!m_doc || m_doc->animation().tracks.empty())
        return;
    const Animation& a = m_doc->animation();
    if (!rangeHolds()) {
        const Cell here = rangeAnchor();
        setRange(here, here);
    }
    const Cell anchor = rangeAnchor();
    int edgeTrack = trackOfId(m_edgeTrack);
    const AnimationTrack& t = a.tracks[static_cast<std::size_t>(edgeTrack)];
    if (key == Qt::Key_Left || key == Qt::Key_Right) {
        const int at = t.showsAt(m_edgeBeat) ? t.frameAtBeat(m_edgeBeat) : t.frameCount();
        if (const int to = at + (key == Qt::Key_Right ? 1 : -1); to >= 0 && to < t.frameCount())
            m_edgeBeat = starts(edgeTrack)[static_cast<std::size_t>(to)];
    } else {
        // The top track is drawn on top: Up goes to the next track of a higher index.
        const int step = key == Qt::Key_Up ? 1 : -1;
        for (int i = edgeTrack + step; i >= 0 && i < a.trackCount(); i += step)
            if (a.tracks[static_cast<std::size_t>(i)].isDrawn()) {
                edgeTrack = i;
                break;
            }
    }
    m_edgeTrack = a.tracks[static_cast<std::size_t>(edgeTrack)].id;
    m_selected = block(anchor, edgeTrack, m_edgeBeat);
    m_rangeSelection = m_selected;
    m_framesPicked = true;
    update();
    emit selectionChanged();
}

void FrameStrip::mouseMoveEvent(QMouseEvent* event) {
    const QPoint pos = event->position().toPoint();
    if (m_drag == Drag::None) {
        updateCursor(pos);
        return;
    }
    m_dragPos = pos;
    switch (m_drag) {
    case Drag::Pending:
        if ((pos - m_pressPos).manhattanLength() >= kDragStart)
            m_drag = Drag::Move;
        update();
        break;
    case Drag::Move:
        if (!m_dragGroup.empty())
            updateSounds(pos);  // the clips selected with the frames go along
        update();
        break;
    case Drag::Box: updateBox(pos); break;
    case Drag::Hold: updateHold(pos); break;
    case Drag::Sound: updateSound(pos); break;
    case Drag::Sounds:
        updateSounds(pos);
        update();
        break;
    case Drag::TrimStart:
    case Drag::TrimEnd: updateTrim(pos); break;
    case Drag::None: break;
    }
}

void FrameStrip::updateCursor(const QPoint& pos) {
    if (!m_doc)
        return;
    if (const int id = soundAt(pos)) {
        const SoundPart part = soundPartAt(id, pos);
        setCursor(part == SoundPart::Body ? Qt::OpenHandCursor : Qt::SizeHorCursor);
        return;
    }
    const Cell cell = cellAt(pos);
    setCursor(cell.valid() && onRightEdge(cell.track, cell.frame, pos) ? Qt::SizeHorCursor : Qt::ArrowCursor);
}

void FrameStrip::mouseReleaseEvent(QMouseEvent* event) {
    const QPoint pos = event->position().toPoint();
    const Drag drag = std::exchange(m_drag, Drag::None);
    if (drag == Drag::Pending && m_doc && m_dragCell.valid()) {
        // A plain click on a frame that was one of several selected leaves only that one selected.
        m_selected = {frameIdOf(m_doc->animation(), m_dragCell.track, m_dragCell.frame)};
        if (m_doc->animation().tracks.empty())
            m_selected = {0};
        m_rangeSelection = m_selected;  // the anchor and edge are on it (clickFrame)
        selectSound(0);
        emit selectionChanged();
    } else if (drag == Drag::Move) {
        finishMove(pos, true);
    } else if (drag == Drag::Sounds && (pos - m_pressPos).manhattanLength() < kClickSlop) {
        selectSound(m_dragSound);  // a click on one of several selected clips leaves it alone selected
        unpickFrames();
    } else if (drag == Drag::Sounds && m_dragFrames) {
        finishMove(pos, false);  // a grabbed clip leads: the frames stay on their tracks
    } else if (drag == Drag::Box && (pos - m_pressPos).manhattanLength() < kClickSlop) {
        // A click on a beat number is a click on its frame.
        const int track = trackAtY(pos.y());
        const auto [first, last] = track >= 0 ? framesBetween(track, pos.x(), pos.x()) : std::pair{0, -1};
        if (first <= last && labelRect(track, first).adjusted(0, 0, kGap, 0).contains(pos))
            clickFrame({track, first}, event->modifiers());
    }
    updateCursor(pos);
    update();
}

// The first press of the two went to the block; the second opens its composite, where the playhead is in it.
void FrameStrip::mouseDoubleClickEvent(QMouseEvent* event) {
    const QPoint pos = event->position().toPoint();
    const Cell cell = m_doc && event->button() == Qt::LeftButton && !soundAt(pos) ? cellAt(pos) : Cell{};
    if (!isBlock(cell.track, cell.frame) || onRightEdge(cell.track, cell.frame, pos)) {
        mousePressEvent(event);  // two quick clicks elsewhere are two clicks
        return;
    }
    const Animation& a = m_doc->animation();
    const AnimationTrack& t = a.tracks[static_cast<std::size_t>(cell.track)];
    const bool here = t.showsAt(a.beat) && t.frameAtBeat(a.beat) == cell.frame;
    emit openCompositeRequested(t.frames[static_cast<std::size_t>(cell.frame)].composite,
                                here ? animation_ops::compositeBeat(a, t, a.beat) : 0);
}

void FrameStrip::contextMenuEvent(QContextMenuEvent* event) {
    if (!m_doc)
        return;
    setSelectionActive(true);
    if (const int id = soundAt(event->pos())) {
        if (!m_selectedSounds.contains(id))
            selectSound(id);
        emit soundMenuRequested(id, event->globalPos());
        return;
    }
    const Cell cell = cellAt(event->pos());
    if (!cell.valid())
        return;
    if (cell.track != currentTrack() || !m_selected.contains(frameIdOf(m_doc->animation(), cell.track, cell.frame)))
        clickFrame(cell, Qt::NoModifier);
    emit frameMenuRequested(cell.frame, event->globalPos());
}

// Each track's selected frames go as far along it as the pointer went: from where it was pressed, kept within that track's
// selected frames (on the frame pressed, that is where the pointer is).
std::vector<animation_ops::FrameMove> FrameStrip::frameMoves(int dx) const {
    std::map<int, std::vector<int>> byTrack;
    for (const Cell& c : selectedCells())
        byTrack[c.track].push_back(c.frame);
    std::vector<animation_ops::FrameMove> out;
    for (const auto& [track, frames] : byTrack) {
        const int x = std::clamp(m_pressPos.x(), cellRect(track, frames.front()).left(), cellRect(track, frames.back()).right()) + dx;
        out.push_back({track, frames, dropIndex(track, x, frames)});
    }
    return out;
}

// The drawn track a drag of frames is over when it isn't the grabbed frame's own: the frames go onto it. -1: none.
int FrameStrip::dropTrack(const QPoint& pos) const {
    const int over = trackAtY(pos.y());
    const bool drawn = over >= 0 && kindOf(over) == TrackKind::Frames && kindOf(m_dragCell.track) == TrackKind::Frames;
    return drawn && over != m_dragCell.track ? over : -1;
}

// Where the frames dragged onto dropTrack() go: among its frames that stay, where the pointer is.
animation_ops::FrameMove FrameStrip::trackDrop(const QPoint& pos) const {
    animation_ops::FrameMove drop{dropTrack(pos), {}, 0};
    for (const Cell& c : selectedCells())
        if (c.track == drop.track)
            drop.frames.push_back(c.frame);
    drop.to = dropIndex(drop.track, pos.x(), drop.frames);
    return drop;
}

// One undo step with the clips the drag moved (the same merge key).
void FrameStrip::finishMove(const QPoint& pos, bool acrossTracks) {
    std::map<int, std::vector<int>> byTrack;
    for (const Cell& c : selectedCells())
        byTrack[c.track].push_back(c.frame);
    std::vector<animation_ops::FrameMove> from;
    for (auto& [track, frames] : byTrack)
        from.push_back({track, std::move(frames), 0});
    const animation_ops::FrameMove drop = trackDrop(pos);
    const auto moved = acrossTracks && drop.track >= 0 ? m_doc->moveFramesToTrack(from, drop.track, drop.to, m_mergeKey)
                                                       : m_doc->moveFrameGroups(frameMoves(pos.x() - m_pressPos.x()), m_mergeKey);
    if (!moved && moved.error() != EditError::NoChange)
        emit refused(describe(moved.error()));
}

void FrameStrip::updateHold(const QPoint& pos) {
    const QRect r = cellRect(m_dragCell.track, m_dragCell.frame);
    const int start = starts(m_dragCell.track)[static_cast<std::size_t>(m_dragCell.frame)];
    const int held = std::max(1, static_cast<int>(std::lround(double(pos.x() - r.left() + kGap) / m_beatWidth)));
    const int hold = std::max(1, snapBeat(start + held, {}, m_dragCell.track) - start);
    if (m_dragCell.track == currentTrack() && hold != m_doc->animation().holdOf(m_dragCell.frame))
        (void)m_doc->setFrameHold(m_dragCell.frame, hold, m_mergeKey);
}

// Over another sound track the clip goes onto it; over any other track it stays on its own.
void FrameStrip::updateSound(const QPoint& pos) {
    setCursor(Qt::ClosedHandCursor);
    const Animation& a = m_doc->animation();
    const SoundClip* c = sound(m_dragSound);
    if (!c)
        return;
    const int over = trackAtY(pos.y());
    const int track = over >= 0 && kindOf(over) == TrackKind::Sound ? a.tracks[static_cast<std::size_t>(over)].id : c->track;
    const int dragged = m_dragStartBeat + static_cast<int>(std::lround(double(pos.x() - m_pressPos.x()) / m_beatWidth));
    const int beat = std::max(0, snapClipStart(*c, dragged, {c->id}));
    (void)m_doc->moveSound(m_dragSound, beat, track, m_mergeKey);
}

// A clip moved to start at `start` snaps by its start, or else by its end, whichever has a target nearer. The `moving` clips'
// edges (its own, and the others dragged with it) are no targets.
int FrameStrip::snapClipStart(const SoundClip& clip, int start, const std::set<int>& moving) const {
    const double fps = m_doc->animation().fps;
    const double length = clip.playedSeconds() * fps;  // beats
    const std::optional<int> byStart = snapTarget(start, moving);
    const std::optional<int> byEnd = snapTarget(start + length, moving);
    if (byStart && (!byEnd || std::abs(*byStart - start) <= std::abs(*byEnd - (start + length))))
        return *byStart;
    if (byEnd)
        return static_cast<int>(std::lround(*byEnd - length));
    return start;
}

std::vector<int> FrameStrip::soundTrackIds() const {
    std::vector<int> out;
    if (m_doc)
        for (const AnimationTrack& t : m_doc->animation().tracks)
            if (t.kind == TrackKind::Sound)
                out.push_back(t.id);
    return out;
}

// How many sound tracks up (+) or down the dragged clips go: as many as the pointer is from the grabbed clip's track, so long
// as all of them stay on sound tracks. Over another kind of track it is what it last was.
int FrameStrip::groupTrackShift(const QPoint& pos, const std::vector<int>& ids) {
    const auto row = [&](int id) { return static_cast<int>(std::ranges::find(ids, id) - ids.begin()); };
    const int over = trackAtY(pos.y());
    const auto grabbed = std::ranges::find_if(m_dragGroup, [&](const auto& p) { return p.id == m_dragSound; });
    if (over >= 0 && kindOf(over) == TrackKind::Sound && grabbed != m_dragGroup.end())
        m_dragTrackShift = row(m_doc->animation().tracks[static_cast<std::size_t>(over)].id) - row(grabbed->track);
    int lowest = static_cast<int>(ids.size()), highest = -1;
    for (const animation_ops::SoundPlace& p : m_dragGroup) {
        lowest = std::min(lowest, row(p.track));
        highest = std::max(highest, row(p.track));
    }
    return std::clamp(m_dragTrackShift, -lowest, static_cast<int>(ids.size()) - 1 - highest);
}

// Several clips move together, by the same beats and sound tracks from where the drag started, none before the first beat.
// Where any of them would overlap another clip they stay where they last fitted.
void FrameStrip::updateSounds(const QPoint& pos) {
    setCursor(Qt::ClosedHandCursor);
    const std::vector<int> ids = soundTrackIds();
    const int shift = groupTrackShift(pos, ids);
    int beats = static_cast<int>(std::lround(double(pos.x() - m_pressPos.x()) / m_beatWidth));
    // The clip held by the pointer snaps; the others go along by as much.
    const auto grabbed = std::ranges::find_if(m_dragGroup, [&](const auto& p) { return p.id == m_dragSound; });
    std::set<int> moving;
    for (const animation_ops::SoundPlace& p : m_dragGroup)
        moving.insert(p.id);
    if (const SoundClip* c = sound(m_dragSound); c && grabbed != m_dragGroup.end())
        beats = snapClipStart(*c, grabbed->startBeat + beats, moving) - grabbed->startBeat;
    for (const animation_ops::SoundPlace& p : m_dragGroup)
        beats = std::max(beats, -p.startBeat);
    std::vector<animation_ops::SoundPlace> places = m_dragGroup;
    for (animation_ops::SoundPlace& p : places) {
        p.startBeat += beats;
        p.track = ids[static_cast<std::size_t>(std::ranges::find(ids, p.track) - ids.begin() + shift)];
    }
    (void)m_doc->placeSounds(places, m_mergeKey);
}

// Dragging the start trims whole beats off (or back on), so the sound stays where it was under the frames; dragging the end
// trims to the pixel.
void FrameStrip::updateTrim(const QPoint& pos) {
    const SoundClip* c = sound(m_dragSound);
    if (!c)
        return;
    const double fps = m_doc->animation().fps;
    const int dx = pos.x() - m_pressPos.x();
    if (m_drag == Drag::TrimStart) {
        const int backToFileStart = -static_cast<int>(std::floor(m_dragTrimStart * fps + 1e-6));
        const int dragged = snapBeat(m_dragStartBeat + static_cast<int>(std::lround(double(dx) / m_beatWidth)), {c->id}) - m_dragStartBeat;
        const int beats = std::max({dragged, backToFileStart, -m_dragStartBeat});
        const double trim = std::max(0.0, m_dragTrimStart + beats / fps);
        (void)m_doc->trimSound(m_dragSound, m_dragStartBeat + beats, trim, c->trimEnd, m_mergeKey);
    } else {
        // The end goes to the pixel, or onto a beat it snaps to.
        const double untrimmedEnd = c->startBeat / fps + c->seconds - c->trimStart;  // seconds, with nothing cut off the end
        double end = untrimmedEnd - m_dragTrimEnd + double(dx) / m_beatWidth / fps;
        if (const std::optional<int> snapped = snapTarget(end * fps, {c->id}))
            end = *snapped / fps;
        const double trim = std::clamp(untrimmedEnd - end, 0.0, c->seconds);
        (void)m_doc->trimSound(m_dragSound, c->startBeat, c->trimStart, trim, m_mergeKey);
    }
}

// The box picks every frame and clip it touches, on every track.
void FrameStrip::updateBox(const QPoint& pos) {
    const QRect box = QRect(m_pressPos, pos).normalized();
    const Animation& a = m_doc->animation();
    std::set<int> clips = m_boxBaseSounds;
    for (const SoundClip& c : a.sounds)
        if (soundRect(c.id).intersects(box))
            clips.insert(c.id);
    selectSounds(std::move(clips));
    std::set<int> picked = m_boxBase;
    const std::vector<Cell> boxed = cellsIn(box);
    for (const Cell& c : boxed)
        picked.insert(frameIdOf(a, c.track, c.frame));
    if (a.tracks.empty() && !picked.empty())
        picked = {0};
    m_framesPicked = !picked.empty();
    if (picked.empty())
        picked = {a.frameId(m_doc->currentFrame())};
    if (picked != m_selected) {
        m_selected = std::move(picked);
        emit selectionChanged();
    }
    // Shift+arrows then go on from the box: from the frame nearest where it started to the one nearest the pointer.
    const auto nearest = [&](const QPoint& to) {
        return *std::ranges::min_element(boxed, {},
                                         [&](const Cell& c) { return (cellRect(c.track, c.frame).center() - to).manhattanLength(); });
    };
    if (!boxed.empty() && !a.tracks.empty())
        setRange(nearest(m_pressPos), nearest(pos));
    update();
}

std::vector<FrameStrip::Cell> FrameStrip::cellsIn(const QRect& box) const {
    std::vector<Cell> out;
    for (int t = 0; t < trackCount(); ++t) {
        const QRect lane(0, cellRect(t, 0).top(), width(), cellHeightOf(t));
        if (!hasCells(t) || !box.intersects(lane))
            continue;
        const auto [first, last] = framesBetween(t, box.left(), box.right());
        for (int i = first; i <= last; ++i)
            if (cellRect(t, i).intersects(box))
                out.push_back({t, i});
    }
    return out;
}

void FrameStrip::paintEvent(QPaintEvent* event) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QRect exposed = event->rect();
    p.fillRect(exposed, Theme::color(Token::Base));
    if (!m_doc)
        return;
    for (int t = 0; t < trackCount(); ++t) {
        switch (kindOf(t)) {
        case TrackKind::Frames: paintLane(p, t, exposed); break;
        case TrackKind::Sound: paintSoundLane(p, t, exposed); break;
        }
    }
    paintPlayhead(p);
    if (m_drag == Drag::Move || (m_drag == Drag::Sounds && m_dragFrames))
        paintDropMark(p);
    if (m_compositeDrop)
        paintCompositeDrop(p);
    if (m_drag == Drag::Box) {
        const QRect box = QRect(m_pressPos, m_dragPos).normalized();
        QColor fill = Theme::color(Token::Accent);
        fill.setAlpha(60);
        const double half = Theme::kBorder / 2.0;  // the edge is crisp with its middle half its width inside
        p.setPen(QPen(Theme::color(Token::Accent), Theme::kBorder));
        p.setBrush(fill);
        p.drawRect(QRectF(box).adjusted(half, half, -half, -half));
    }
    if (!m_wanted.empty() && !m_thumbTimer.isActive()) {
        m_thumbTimer.setInterval(0);
        m_thumbTimer.start();
    }
    if (!m_wanted.empty() && !m_spinTimer.isActive())
        m_spinTimer.start();
}

// A labelled track's lane, faintly in its colour, so its frames and clips read as its (as asked); inside a composite the others
// are in the composite's.
void FrameStrip::paintLabelTint(QPainter& p, int track) {
    if (!m_doc || track >= m_doc->animation().trackCount())
        return;
    const Animation& a = m_doc->animation();
    QColor tint = track_labels::colour(a.tracks[static_cast<std::size_t>(track)].label);
    if (tint.isValid())
        tint.setAlpha(kLabelTintAlpha);
    else if (tint = track_labels::ofOpenComposite(a); tint.isValid())
        tint.setAlpha(kOpenTintAlpha);
    else
        return;
    p.fillRect(slotRect(track), tint);
}

void FrameStrip::paintLane(QPainter& p, int track, const QRect& exposed) {
    const QRect lane(0, laneTop(track), width(), laneHeight(track));
    if (!lane.intersects(exposed))
        return;
    paintLabelTint(p, track);
    p.save();
    if (trackCount() > 1 && track == currentTrack()) {
        QColor tint = Theme::color(Token::Hover);
        tint.setAlpha(110);
        p.fillRect(lane.adjusted(0, -kTrackGap / 2, 0, kTrackGap / 2), tint);
    }
    if (trackHidden(m_doc->animation(), track))
        p.setOpacity(kHiddenOpacity);
    const auto [first, last] = framesBetween(track, exposed.left() - kGap, exposed.right() + kGap);
    const bool folded = collapsed(track);
    const AnimationTrack* t = m_doc->animation().tracks.empty() ? nullptr : &m_doc->animation().tracks[static_cast<std::size_t>(track)];
    for (int i = first; i <= last; ++i) {
        if (folded)
            paintCollapsedCell(p, cellRect(track, i),
                               track == currentTrack() && t && t->showsAt(m_doc->beat()) && t->frameAtBeat(m_doc->beat()) == i,
                               m_selected.contains(frameIdOf(m_doc->animation(), track, i)));
        else
            paintCell(p, track, i, exposed);
    }
    paintHeldEnd(p, track);
    if (kindOf(track) == TrackKind::Frames && !folded)
        paintLabels(p, track, exposed);
    p.restore();
}

void FrameStrip::paintCell(QPainter& p, int track, int frame, const QRect& exposed) {
    const QRect r = cellRect(track, frame);
    const Animation& a = m_doc->animation();
    const bool isCurrentTrack = track == currentTrack();
    const AnimationTrack* t = a.tracks.empty() ? nullptr : &a.tracks[static_cast<std::size_t>(track)];
    const bool shown = t ? t->showsAt(a.beat) && t->frameAtBeat(a.beat) == frame : true;  // its track shows it at the playhead
    const bool current = isCurrentTrack && shown;
    const bool selected = m_selected.contains(t ? frameIdOf(a, track, frame) : 0);
    const AnimationFrame* block = isBlock(track, frame) ? &t->frames[static_cast<std::size_t>(frame)] : nullptr;
    const double edge = cellEdge();
    QPainterPath shape;
    shape.addRoundedRect(QRectF(r).adjusted(edge, edge, -edge, -edge), Theme::kRadiusXs, Theme::kRadiusXs);
    const std::vector<int>& s = starts(track);
    const int hold = s[static_cast<std::size_t>(frame) + 1] - s[static_cast<std::size_t>(frame)];
    p.save();
    p.setClipPath(shape);
    p.fillRect(r, Theme::color(Token::Window));
    if (block)
        paintBlock(p, r, *block, exposed);
    const bool loading = !block && !paintPictures(p, r, track, frame, hold);
    if (selected && a.isAnimation() && (m_selected.size() > 1 || (m_framesPicked && !m_selectedSounds.empty()))) {
        QColor tint = Theme::color(Token::Accent);
        tint.setAlpha(110);
        p.fillRect(r, tint);
    }
    p.restore();
    if (loading)
        paintLoading(p, r);
    const QString badge = t ? badgeOf(t->frames[static_cast<std::size_t>(frame)], hold) : QString();
    if (!badge.isEmpty() && r.width() >= kBadgeLeastCell)
        paintBadge(p, r, badge, block ? kBlockBadgeRight : kBadgeRight - kBadgePad);
    if (current && !block && r.width() >= kBadgeLeastCell && roomForPencil(r.height()))
        paintPencilChip(p, r);
    if (current || selected || (shown && trackCount() > 1)) {
        p.setBrush(Qt::NoBrush);
        const QColor ink = Theme::color(current ? Token::AccentHover : selected ? Token::Accent : Token::BorderStrong);
        const double border = current ? kCurrentBorder : selected ? kSelectedBorder : kShownBorder;
        p.setPen(selected && m_framesChosen ? antPen(ink, border) : QPen(ink, border));
        const double in = border / 2;
        p.drawRoundedRect(QRectF(r).adjusted(in, in, -in, -in), Theme::kRadiusXs, Theme::kRadiusXs);
    }
}

// A frame's picture, again for each beat it is held. False if it isn't made yet.
bool FrameStrip::paintPictures(QPainter& p, const QRect& r, int track, int frame, int hold) {
    const QImage thumb = thumbnail(track, frame);
    const double half = Theme::kBorder / 2.0;  // the hold lines are crisp with their middle half their width in
    const int slot = r.width() / hold;
    for (int b = 0; b < hold && !thumb.isNull(); ++b) {
        const QRect cell(r.left() + b * slot, r.top(), b == hold - 1 ? r.right() - (r.left() + b * slot) + 1 : slot, r.height());
        p.drawImage(QRectF(cell), thumb, coverSource(thumb, cell));
        if (b > 0) {
            p.setPen(QPen(QColor(0, 0, 0, kHoldLineAlpha), Theme::kBorder));
            p.drawLine(QPointF(cell.left() + half, cell.top() + kHoldLineInset),
                       QPointF(cell.left() + half, cell.bottom() - kHoldLineInset));
        }
    }
    return !thumb.isNull();
}

// A block: its composite's name on its colour, and under it the picture of each beat, those of the repeats dimmed with a dashed line
// where each repeat starts. Only the beats exposed are painted: a block can be thousands long.
void FrameStrip::paintBlock(QPainter& p, const QRect& r, const AnimationFrame& frame, const QRect& exposed) {
    const CompositeHandle composite = m_doc->animation().composite(frame.composite);
    if (!composite)
        return;
    const QRect pictures = r.adjusted(0, kBlockStrip, 0, 0);
    const int loop = composite->beats();
    const int first = std::max(0, (exposed.left() - r.left()) / m_beatWidth);
    const int last = std::min(frame.hold - 1, (exposed.right() - r.left()) / m_beatWidth);
    for (int b = first; b <= last; ++b) {
        const QRect cell(r.left() + b * m_beatWidth, pictures.top(), m_beatWidth, pictures.height());
        if (const QImage picture = m_compositeThumbs.picture(composite->id, b % loop); !picture.isNull())
            p.drawImage(QRectF(cell), picture, coverSource(picture, cell));
    }
    if (last >= loop) {
        QColor dim = Theme::color(Token::Window);
        dim.setAlpha(kRepeatDimAlpha);
        p.fillRect(pictures.adjusted(loop * m_beatWidth, 0, 0, 0), dim);
        const double in = Theme::kBorderStrong / 2.0;  // the line's middle, half its width past the repeat's start
        p.setPen(QPen(Theme::color(Token::Fill), Theme::kBorderStrong, Qt::DashLine, Qt::FlatCap));
        for (int b = std::max(1, first / loop) * loop; b <= last; b += loop)
            p.drawLine(QPointF(r.left() + b * m_beatWidth + in, pictures.top()), QPointF(r.left() + b * m_beatWidth + in, r.bottom() + 1));
    }
    paintBlockName(p, QRect(r.left(), r.top(), r.width(), kBlockStrip), *composite);
    p.setPen(Qt::NoPen);
    p.setBrush(Theme::color(Token::Accent));
    const QRectF grip(r.right() + 1 - kGripRight - kGripWidth, pictures.top() + kGripTop, kGripWidth,
                      pictures.height() - kGripTop - kGripBottom);
    if (r.width() >= kBadgeLeastCell && grip.height() > 0)
        p.drawRoundedRect(grip, kGripWidth / 2.0, kGripWidth / 2.0);
}

void FrameStrip::paintBlockName(QPainter& p, const QRect& strip, const Composite& composite) {
    const QColor colour = track_labels::colour(composite);
    const QColor& ink = inkOn(colour);
    p.fillRect(strip, colour);
    QRect name = strip.adjusted(kBlockNameInset, 0, -kBlockNameInset, 0);
    const QPixmap& mark = ink == composite_ink::dark() ? m_compositeDark : m_compositeWhite;
    const QSize icon = mark.deviceIndependentSize().toSize();
    if (name.width() < icon.width())
        return;
    p.drawPixmap(QPoint(name.left(), strip.top() + (strip.height() - icon.height()) / 2), mark);
    name.setLeft(name.left() + icon.width() + Theme::kSpace1);
    p.save();
    p.setClipRect(strip, Qt::IntersectClip);  // a letter higher still, of another script, stays off the cells around
    p.setFont(m_titles.font);
    p.setPen(ink);
    p.drawText(QPointF(name.left(), strip.top() + m_titles.baseline),
               QFontMetrics(m_titles.font).elidedText(composite.name, Qt::ElideRight, name.width()));
    p.restore();
}

// What the chip at a cell's end says: the beats a frame is held, or how often a block plays its composite ("×2.5"). Hold Always: the
// cell reaches the timeline's end, and the chip says so instead. Nothing for a frame of one beat.
QString FrameStrip::badgeOf(const AnimationFrame& frame, int hold) const {
    if (frame.holdAlways)
        return QStringLiteral("∞");
    if (const CompositeHandle composite = m_doc->animation().composite(frame.composite))
        return hold % composite->beats() == 0 ? QStringLiteral("×%1").arg(hold / composite->beats())
                                              : QStringLiteral("×%1").arg(double(hold) / composite->beats(), 0, 'f', 1);
    return hold > 1 ? QStringLiteral("×%1").arg(hold) : QString();
}

void FrameStrip::paintBadge(QPainter& p, const QRect& r, const QString& text, int right) {
    const QFont f = Theme::font(Theme::TextRole::Caption);
    p.setFont(f);
    const int w = QFontMetrics(f).horizontalAdvance(text);
    const QRect badge(r.right() - w - kBadgePad - right, r.bottom() - kBadgeBottom, w + kBadgePad, kBadgeHeight);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor::fromRgba(kChipGround));
    p.drawRoundedRect(badge, Theme::kRadiusSm, Theme::kRadiusSm);
    p.setPen(QColor::fromRgba(kChipText));
    p.drawText(badge, Qt::AlignCenter, text);
}

// The frame on the canvas: a pencil on a dark chip in its thumbnail's top-right corner, inside its outline, with one frame
// selected or several, where the cell has room for it (roomForPencil).
void FrameStrip::paintPencilChip(QPainter& p, const QRect& r) const {
    const QRect chip(r.right() - kPencilInset - kPencilChip + 1, r.top() + kPencilInset, kPencilChip, kPencilChip);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor::fromRgba(kChipGround));
    p.drawRoundedRect(chip, Theme::kRadiusXs, Theme::kRadiusXs);
    QRect icon(QPoint(0, 0), m_pencil.deviceIndependentSize().toSize());
    icon.moveCenter(chip.center());
    p.drawPixmap(icon, m_pencil);
}

// The pencil chip's icon and a block's, made on showing and when the pixel ratio changes, not in a paint; again only when the pixel
// ratio or the UI size differs from what they were made at.
void FrameStrip::refreshIcons() {
    const QSize size(Theme::kIconSm, Theme::kIconSm);
    if (!m_pencil.isNull() && m_pencil.devicePixelRatio() == devicePixelRatioF() && m_pencil.deviceIndependentSize().toSize() == size)
        return;
    m_pencil = QIcon(QStringLiteral(":/icons/tool-pencil.svg")).pixmap(size, devicePixelRatioF());
    const auto mark = [&](const QColor& ink) { return composite_ink::icon(QStringLiteral("composite"), size, devicePixelRatioF(), ink); };
    m_compositeWhite = mark(Theme::color(Token::AccentText));
    m_compositeDark = mark(composite_ink::dark());
}

// The blocks' names' size and place, worked out on showing and for another pixel ratio, not in a paint. They have the strip but for
// what a cell's rounded shape cuts off its top (cellEdge).
void FrameStrip::fitTitles() {
    if (m_titlesRatio == devicePixelRatioF())
        return;
    m_titlesRatio = devicePixelRatioF();
    const double cut = std::ceil(cellEdge() * m_titlesRatio) / m_titlesRatio;  // the screen's rows it covers in part too: they are dim
    m_titles = composite_ink::titleFit(kBlockStrip - cut, m_titlesRatio);
    m_titles.baseline += cut;
}

// Worked out the first time a colour is on a block, not in each paint of one.
const QColor& FrameStrip::inkOn(const QColor& composite) {
    const auto [ink, isNew] = m_inks.try_emplace(composite.rgb());
    if (isNew)
        ink->second = composite_ink::inkOn(composite);
    return ink->second;
}

// Chosen frames' borders as the canvas's marching ants: half of kAntPeriod on, half off, moved on by the phase. Qt measures dashes
// in pen widths; flat ends keep the gaps as long as the dashes.
QPen FrameStrip::antPen(const QColor& ink, double width) const {
    QPen pen(ink, width, Qt::CustomDashLine, Qt::FlatCap);
    const double half = kAntPeriod / 2.0 / width;
    pen.setDashPattern({half, half});
    pen.setDashOffset(m_antPhase / width);
    return pen;
}

// Only the chosen cells on screen are painted again as the ants move.
void FrameStrip::moveAnts() {
    m_antPhase = (m_antPhase + 1) % kAntPeriod;
    const QRect shown = visibleRegion().boundingRect();
    for (int track = 0; track < trackCount(); ++track) {
        if (!hasCells(track))
            continue;
        const auto [first, last] = framesBetween(track, shown.left(), shown.right());
        for (int frame = first; frame <= last; ++frame)
            if (m_selected.contains(frameIdOf(m_doc->animation(), track, frame)))
                update(cellRect(track, frame));
    }
}

// A folded track's frame: a thin bar, lit when it is the current frame or selected.
void FrameStrip::paintCollapsedCell(QPainter& p, const QRect& r, bool current, bool selected) {
    const QColor ring = Theme::color(Token::AccentHover);  // on the Accent fill of a selected one, as the current one has
    p.setPen(selected && m_framesChosen ? antPen(ring, kSelectedBorder) : current ? QPen(ring, kSelectedBorder) : QPen(Qt::NoPen));
    p.setBrush(Theme::color(current || selected ? Token::Accent : Token::BorderStrong));
    const double half = Theme::kBorder / 2.0;  // as it was drawn at 100 %, scaled
    p.drawRoundedRect(QRectF(r).adjusted(half, kFoldedInset + half, -half, -kFoldedInset - half), kFoldedRadius, kFoldedRadius);
}

// A frame or video picture still being read: a turning arc, so it doesn't just look blank.
void FrameStrip::paintLoading(QPainter& p, const QRect& r) {
    const int side = std::min({int(kLoadingMost), r.width() - kLoadingInset, r.height() - kLoadingInset});
    if (side < kLoadingLeast)
        return;
    const double half = Theme::kBorder / 2.0;  // as it was drawn at 100 %, scaled
    const QRectF ring(r.center().x() - side / 2.0 + half, r.center().y() - side / 2.0 + half, side, side);
    const int turn = static_cast<int>((QDateTime::currentMSecsSinceEpoch() / 3) % 360);
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(Theme::color(Token::BorderStrong), Theme::kBorderStrong));
    p.setBrush(Qt::NoBrush);
    p.drawEllipse(ring);
    p.setPen(QPen(Theme::color(Token::Accent), Theme::kBorderStrong, Qt::SolidLine, Qt::RoundCap));
    p.drawArc(ring, -turn * 16, 100 * 16);
    p.restore();
}

// Past a shorter track's last frame, a faint bar to the animation's end: that frame stays.
void FrameStrip::paintHeldEnd(QPainter& p, int track) {
    const int end = starts(track).back();
    const int total = m_doc->animation().totalBeats();
    if (end >= total)
        return;
    const QRect bar(xOfBeat(end), cellRect(track, 0).center().y() - kHeldEndHeight / 2, (total - end) * m_beatWidth - kGap, kHeldEndHeight);
    QColor fill = Theme::color(Token::BorderStrong);
    fill.setAlpha(120);
    p.setPen(Qt::NoPen);
    p.setBrush(fill);
    p.drawRoundedRect(bar, Theme::kRadiusXs, Theme::kRadiusXs);
}

void FrameStrip::paintLabels(QPainter& p, int track, const QRect& exposed) {
    const int top = laneTop(track) + cellHeight() + kLabelTop;
    if (labelHeight() == 0 || exposed.bottom() < top - kLabelTop || exposed.top() > top + labelHeight())
        return;
    QFont f = Theme::font(Theme::TextRole::Caption);
    p.setFont(f);
    const QFontMetrics fm(f);
    const bool perFrame = m_beatWidth >= kPerFrameLeastBeat;
    const std::vector<int>& s = starts(track);
    const AnimationTrack* shownIn = m_doc->animation().tracks.empty() ? nullptr : &m_doc->animation().tracks[static_cast<std::size_t>(track)];
    const int shownFrame = !shownIn ? 0 : shownIn->showsAt(m_doc->beat()) ? shownIn->frameAtBeat(m_doc->beat()) : -1;  // -1: ended
    const auto [first, last] = framesBetween(track, exposed.left() - 40, exposed.right() + 40);
    for (int i = first; i <= last; ++i) {
        const QRect r = cellRect(track, i);
        if (!perFrame) {
            // Narrow cells: a tick per frame under the strip, and the beat's number where there is room.
            p.setPen(QPen(Theme::color(Token::Accent), Theme::kBorderStrong));
            p.drawLine(QPoint(r.left(), top - 1), QPoint(r.right(), top - 1));
            continue;
        }
        const int firstBeat = s[static_cast<std::size_t>(i)];
        const int lastBeat = s[static_cast<std::size_t>(i) + 1] - 1;
        const double fps = m_doc->animation().fps;
        const QString text = firstBeat == lastBeat ? TimeRuler::beatLabel(firstBeat, fps, m_showTime)
                                                   : TimeRuler::beatLabel(firstBeat, fps, m_showTime) + QStringLiteral("–") +
                                                         TimeRuler::beatLabel(lastBeat, fps, m_showTime);
        const bool drawn = animation_ops::frameHasDrawing(m_doc->state(), track, i);
        const int w = fm.horizontalAdvance(text) + (drawn ? 8 : 0);
        const int x = r.center().x() - w / 2;
        p.setPen(Theme::color(i == shownFrame && track == currentTrack() ? Token::Text : Token::TextMuted));
        p.drawText(QRect(x, top, fm.horizontalAdvance(text) + 1, fm.height()), Qt::AlignLeft | Qt::AlignVCenter, text);
        if (drawn) {
            p.setPen(Qt::NoPen);
            p.setBrush(Theme::color(Token::Accent));
            p.drawEllipse(QPointF(x + w - kLabelDot, top + fm.height() / 2.0), double(kLabelDot), double(kLabelDot));
        }
    }
    if (perFrame)
        return;
    const int every = std::max(1, static_cast<int>(std::ceil(double(kLabelEvery) / m_beatWidth)));
    const int step = every <= 2 ? 2 : every <= 5 ? 5 : ((every + 9) / 10) * 10;
    const int from = std::max(0, ((exposed.left() - kMargin) / m_beatWidth) / step * step);
    const int to = std::min(s.back() - 1, (exposed.right() - kMargin) / m_beatWidth + step);
    p.setPen(Theme::color(Token::TextMuted));
    for (int beat = from; beat <= to; beat += step) {
        const int x = xOfBeat(beat) + m_beatWidth / 2;
        const QString text = TimeRuler::beatLabel(beat, m_doc->animation().fps, m_showTime);
        p.drawText(QRect(x - fm.horizontalAdvance(text), top + kLabelTop, 2 * fm.horizontalAdvance(text), fm.height()), Qt::AlignCenter,
                   text);
    }
}

// The playhead: a line at its beat's start from the ruler's chip down through every lane (with one track too: the
// redesign asked for a more visible playhead), and with several tracks its beat lit faintly across them, to see which frame
// of each is shown. With one, the current frame's outline says so, and a band would dim the drawing being worked on.
void FrameStrip::paintPlayhead(QPainter& p) {
    const int x = xOfBeat(m_doc->shownBeat());
    const int top = 0;
    const int bottom = std::max(slotRect(0).bottom(), height());
    if (trackCount() > 1) {
        QColor fill = Theme::color(Token::Accent);
        fill.setAlpha(kPlayheadBandAlpha);
        p.fillRect(QRect(x, top, std::max<int>(kLeastCellWidth, m_beatWidth - (m_beatWidth >= kGapLeastBeat ? kGap : 1)), bottom - top),
                   fill);
    }
    p.setPen(QPen(Theme::color(Token::AccentHover), kPlayheadWidth));
    p.drawLine(QPointF(x, top), QPointF(x, bottom));
}

void FrameStrip::paintSoundLane(QPainter& p, int track, const QRect& exposed) {
    if (!slotRect(track).intersects(exposed))
        return;
    QFont f = Theme::font(Theme::TextRole::Caption);
    p.setFont(f);
    paintLabelTint(p, track);
    p.save();
    const AnimationTrack& t = m_doc->animation().tracks[static_cast<std::size_t>(track)];
    // The sound's own lane, across the timeline, its middle marked as a waveform's.
    QColor ground = Theme::color(Token::Window);
    ground.setAlpha(kSoundLaneAlpha);
    const QRect lane(0, laneTop(track), width(), laneHeight(track));
    p.fillRect(lane, ground);
    p.setPen(QPen(Theme::color(Token::Border), Theme::kBorder));
    const double half = Theme::kBorder / 2.0;  // the line is crisp with its middle half its width below the lane's middle
    p.drawLine(QPointF(lane.left(), lane.center().y() + half), QPointF(lane.right(), lane.center().y() + half));
    if (t.hidden)
        p.setOpacity(kHiddenOpacity);
    for (const SoundClip& c : m_doc->animation().sounds)
        if (c.track == t.id && soundRect(c.id).intersects(exposed))
            paintSound(p, c, exposed);
    p.restore();
}

// An unselected clip is grey with a muted waveform; the selected one is the accent colour with a light outline. A muted clip
// is faint and says so.
void FrameStrip::paintSound(QPainter& p, const SoundClip& clip, const QRect& exposed) {
    const QRect r = soundRect(clip.id);
    const bool selected = m_selectedSounds.contains(clip.id);
    const QColor ink = Theme::color(selected ? Token::AccentText : Token::TextMuted);
    QColor body = Theme::color(selected ? Token::Accent : Token::Hover);
    if (selected && (m_drag == Drag::Sound || m_drag == Drag::Sounds))
        body = Theme::color(Token::AccentHover);
    const double opacity = p.opacity();
    if (clip.muted)
        p.setOpacity(opacity * 0.5);
    p.setPen(selected ? QPen(Theme::color(Token::Text), Theme::kBorderStrong) : QPen(Theme::color(Token::BorderStrong), Theme::kBorder));
    p.setBrush(body);
    p.drawRoundedRect(QRectF(r).adjusted(1, 1, -1, -1), Theme::kRadiusXs, Theme::kRadiusXs);
    if (r.height() < kClipDetailHeight) {  // a folded lane's
        p.setOpacity(opacity);
        return;
    }
    paintWaveform(p, clip, r.adjusted(kEdgeGrip, kWaveInset, -kEdgeGrip, -kWaveInset), exposed, ink);
    // The ends, which trim the clip when dragged.
    p.setPen(QPen(selected ? Theme::color(Token::AccentText) : Theme::color(Token::TextMuted), Theme::kBorderStrong, Qt::SolidLine,
                  Qt::RoundCap));
    p.drawLine(QPoint(r.left() + kTrimX, r.top() + kTrimY), QPoint(r.left() + kTrimX, r.bottom() - kTrimY));
    if (r.width() > kTrimLeastClip)
        p.drawLine(QPoint(r.right() - kTrimX, r.top() + kTrimY), QPoint(r.right() - kTrimX, r.bottom() - kTrimY));
    const QFontMetrics fm(p.font());
    const QRect name = r.adjusted(kNameInsetX, kNameInsetY, -kNameInsetX, 0);
    const QString label = clip.muted ? tr("%1 · muted").arg(clip.name) : clip.name;
    const QString text = fm.elidedText(label, Qt::ElideRight, name.width() - kChipPadX);
    if (!text.isEmpty()) {
        const QRect chip(name.left(), name.top(), fm.horizontalAdvance(text) + kChipPadX, fm.height() + kChipPadY);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0, 0, 0, selected ? kClipChipAlpha : kClipChipAlphaIdle));
        p.drawRoundedRect(chip, Theme::kRadiusXs, Theme::kRadiusXs);
        p.setPen(Theme::color(selected ? Token::AccentText : Token::Text));
        p.drawText(chip, Qt::AlignCenter, text);
    }
    p.setOpacity(opacity);
}

// One line per pixel, as tall as the loudest sound under it.
void FrameStrip::paintWaveform(QPainter& p, const SoundClip& clip, const QRect& body, const QRect& exposed, const QColor& ink) {
    const SoundPeaks* peaks = m_peaks ? m_peaks(clip) : nullptr;
    if (!peaks || body.width() <= 0)
        return;
    const double pxPerSecond = m_doc->animation().fps * m_beatWidth;
    const double clipLeft = xOfBeat(clip.startBeat);
    const int x0 = std::max(body.left(), exposed.left());
    const int x1 = std::min(body.right(), exposed.right());
    const double line = Theme::kBorder / 2.0;  // each column's line is crisp with its middle half its width in
    const double middle = body.center().y() + line;
    const double half = body.height() / 2.0;
    QVector<QLineF> lines;
    lines.reserve(std::max(0, x1 - x0 + 1));
    for (int x = x0; x <= x1; ++x) {
        const double t = clip.trimStart + (x - clipLeft) / pxPerSecond;
        const double h = std::max(0.5, half * peaks->loudest(t, t + 1.0 / pxPerSecond) / 255.0);
        lines.append(QLineF(x + line, middle - h, x + line, middle + h));
    }
    p.setPen(QPen(ink, Theme::kBorder));
    p.drawLines(lines);
}

// Where each track's dragged frames would go.
void FrameStrip::paintDropMark(QPainter& p) {
    const bool acrossTracks = m_drag == Drag::Move && dropTrack(m_dragPos) >= 0;
    const std::vector<animation_ops::FrameMove> marks =
        acrossTracks ? std::vector{trackDrop(m_dragPos)} : frameMoves(m_dragPos.x() - m_pressPos.x());
    for (const animation_ops::FrameMove& m : marks)
        paintDropLine(p, m.track, m.to, m.frames);
}

// Before the track's frame `to` of those that stay when `moving` are taken out.
void FrameStrip::paintDropLine(QPainter& p, int track, int to, const std::vector<int>& moving) {
    p.setPen(QPen(Theme::color(Token::AccentHover), kCurrentBorder, Qt::SolidLine, Qt::RoundCap));
    int x = kMargin - kGap / 2;
    int index = 0;
    for (int i = 0; i + 1 < static_cast<int>(starts(track).size()); ++i) {
        if (std::ranges::binary_search(moving, i))
            continue;
        if (index == to)
            break;
        x = cellRect(track, i).right() + kGap / 2;
        ++index;
    }
    const QRect cells = cellRect(track, 0);
    p.drawLine(QPoint(x, cells.top() - kDropMarkReach), QPoint(x, cells.bottom() + kDropMarkReach));
}

// The lane under dragged composites in the accent, or the ground below the lanes, for a new track.
void FrameStrip::paintCompositeDrop(QPainter& p) {
    QColor over = Theme::color(Token::Accent);
    over.setAlpha(kDropLaneAlpha);
    const bool newTrack = m_compositeDrop->track < 0;
    p.fillRect(newTrack ? QRect(0, lanesBottom(), width(), height() - lanesBottom()) : slotRect(m_compositeDrop->track), over);
    if (!newTrack)
        paintDropLine(p, m_compositeDrop->track, m_compositeDrop->at, {});
}

int FrameStrip::lanesBottom() const {
    return m_laneTops.empty() ? 0 : slotRect(0).bottom() + 1;  // track 0 is the lowest
}

std::optional<FrameStrip::CompositeDrop> FrameStrip::compositeDrop(const QPoint& pos) const {
    if (!m_doc || pos.y() < 0)
        return std::nullopt;
    if (pos.y() >= lanesBottom())
        return CompositeDrop{};
    const int track = trackAtY(pos.y());
    if (track < 0 || kindOf(track) != TrackKind::Frames)
        return std::nullopt;
    return CompositeDrop{track, dropIndex(track, pos.x(), {})};
}

void FrameStrip::setCompositeDrop(std::optional<CompositeDrop> drop) {
    if (std::exchange(m_compositeDrop, drop) != drop)
        update();
}

QImage FrameStrip::shownThumbnail(int track) {
    if (!m_doc || track < 0 || track >= m_doc->animation().trackCount())
        return {};
    const AnimationTrack& t = m_doc->animation().tracks[static_cast<std::size_t>(track)];
    if (!t.hasFrames() || !t.showsAt(m_doc->beat()))
        return {};  // ended at the playhead: it shows nothing there
    const AnimationFrame& f = t.frames[static_cast<std::size_t>(t.frameAtBeat(m_doc->beat()))];
    if (f.isBlock())
        return m_compositeThumbs.picture(f.composite, animation_ops::compositeBeat(m_doc->animation(), t, m_doc->beat()));
    const auto it = m_thumbs.find(f.id);
    return it != m_thumbs.end() ? it->second.image : QImage();
}

// A frame away from the playhead by its handle, which never changes, so drawing the timeline never reads frames back from the
// frame store; the frame at the playhead by its layers.
quint64 FrameStrip::contentKey(int track, int frame) const {
    const DocumentState& s = m_doc->state();
    quint64 h = 0xcbf29ce484222325ULL;
    h = mix(h, quint64(s.background.mode) << 32 | s.background.color.rgb());
    if (const FrameHandle away = awayHandle(track, frame))
        return mix(h, reinterpret_cast<quintptr>(away.get()));
    for (const LayerNode* n : animation_ops::ownLayers(s, track, frame))
        h = hashNode(h, *n);
    return h;
}

QImage FrameStrip::thumbnail(int track, int frame) {
    const int id = frameIdOf(m_doc->animation(), track, frame);
    const auto it = m_thumbs.find(id);
    // A thumbnail an edit left stale keeps showing, without the loading sign, until the canvas is idle: then it is wanted.
    const bool stale = it == m_thumbs.end() || (it->second.key != contentKey(track, frame) && canvas_idle::idle());
    const auto same = [&](const Cell& c) { return c.track == track && c.frame == frame; };
    if (stale && std::ranges::none_of(m_wanted, same)) {
        m_wanted.push_back({track, frame});
        m_wantedSet.insert(id);
    }
    return it != m_thumbs.end() ? it->second.image : QImage();
}

// One frame's thumbnail per turn of the event loop, so a long animation fills in without holding up the window. While the canvas
// is busy, only frames with no thumbnail yet (a file just opened, frames added, scrolled to) are made; one an edit left stale
// waits, and the canvas going idle asks for it again.
void FrameStrip::makeNextThumbnail() {
    if (!m_doc || m_makingThumb)
        return;  // the one being made asks for the next
    const bool idle = canvas_idle::idle();
    if (!idle)
        std::erase_if(m_wanted, [this](const Cell& c) {
            const int id = frameIdOf(m_doc->animation(), c.track, c.frame);
            const bool stale = m_thumbs.contains(id);
            if (stale)
                m_wantedSet.erase(id);
            return stale;
        });
    if (m_wanted.empty()) {
        if (idle)
            update(cellRect(m_doc->currentFrame()));  // a repaint finds whether the current frame changed
        return;
    }
    const Cell cell = m_wanted.front();
    m_wanted.erase(m_wanted.begin());
    m_wantedSet.erase(frameIdOf(m_doc->animation(), cell.track, cell.frame));
    const Animation& a = m_doc->animation();
    const bool gone = cell.track >= trackCount() || cell.frame + 1 >= static_cast<int>(starts(cell.track).size());
    const int id = gone ? 0 : frameIdOf(a, cell.track, cell.frame);
    if (!gone && !(m_thumbs.contains(id) && m_thumbs[id].key == contentKey(cell.track, cell.frame))) {
        makeThumbnailAway(id, cell);
        return;
    }
    if (!m_wanted.empty())
        m_thumbTimer.start(0);
}

// A big canvas's thumbnail takes milliseconds, so it's made from a copy of the frame's layers on a thread, and the window goes
// on meanwhile: at the end of a stroke it would otherwise hold up the frames that follow the pen.
void FrameStrip::makeThumbnailAway(int id, Cell cell) {
    if (m_thumbWorker.joinable())
        m_thumbWorker.join();  // the last one is made: it said so before it ended
    m_makingThumb = true;
    m_thumbWorker = std::thread([this, id, cell, key = contentKey(cell.track, cell.frame), generation = m_thumbGeneration,
                                 handle = std::weak_ptr<const FrameLayers>(awayHandle(cell.track, cell.frame)),
                                 make = m_doc->cellThumbnailMaker(cell.track, cell.frame, kCellHeight * 2)] {
        const QImage image = make();
        // Run on the window's thread; the strip waits for this thread before it goes, so it's still here.
        QMetaObject::invokeMethod(
            this, [this, id, cell, key, image, generation, handle] { thumbnailMade(id, cell, key, image, generation, handle); },
            Qt::QueuedConnection);
    });
}

FrameHandle FrameStrip::awayHandle(int track, int frame) const {
    const Animation& a = m_doc->animation();
    if (track < 0 || track >= a.trackCount())
        return nullptr;
    const AnimationTrack& t = a.tracks[static_cast<std::size_t>(track)];
    return frame >= 0 && frame < t.frameCount() && frame != t.current ? t.frames[static_cast<std::size_t>(frame)].layers : nullptr;
}

void FrameStrip::thumbnailMade(int id, Cell cell, quint64 key, const QImage& image, int generation,
                               const std::weak_ptr<const FrameLayers>& handle) {
    m_makingThumb = false;
    if (generation == m_thumbGeneration) {
        m_thumbs[id] = Thumb{key, image, handle};
        update(cellRect(cell.track, cell.frame).adjusted(-kRepaintReach, -kRepaintReach, kRepaintReach, kRepaintReach));
        emit thumbnailsChanged();
    }
    if (m_doc && !m_wanted.empty())
        m_thumbTimer.start(0);
}

}
