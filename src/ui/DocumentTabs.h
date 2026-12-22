#pragma once

#include "ui/timelapse/RecordingPill.h"
#include "ui/timelapse/TimelapseReplayView.h"
#include "ui/Theme.h"

#include <QImage>
#include <QPoint>
#include <QPointer>
#include <QTimer>
#include <QWidget>

#include <functional>
#include <vector>

class QLabel;
class QMdiArea;
class QSplitter;
class QMdiSubWindow;

namespace doodlebold {

class TimelineTitleButtons;
class CanvasView;
class CompositePill;
class Document;
class TabletStats;
class ViewSelector;

class DocumentTabs : public QWidget {
    Q_OBJECT
public:
    static constexpr Theme::Px kCascadeStep{26};  // component metric
    // A canvas window is never smaller than its title bar with the title, its buttons and a little canvas.
    static constexpr Theme::Px kMinimumTitleWidth{100};  // component metric: a canvas title's least width
    static constexpr Theme::Px kMinimumCanvasHeight{60};  // component metric: a canvas window's least height
    static constexpr Theme::Px kDefaultTimelineHeight{300};  // component metric: the timeline's height before one is saved
    static QSize minimumWindowSize();

    DocumentTabs(TabletStats* stats, QWidget* parent = nullptr);
    ~DocumentTabs() override;

    // The gap between each side of the area and a canvas card (the frame's invisible margin counts: the card is drawn
    // `frameMargin()` px inside its window), so that the card lines up with the panels' cards. A side gap narrower than that
    // margin tucks the rest of it under the area's edge. The timeline's card keeps the same sides as the canvas card, and over it
    // the canvas card's bottom margin is tucked away, so the two cards are one workspace gap apart with the handle's grip in it.
    void setOuterGap(const QMargins& gap);

    CanvasView* addDocument(Document* doc);

    int count() const { return static_cast<int>(m_entries.size()); }
    int currentIndex() const;
    void setCurrentIndex(int index);
    int indexOf(const CanvasView* view) const;
    CanvasView* canvasAt(int index) const;
    QMdiSubWindow* windowAt(int index) const;
    CanvasView* currentCanvas() const;
    Document* currentDocument() const;
    QMdiArea* area() const { return m_area; }
    ViewSelector* viewSelector() const { return m_selector; }

    enum class UnsavedChoice {
        Save,
        Discard,
        Cancel
    };
    // Without a handler Save is refused.
    using SaveHandler = std::function<bool(Document*)>;
    void setSaveHandler(SaveHandler handler) { m_save = std::move(handler); }

    bool requestCloseTab(int index);
    bool requestCloseAll();
    void selectNextTab();
    void selectPreviousTab();

    RecordingPill* pillOf(const Document* doc) const;
    CompositePill* compositePillOf(const Document* doc) const;
    TimelineTitleButtons* timelineButtonsOf(const Document* doc) const;
    // The timeline, under the canvases and above the view selector, with a handle between them to make it taller or shorter;
    // shown or hidden by setTimelineShown (for the current canvas).
    void setTimelinePanel(QWidget* panel);
    QWidget* timelinePanel() const { return m_timelinePanel; }
    void setTimelineShown(bool shown);
    int timelineHeight() const;
    void setTimelineHeight(int height);
    bool timelineShown() const { return m_timelineShown; }
    enum class TimelineCommand {
        Toggle,
        Previous,
        Next
    };

    TimelapseReplayView* showReplay(Document* doc, std::shared_ptr<const Timelapse> recording);
    void endReplay(Document* doc);
    TimelapseReplayView* replayOf(const Document* doc) const;
    QLabel* badgeOf(const Document* doc) const;

    static QString windowTitleFor(const Document* doc, double zoom);
    static QString nameOf(const Document* doc);
    static bool isModified(const Document* doc);
    // The canvas's picture as its tab's icon.
    static QImage iconOf(Document* doc);
    static QString titleTextOf(const Document* doc);

signals:
    void currentDocumentChanged(doodlebold::Document* doc);
    void recordingCommand(doodlebold::Document* doc, doodlebold::RecordingPill::Command command);
    void timelineCommand(doodlebold::Document* doc, doodlebold::DocumentTabs::TimelineCommand command);
    // From the pill over a canvas, which is the current one by then.
    void openCompositeRequested(int composite, int beat);
    void closeCompositeRequested();
    void timelineResized(int height);  // by its handle
    void documentTitleChanged();

protected:
    // Asks what to do with a modified document. Virtual so tests can answer without a dialog.
    virtual UnsavedChoice askUnsaved(const Document* doc);
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void placeCanvasArea();

    struct Entry {
        CanvasView* view = nullptr;
        QMdiSubWindow* window = nullptr;
        RecordingPill* pill = nullptr;
        QPointer<TimelapseReplayView> replay{};
        QLabel* badge = nullptr;
        TimelineTitleButtons* timeline = nullptr;
        CompositePill* composite = nullptr;  // over the canvas
    };

    void addView(CanvasView* view, const QSize& canvas, Document* recorded);
    void watchDocument(CanvasView* view, Document* doc);
    Entry* entryOf(const CanvasView* view);
    const Entry* entryOf(const CanvasView* view) const;
    void updateHeader(Entry& entry);
    void placePill(const Entry& entry);
    void placeReplay(const Entry& entry);
    void addCompositePill(Entry& entry, Document* doc);
    void placeCompositePill(const Entry& entry);
    void refreshTitle(const Entry& entry);
    void announceCurrent();
    void refresh(CanvasView* view);
    void refreshIcons();
    void rebuildSelector();
    void onWindowActivated(QMdiSubWindow* window);
    void place(QMdiSubWindow* window, const QSize& canvas);
    void keepInside(QMdiSubWindow* window);
    int indexOfWindow(const QMdiSubWindow* window) const;
    void giveBackAfterClosing();

    TabletStats* m_stats;
    QMdiArea* m_area;
    ViewSelector* m_selector;
    std::vector<Entry> m_entries;
    SaveHandler m_save;
    QPointer<Document> m_lastCurrent;
    QPoint m_cascade{-1, -1};
    bool m_maximized = true;
    QTimer m_iconTimer;
    QWidget* m_timelinePanel = nullptr;
    QSplitter* m_timelineSplitter = nullptr;
    int m_timelineHeight = kDefaultTimelineHeight;
    // Inside requestCloseAll, which gives the freed memory back once for all the canvases it closed, not once each.
    bool m_closingAll = false;
    bool m_closedAny = false;
    bool m_timelineShown = false;
    QMargins m_outerGap;
};

}
