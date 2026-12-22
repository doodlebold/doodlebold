#include "ui/DocumentTabs.h"

#include "core/document/Document.h"
#include "core/paint/StrokeMemory.h"
#include "core/view/ViewText.h"
#include "ui/CanvasPicture.h"
#include "ui/CanvasView.h"
#include "ui/DoodleboldStyle.h"
#include "ui/Theme.h"
#include "ui/ViewSelector.h"
#include "ui/PanelCard.h"
#include "ui/animation/CompositeInk.h"
#include "ui/animation/CompositePill.h"
#include "ui/animation/TimelineTitleButtons.h"
#include "ui/animation/TrackLabels.h"
#include "ui/panels/RowHandle.h"

#include <QCloseEvent>
#include <QLabel>
#include <QMdiArea>
#include <QStyle>
#include <QMdiSubWindow>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QSplitter>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>
#include <vector>

namespace doodlebold {

namespace {

const QString kModifiedMark = QStringLiteral(" (*)");
const QString kTitleSeparator = QStringLiteral(" › ");  // between the canvas's name and its open composite's

CompositeHandle openCompositeOf(const Document& doc) {
    return doc.animation().composite(doc.animation().openComposite());
}

int titleButtonsWidth() {
    return DoodleboldStyle::kButtonGap + 3 * (DoodleboldStyle::kButtonSize + DoodleboldStyle::kButtonGap);
}

// Some Qt versions emit windowStateChanged from ~QMdiSubWindow while its children are going, so nothing may hear it then. Only
// that signal: a blanket disconnect() would also cut destroyed() from Qt's accessibility cache, which then keeps the dead window's
// interface, and Qt 6.8's setWindowTitle hands it to a later window made at the same address and crashes reading its title.
void silenceStateChanges(QMdiSubWindow* window) {
    QObject::disconnect(window, &QMdiSubWindow::windowStateChanged, nullptr, nullptr);
}

// The title bar as it shows, inside the window's invisible margin, in the window's own coordinates.
QRect visibleTitleBar(const QMdiSubWindow* window) {
    const int margin = DoodleboldStyle::frameMargin();
    return {margin, margin, window->width() - 2 * margin, DoodleboldStyle::kTitleBarHeight - margin};
}

// The offset down that brings [from, from + length) inside [0, room).
int offsetInto(int from, int length, int room) {
    return std::max(0, std::min(from, room - length)) - from;
}

// The offset across: up to half of [from, from + length) may go past the room's left edge, but none past its right, where a
// title bar has its buttons; those come first when the two can't both hold.
int offsetAcross(int from, int length, int room) {
    return std::min(std::max(from, -length / 2), room - length) - from;
}

// The handle between the canvases and the timeline: the tool tray's grip in the gap. The style sheet's handle, a band of border
// colour as wide as the gap, read as a grey bar across the window.
class GripHandle : public QSplitterHandle {
public:
    using QSplitterHandle::QSplitterHandle;

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        RowHandle::paintGrip(painter, rect(), m_hover || m_dragging);
    }
    void enterEvent(QEnterEvent* event) override {
        QSplitterHandle::enterEvent(event);
        m_hover = true;
        update();
    }
    void leaveEvent(QEvent* event) override {
        QSplitterHandle::leaveEvent(event);
        m_hover = false;
        update();
    }
    void mousePressEvent(QMouseEvent* event) override {
        QSplitterHandle::mousePressEvent(event);
        m_dragging = event->button() == Qt::LeftButton;
        update();
    }
    void mouseReleaseEvent(QMouseEvent* event) override {
        QSplitterHandle::mouseReleaseEvent(event);
        m_dragging = false;
        update();
    }

private:
    bool m_hover = false;
    bool m_dragging = false;
};

// The canvas area, whose viewport may reach past its sides (setOuterGap).
class CanvasArea : public QMdiArea {
public:
    using QMdiArea::QMdiArea;
    using QMdiArea::setViewportMargins;
};

class GripSplitter : public QSplitter {
public:
    using QSplitter::QSplitter;

protected:
    QSplitterHandle* createHandle() override { return new GripHandle(orientation(), this); }
};

}

QSize DocumentTabs::minimumWindowSize() {
    const int margin = DoodleboldStyle::frameMargin();
    return {2 * margin + kMinimumTitleWidth + titleButtonsWidth(), DoodleboldStyle::kTitleBarHeight + kMinimumCanvasHeight + margin};
}

DocumentTabs::DocumentTabs(TabletStats* stats, QWidget* parent)
    : QWidget(parent), m_stats(stats), m_area(new CanvasArea(this)), m_selector(new ViewSelector(this)) {
    m_area->setObjectName(QStringLiteral("canvasArea"));
    m_area->setBackground(Theme::color(Theme::Token::Window));
    m_area->setActivationOrder(QMdiArea::CreationOrder);
    m_selector->setObjectName(QStringLiteral("viewSelector"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(m_area, 1);
    layout->addWidget(m_selector);
    m_area->viewport()->installEventFilter(this);  // when the free area shrinks, windows move back in
    connect(m_area, &QMdiArea::subWindowActivated, this, &DocumentTabs::onWindowActivated);
    connect(m_selector, &ViewSelector::activated, this, &DocumentTabs::setCurrentIndex);
    connect(m_selector, &ViewSelector::closeRequested, this, [this](int index) {
        // Queued: closing may show a dialog and changes the tabs the selector is still handling an event for.
        QPointer<CanvasView> view = canvasAt(index);
        QMetaObject::invokeMethod(
            this,
            [this, view] {
                if (view)
                    requestCloseTab(indexOf(view));
            },
            Qt::QueuedConnection);
    });
    m_iconTimer.setSingleShot(true);
    m_iconTimer.setInterval(500);
    connect(&m_iconTimer, &QTimer::timeout, this, &DocumentTabs::refreshIcons);
}

void DocumentTabs::setOuterGap(const QMargins& gap) {
    m_outerGap = gap;
    const int frame = DoodleboldStyle::frameMargin();
    layout()->setContentsMargins(0, std::max(0, gap.top() - frame), 0, std::max(0, gap.bottom() - frame));
    placeCanvasArea();
    if (auto* card = qobject_cast<PanelCard*>(m_timelinePanel)) {
        const int cardGap = Theme::metric(Theme::Metric::CardGap);
        card->setEdgeGap(QMargins(gap.left() - cardGap, 0, gap.right() - cardGap, 0));
    }
}

// Through the viewport alone, which may reach past the area (clipped there): the tabs below keep their place. Over the timeline the
// handle and the timeline card's own margin are the whole gap, so the canvas window's bottom margin goes under the area's edge.
void DocumentTabs::placeCanvasArea() {
    const int frame = DoodleboldStyle::frameMargin();
    const int bottom = m_timelinePanel && m_timelineShown ? -frame : 0;
    static_cast<CanvasArea*>(m_area)->setViewportMargins(m_outerGap.left() - frame, 0, m_outerGap.right() - frame, bottom);
}

DocumentTabs::~DocumentTabs() {
    // Documents emit while their undo stacks are torn down, and some Qt versions emit windowStateChanged from
    // ~QMdiSubWindow; by then the views are gone.
    for (const Entry& e : m_entries) {
        if (Document* doc = e.view->document())
            doc->disconnect(this);
        if (e.composite)
            e.composite->disconnect(this);
        silenceStateChanges(e.window);
    }
}

void DocumentTabs::watchDocument(CanvasView* view, Document* doc) {
    if (doc->property("watchedByTabs").toBool())
        return;
    doc->setProperty("watchedByTabs", true);
    connect(doc, &Document::modifiedChanged, this, [this, view] { refresh(view); });
    connect(doc, &Document::displayNameChanged, this, [this, view] { refresh(view); });
    connect(doc, &Document::canvasResized, this, [this, view] { refresh(view); });
    connect(doc, &Document::resolutionChanged, this, [this, view] { refresh(view); });
    connect(doc, &Document::imageChanged, this, [this] { m_iconTimer.start(); });
}

CanvasView* DocumentTabs::addDocument(Document* doc) {
    auto* view = new CanvasView(doc, m_stats);
    doc->setParent(view);
    watchDocument(view, doc);
    addView(view, doc->size(), doc);
    return view;
}

DocumentTabs::Entry* DocumentTabs::entryOf(const CanvasView* view) {
    const int at = indexOf(view);
    return at >= 0 ? &m_entries[static_cast<std::size_t>(at)] : nullptr;
}

const DocumentTabs::Entry* DocumentTabs::entryOf(const CanvasView* view) const {
    const int at = indexOf(view);
    return at >= 0 ? &m_entries[static_cast<std::size_t>(at)] : nullptr;
}

void DocumentTabs::updateHeader(Entry& entry) {
    placePill(entry);
}

void DocumentTabs::addView(CanvasView* view, const QSize& canvas, Document* recorded) {
    QMdiSubWindow* window = m_area->addSubWindow(view);
    window->setAttribute(Qt::WA_DeleteOnClose, false);
    window->setAutoFillBackground(false);
    window->setMinimumSize(minimumWindowSize());
    QPixmap blank(16, 16);  // no icon in the title bar or the menu bar (Qt would show its own logo)
    blank.fill(Qt::transparent);
    window->setWindowIcon(QIcon(blank));
    window->installEventFilter(this);
    view->installEventFilter(this);
    // Qt's window menu carries Ctrl+W, Ctrl+F4 … ; View → Close View has Ctrl+W, and the menus own every shortcut.
    if (QMenu* menu = window->systemMenu())
        for (QAction* a : menu->actions())
            a->setShortcuts({});
    m_entries.push_back({view, window});
    connect(window, &QMdiSubWindow::windowStateChanged, this, [this, window](Qt::WindowStates, Qt::WindowStates) {
        const int at = indexOfWindow(window);
        if (at >= 0)
            updateHeader(m_entries[static_cast<std::size_t>(at)]);
    });
    if (recorded) {
        auto* timeline = new TimelineTitleButtons(recorded, window);
        m_entries.back().timeline = timeline;
        const auto forward = [this, timeline](TimelineCommand c) {
            if (Document* doc = timeline->document())
                emit timelineCommand(doc, c);
        };
        connect(timeline, &TimelineTitleButtons::timelineToggled, this, [forward] { forward(TimelineCommand::Toggle); });
        connect(timeline, &TimelineTitleButtons::previousFrame, this, [forward] { forward(TimelineCommand::Previous); });
        connect(timeline, &TimelineTitleButtons::nextFrame, this, [forward] { forward(TimelineCommand::Next); });
        connect(timeline, &TimelineTitleButtons::changed, this, [this, window] {
            const int at = indexOfWindow(window);
            if (at >= 0)
                placePill(m_entries[static_cast<std::size_t>(at)]);
        });
        RecordingPill* pill = new RecordingPill(recorded, window);
        m_entries.back().pill = pill;
        const auto place = [this, window] {
            const int at = indexOfWindow(window);
            if (at >= 0)
                placePill(m_entries[static_cast<std::size_t>(at)]);
        };
        connect(pill, &RecordingPill::changed, this, place);
        connect(pill, &RecordingPill::commandRequested, this,
                [this, pill](RecordingPill::Command command) { emit recordingCommand(pill->document(), command); });
        connect(window, &QMdiSubWindow::windowStateChanged, pill, [place](Qt::WindowStates, Qt::WindowStates) { place(); });
        place();
        addCompositePill(m_entries.back(), recorded);
    }
    connect(view, &CanvasView::viewChanged, this, [this, view] { refresh(view); });
    connect(window, &QMdiSubWindow::windowStateChanged, this, [this, window](Qt::WindowStates, Qt::WindowStates now) {
        if (window == m_area->activeSubWindow() || window == m_area->currentSubWindow())
            m_maximized = now.testFlag(Qt::WindowMaximized);
    });
    rebuildSelector();
    place(window, canvas);
    if (m_maximized)
        window->showMaximized();
    else
        window->show();
    m_area->setActiveSubWindow(window);
    refresh(view);
    onWindowActivated(window);
    refreshIcons();
}

void DocumentTabs::placePill(const Entry& entry) {
    RecordingPill* pill = entry.pill;
    if (!pill)
        return;
    constexpr Theme::Px kGapToButtons = Theme::kSpace2;
    constexpr Theme::Px kGapBetween = Theme::kSpace2;
    constexpr Theme::Px kGapToEdge = Theme::kSpace2;
    const int margin = DoodleboldStyle::frameMargin();
    const int header = DoodleboldStyle::kTitleBarHeight - margin;
    QWidget* mark = entry.badge ? static_cast<QWidget*>(entry.badge) : static_cast<QWidget*>(pill);
    const int buttons = titleButtonsWidth();
    const bool minimized = entry.window->isMinimized();
    const bool shown = !minimized && (entry.badge || !pill->text().isEmpty());
    if (entry.badge)
        pill->hide();
    int fromRight = buttons + kGapToButtons;
    // Right to left, the most useful first; what no longer fits in a narrow window hides rather than being cut off.
    const auto put = [&](QWidget* w, bool wanted) {
        if (!w)
            return;
        const bool fits = wanted && fromRight + w->width() + kGapToEdge <= entry.window->width() - 2 * margin;
        w->setVisible(fits);
        if (!fits)
            return;
        fromRight += w->width();
        w->move(entry.window->width() - margin - fromRight, margin + (header - w->height()) / 2);
        w->raise();
        fromRight += kGapBetween;
    };
    put(mark, shown);
    put(entry.timeline, !minimized && !entry.badge);
    const bool any = fromRight > buttons + kGapToButtons;
    entry.window->setProperty(DoodleboldStyle::kHeaderInsetProperty, any ? fromRight : 0);
    entry.window->update();
}

void DocumentTabs::placeReplay(const Entry& entry) {
    if (entry.replay)
        entry.replay->setGeometry(entry.view->geometry());
}

void DocumentTabs::addCompositePill(Entry& entry, Document* doc) {
    QMdiSubWindow* window = entry.window;
    auto* pill = new CompositePill(doc, window);
    entry.composite = pill;
    const auto place = [this, window] {
        if (const int at = indexOfWindow(window); at >= 0)
            placeCompositePill(m_entries[static_cast<std::size_t>(at)]);
    };
    connect(pill, &CompositePill::changed, this, [this, window, place] {
        place();
        if (const int at = indexOfWindow(window); at >= 0)
            refreshTitle(m_entries[static_cast<std::size_t>(at)]);
    });
    connect(entry.view, &CanvasView::shapePillShownChanged, pill, place);
    connect(window, &QMdiSubWindow::windowStateChanged, pill, [place](Qt::WindowStates, Qt::WindowStates) { place(); });
    // The timeline is the current canvas's: a press on another canvas's pill makes that one current first.
    connect(pill, &CompositePill::openRequested, this, [this, window](int composite, int beat) {
        m_area->setActiveSubWindow(window);
        emit openCompositeRequested(composite, beat);
    });
    connect(pill, &CompositePill::closeRequested, this, [this, window] {
        m_area->setActiveSubWindow(window);
        emit closeCompositeRequested();
    });
    place();
}

// In the middle of the canvas's top edge. Not while something else is there: a timelapse's replay covers the canvas and has a
// bar of its own, and a quick shape being adjusted has its pill in the same place.
void DocumentTabs::placeCompositePill(const Entry& entry) {
    CompositePill* pill = entry.composite;
    if (!pill)
        return;
    pill->setVisible(pill->isWanted() && !entry.replay && !entry.view->shapePillShown() && !entry.window->isMinimized());
    const QRect canvas = entry.view->geometry();
    pill->setRoom(canvas.width() - 2 * Theme::kSpace2);
    pill->move(canvas.left() + (canvas.width() - pill->width()) / 2, canvas.top() + Theme::kSpace2);
    pill->raise();
}

TimelapseReplayView* DocumentTabs::showReplay(Document* doc, std::shared_ptr<const Timelapse> recording) {
    for (Entry& e : m_entries) {
        if (e.view->document() != doc)
            continue;
        if (e.replay || !e.pill || !recording)
            return nullptr;
        e.replay = new TimelapseReplayView(std::move(recording), e.window);
        e.replay->setGeometry(e.view->geometry());
        e.replay->show();
        e.replay->raise();
        auto* badge = new QLabel(tr("Timelapse Replay"), e.window);
        badge->setObjectName(QStringLiteral("replayBadge"));
        badge->setFont(Theme::font(Theme::TextRole::Caption));
        badge->setProperty("role", "badge");  // the style sheet's accent-tinted pill
        badge->setAlignment(Qt::AlignCenter);
        badge->adjustSize();
        e.badge = badge;
        placePill(e);
        placeCompositePill(e);
        return e.replay;
    }
    return nullptr;
}

void DocumentTabs::endReplay(Document* doc) {
    for (Entry& e : m_entries) {
        if (e.view->document() != doc)
            continue;
        if (e.replay)
            e.replay->hide();
        delete e.replay.data();
        e.replay.clear();
        delete e.badge;
        e.badge = nullptr;
        placePill(e);
        placeCompositePill(e);
        if (e.window == m_area->activeSubWindow())
            e.view
                ->setFocus();  // the canvas takes the keys back (not when another window came to the front: that would bring this one back)
        return;
    }
}

TimelapseReplayView* DocumentTabs::replayOf(const Document* doc) const {
    for (const Entry& e : m_entries)
        if (e.view->document() == doc)
            return e.replay.data();
    return nullptr;
}

CompositePill* DocumentTabs::compositePillOf(const Document* doc) const {
    for (const Entry& e : m_entries)
        if (e.view->document() == doc)
            return e.composite;
    return nullptr;
}

QLabel* DocumentTabs::badgeOf(const Document* doc) const {
    for (const Entry& e : m_entries)
        if (e.view->document() == doc)
            return e.badge;
    return nullptr;
}

TimelineTitleButtons* DocumentTabs::timelineButtonsOf(const Document* doc) const {
    for (const Entry& e : m_entries)
        if (e.view->document() == doc)
            return e.timeline;
    return nullptr;
}

void DocumentTabs::setTimelinePanel(QWidget* panel) {
    m_timelinePanel = panel;
    auto* box = static_cast<QVBoxLayout*>(layout());
    const int at = box->indexOf(m_area);
    m_timelineSplitter = new GripSplitter(Qt::Vertical, this);
    m_timelineSplitter->setObjectName(QStringLiteral("timelineSplitter"));
    m_timelineSplitter->setChildrenCollapsible(false);
    // The workspace gap less the timeline card's own margin under it: the canvas card's bottom margin is tucked away there.
    m_timelineSplitter->setHandleWidth(Theme::kWorkspaceGap - Theme::metric(Theme::Metric::CardGap));
    box->removeWidget(m_area);
    m_timelineSplitter->addWidget(m_area);
    m_timelineSplitter->addWidget(panel);
    m_timelineSplitter->setStretchFactor(0, 1);
    m_timelineSplitter->setStretchFactor(1, 0);
    box->insertWidget(at, m_timelineSplitter, 1);
    connect(m_timelineSplitter, &QSplitter::splitterMoved, this, [this] {
        m_timelineHeight = timelineHeight();
        emit timelineResized(m_timelineHeight);
    });
    panel->setVisible(m_timelineShown);
}

void DocumentTabs::setTimelineShown(bool shown) {
    m_timelineShown = shown;
    if (!m_timelinePanel)
        return;
    m_timelinePanel->setVisible(shown);
    placeCanvasArea();
    if (shown)
        setTimelineHeight(m_timelineHeight);
}

int DocumentTabs::timelineHeight() const {
    return m_timelineSplitter && m_timelineSplitter->sizes().size() == 2 ? m_timelineSplitter->sizes().at(1) : m_timelineHeight;
}

void DocumentTabs::setTimelineHeight(int height) {
    m_timelineHeight = std::max(height, m_timelinePanel ? m_timelinePanel->minimumHeight() : 0);
    if (!m_timelineSplitter || !m_timelineShown)
        return;
    constexpr Theme::Px kCanvasRoom{200};  // component metric: the canvas's least share above a timeline being made taller
    const int total = std::max(m_timelineSplitter->height(), m_timelineHeight + kCanvasRoom);
    m_timelineSplitter->setSizes({total - m_timelineHeight, m_timelineHeight});
}

RecordingPill* DocumentTabs::pillOf(const Document* doc) const {
    for (const Entry& e : m_entries)
        if (e.view->document() == doc)
            return e.pill;
    return nullptr;
}

// A new window shows its canvas at 100 % where the area allows, 26 px right and down from the last one; when that would
// leave the area the cascade starts again at the top-left.
void DocumentTabs::place(QMdiSubWindow* window, const QSize& canvas) {
    const QSize area = m_area->contentsRect().size();
    const QSize frame = window->size() - window->widget()->size();
    constexpr Theme::Px kLeastWidth{240};  // component metric: a new canvas window's least size
    constexpr Theme::Px kLeastHeight{180};  // component metric, as the width
    QSize size = (canvas + frame).boundedTo(area * 3 / 4).expandedTo(QSize(kLeastWidth, kLeastHeight));
    QPoint at = m_cascade.x() < 0 ? QPoint(0, 0) : m_cascade + QPoint(kCascadeStep, kCascadeStep);
    if (!area.isEmpty() && (at.x() + size.width() > area.width() || at.y() + size.height() > area.height()))
        at = QPoint(0, 0);
    m_cascade = at;
    window->setGeometry(QRect(at, size));
}

int DocumentTabs::currentIndex() const {
    return indexOfWindow(m_area->currentSubWindow());
}

void DocumentTabs::setCurrentIndex(int index) {
    if (QMdiSubWindow* w = windowAt(index)) {
        if (w->isMinimized())
            w->showNormal();
        m_area->setActiveSubWindow(w);
        onWindowActivated(w);
    }
}

int DocumentTabs::indexOf(const CanvasView* view) const {
    for (std::size_t i = 0; i < m_entries.size(); ++i)
        if (m_entries[i].view == view)
            return static_cast<int>(i);
    return -1;
}

int DocumentTabs::indexOfWindow(const QMdiSubWindow* window) const {
    for (std::size_t i = 0; i < m_entries.size(); ++i)
        if (m_entries[i].window == window)
            return static_cast<int>(i);
    return -1;
}

CanvasView* DocumentTabs::canvasAt(int index) const {
    return index >= 0 && index < count() ? m_entries[static_cast<std::size_t>(index)].view : nullptr;
}

QMdiSubWindow* DocumentTabs::windowAt(int index) const {
    return index >= 0 && index < count() ? m_entries[static_cast<std::size_t>(index)].window : nullptr;
}

CanvasView* DocumentTabs::currentCanvas() const {
    return canvasAt(currentIndex());
}

Document* DocumentTabs::currentDocument() const {
    CanvasView* v = currentCanvas();
    return v ? v->document() : nullptr;
}

bool DocumentTabs::requestCloseTab(int index) {
    QPointer<CanvasView> view = canvasAt(index);
    if (!view)
        return false;
    Document* doc = view->document();
    if (doc && isModified(doc)) {
        switch (askUnsaved(doc)) {
        case UnsavedChoice::Cancel: return false;
        case UnsavedChoice::Discard: break;
        case UnsavedChoice::Save:
            if (!m_save || !m_save(doc))
                return false;
            break;
        }
    }
    // The dialogs are modal, so windows may have closed meanwhile.
    if (!view)
        return false;
    const int at = indexOf(view);
    if (at < 0)
        return false;
    QMdiSubWindow* window = m_entries[static_cast<std::size_t>(at)].window;
    m_entries.erase(m_entries.begin() + at);
    if (Document* d = view->document())
        d->disconnect(this);
    window->removeEventFilter(this);
    view->removeEventFilter(this);
    silenceStateChanges(window);
    view->disconnect(this);
    m_area->removeSubWindow(window);
    delete window;  // and with it the canvas, and every frame the frame store kept of it
    m_closedAny = true;
    if (!m_closingAll)
        giveBackAfterClosing();
    if (m_entries.empty())
        m_cascade = QPoint(-1, -1);
    rebuildSelector();
    onWindowActivated(m_area->currentSubWindow());
    return true;
}

bool DocumentTabs::requestCloseAll() {
    m_closingAll = true;
    m_closedAny = false;
    bool closedAll = true;
    while (closedAll && count() > 0)
        closedAll = requestCloseTab(0);
    m_closingAll = false;
    if (m_closedAny)
        giveBackAfterClosing();
    return closedAll;
}

// A closed canvas's tiles are freed, but the C library keeps them: after a canvas with a 10 s 1080p video, 2.5 GB of the process's
// 2.7 GB, where 33 MB was still in use (close_video_memory_probe). Handing them back took 150 ms, on a thread of its own, between
// strokes.
void DocumentTabs::giveBackAfterClosing() {
    m_closedAny = false;
    stroke_memory::giveBackFreedBetweenStrokes();
}

void DocumentTabs::selectNextTab() {
    if (count() > 0)
        setCurrentIndex((currentIndex() + 1) % count());
}

void DocumentTabs::selectPreviousTab() {
    if (count() > 0)
        setCurrentIndex((currentIndex() + count() - 1) % count());
}

QString DocumentTabs::nameOf(const Document* doc) {
    return doc->displayName();
}

bool DocumentTabs::isModified(const Document* doc) {
    return doc->isModified();
}

QString DocumentTabs::titleTextOf(const Document* doc) {
    return doc->titleText();
}

// "NewCanvas1 (5.34%) (16000 × 16000 px / 350 dpi)": the name, " (*)" while it has unsaved changes, " › Walk" inside the
// composite Walk, the zoom, and the canvas's size and resolution.
QString DocumentTabs::windowTitleFor(const Document* doc, double zoom) {
    QString name = nameOf(doc);
    if (isModified(doc))
        name += kModifiedMark;
    if (const CompositeHandle open = openCompositeOf(*doc))
        name += kTitleSeparator + open->name;
    return QStringLiteral("%1 (%2) (%3 × %4 px / %5 dpi)")
        .arg(name, view_text::zoomText(zoom), QString::number(doc->size().width()), QString::number(doc->size().height()),
             QString::number(doc->resolution()));
}

DocumentTabs::UnsavedChoice DocumentTabs::askUnsaved(const Document* doc) {
    QMessageBox box(QMessageBox::Warning, tr("Close Canvas"), tr("“%1” has unsaved changes. Save them before closing?").arg(nameOf(doc)),
                    QMessageBox::NoButton, this);
    box.setTextFormat(Qt::PlainText);  // the canvas's name may be its file's, and isn't markup
    box.addButton(QMessageBox::Save);
    box.addButton(QMessageBox::Discard);
    box.addButton(QMessageBox::Cancel);
    box.setDefaultButton(QMessageBox::Save);
    box.setEscapeButton(QMessageBox::Cancel);
    switch (box.exec()) {
    case QMessageBox::Save: return UnsavedChoice::Save;
    case QMessageBox::Discard: return UnsavedChoice::Discard;
    default: return UnsavedChoice::Cancel;
    }
}

// A window in its normal state keeps its title bar's buttons in the free area, and at least half of the title bar (test
// pass 2): it can't be dragged further, and one the shrinking area would hide that much moves back in.
void DocumentTabs::keepInside(QMdiSubWindow* window) {
    const QSize room = m_area->viewport()->size();
    if (room.isEmpty() || window->windowState() & (Qt::WindowMinimized | Qt::WindowMaximized))
        return;
    const QRect bar = visibleTitleBar(window).translated(window->pos());
    const QPoint by(offsetAcross(bar.left(), bar.width(), room.width()), offsetInto(bar.top(), bar.height(), room.height()));
    if (!by.isNull())
        window->move(window->pos() + by);
}

bool DocumentTabs::eventFilter(QObject* watched, QEvent* event) {
    if (event->type() == QEvent::Resize && watched == m_area->viewport()) {
        for (const Entry& e : m_entries)
            keepInside(e.window);
        return false;
    }
    if (event->type() == QEvent::Move || event->type() == QEvent::Resize)
        if (const int at = indexOfWindow(qobject_cast<QMdiSubWindow*>(watched)); at >= 0)
            keepInside(m_entries[static_cast<std::size_t>(at)].window);
    if (event->type() == QEvent::Resize || event->type() == QEvent::Move || event->type() == QEvent::Show) {
        const int at = indexOf(qobject_cast<CanvasView*>(watched));
        if (at >= 0) {
            placeReplay(m_entries[static_cast<std::size_t>(at)]);
            placeCompositePill(m_entries[static_cast<std::size_t>(at)]);
        }
    }
    if (event->type() == QEvent::Resize || event->type() == QEvent::Show) {
        const int at = indexOfWindow(qobject_cast<QMdiSubWindow*>(watched));
        if (at >= 0)
            placePill(m_entries[static_cast<std::size_t>(at)]);
    }
    if (event->type() == QEvent::Close) {
        const int index = indexOfWindow(qobject_cast<QMdiSubWindow*>(watched));
        if (index >= 0) {
            event->ignore();
            QPointer<CanvasView> view = canvasAt(index);
            QMetaObject::invokeMethod(
                this,
                [this, view] {
                    if (view)
                        requestCloseTab(indexOf(view));
                },
                Qt::QueuedConnection);
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void DocumentTabs::refreshTitle(const Entry& entry) {
    const Document* doc = entry.view->document();
    if (!doc)
        return;
    QVariant mark;
    if (const CompositeHandle open = openCompositeOf(*doc)) {
        const int name = static_cast<int>(nameOf(doc).size() + (isModified(doc) ? kModifiedMark.size() : 0));
        mark = QVariant::fromValue(DoodleboldStyle::TitleMark{
            .separator = name + static_cast<int>(kTitleSeparator.indexOf(u'›')),
            .start = name + static_cast<int>(kTitleSeparator.size()),
            .length = static_cast<int>(open->name.size()),
            .colour = composite_ink::nameColour(track_labels::colour(open->label)),
        });
    }
    if (entry.window->property(DoodleboldStyle::kTitleMarkProperty) != mark) {
        entry.window->setProperty(DoodleboldStyle::kTitleMarkProperty, mark);
        // The title bar alone: a new label colour changes nothing of the text, which would have it drawn again.
        entry.window->update(0, 0, entry.window->width(), DoodleboldStyle::kTitleBarHeight);
    }
    entry.window->setWindowTitle(windowTitleFor(doc, entry.view->zoom()));
}

void DocumentTabs::refresh(CanvasView* view) {
    const int index = indexOf(view);
    Document* doc = view->document();
    if (index < 0 || !doc)
        return;
    refreshTitle(m_entries[static_cast<std::size_t>(index)]);
    ViewSelector::Item item = m_selector->item(index);
    item.name = nameOf(doc);
    item.zoom = view_text::zoomText(view->zoom());
    item.toolTip = doc->filePath().isEmpty() ? nameOf(doc) : doc->filePath();
    m_selector->setItem(index, std::move(item));
    emit documentTitleChanged();
}

QImage DocumentTabs::iconOf(Document* doc) {
    return canvasPicture(doc, ViewSelector::kIconSize);
}

void DocumentTabs::refreshIcons() {
    for (int i = 0; i < count(); ++i) {
        Document* doc = canvasAt(i)->document();
        if (!doc)
            continue;
        ViewSelector::Item item = m_selector->item(i);
        item.icon = iconOf(doc);
        m_selector->setItem(i, std::move(item));
    }
}

void DocumentTabs::rebuildSelector() {
    std::vector<ViewSelector::Item> items;
    items.reserve(m_entries.size());
    for (const Entry& e : m_entries) {
        ViewSelector::Item item;
        if (Document* doc = e.view->document()) {
            item.name = nameOf(doc);
            item.zoom = view_text::zoomText(e.view->zoom());
            item.toolTip = doc->filePath().isEmpty() ? nameOf(doc) : doc->filePath();
        }
        items.push_back(std::move(item));
    }
    m_selector->setItems(std::move(items));
    m_selector->setCurrent(currentIndex());
    m_iconTimer.start();
}

void DocumentTabs::onWindowActivated(QMdiSubWindow* window) {
    if (window && indexOfWindow(window) < 0)
        return;
    m_selector->setCurrent(indexOfWindow(m_area->currentSubWindow()));
    announceCurrent();
}

void DocumentTabs::announceCurrent() {
    Document* doc = currentDocument();
    if (doc == m_lastCurrent.data())
        return;
    m_lastCurrent = doc;
    emit currentDocumentChanged(doc);
}

}
