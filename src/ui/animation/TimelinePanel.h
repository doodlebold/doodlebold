#pragma once

#include <QPointer>
#include <QWidget>

#include <QList>
#include <QStringList>

#include <functional>
#include <optional>

#include <vector>

class QAbstractButton;
class QBoxLayout;
class QGridLayout;
class QAction;
class QLabel;
class QMenu;
class QPushButton;
class QScrollArea;
class QSlider;
class QSpinBox;
class QDoubleSpinBox;
class QHBoxLayout;
class QToolButton;
class QWidgetAction;
class QWheelEvent;

namespace doodlebold {

class CompositeTag;
class Document;
class FrameStrip;
class TimeRuler;
class TrackHeaders;
class FoldedTrackHeaders;

// The timeline under the canvases: it shows the current canvas's frames.
// - Top, left to right: the Timeline menu (Hide Timeline, Keep Only This Frame), undo and redo, the Frame menu (Add Frame,
//   Add Multiple, Duplicate, Repeat, Hold, and Delete apart at its foot), Play (its menu: Loop and Play's speed); on the right Export,
//   + Add (+ Sound, + Video) and ⋯ (the onion skin, its strength and settings, Show Time, the tracks' Height, Fit).
// - The track headers' bar (eye, lock, duplicate and delete for the current track) beside the ruler (TimeRuler); the track
//   headers (TrackHeaders) beside the lanes (FrameStrip); + Add Track under the headers.
// - Bottom: first, previous, play, next and last; the frame rate, the play range's Start and End and its duration (a click on
//   it shows frames or time), folded behind one button in a timeline too narrow for them; on the right the zoom with − and +,
//   and a toggle that makes the timeline as tall as the window allows. Where the playhead is shows on the ruler's chip.
// Ctrl+wheel over the lanes zooms, Ctrl+Shift+wheel changes the tracks' height. The buttons and menu items ask for commands
// by signal; AnimationController carries them out.
class TimelinePanel : public QWidget {
    Q_OBJECT
public:
    explicit TimelinePanel(QWidget* parent = nullptr);

    void setDocument(Document* doc);
    Document* document() const { return m_doc.data(); }
    FrameStrip* strip() const { return m_strip; }
    TrackHeaders* headers() const { return m_headers; }
    FoldedTrackHeaders* foldedHeaders() const { return m_folded; }
    // In a timeline too narrow for the track headers, they are folded to a strip; » opens them over the lanes.
    bool headersFolded() const { return m_headersFolded; }
    bool headersOpenOverLanes() const;
    void openHeadersOverLanes(bool open);
    TimeRuler* ruler() const { return m_ruler; }
    std::vector<int> selectedFrames() const;
    void setPlaying(bool playing);

    // A button, or an item of one of the toolbars' menus, by its object name; nullptr if there is none.
    QAbstractButton* button(const QString& objectName) const;
    QAction* action(const QString& objectName) const;
    // Frames ("12f") or time ("0.50s") on the ruler, the frames' labels and the play range; kept in the settings.
    void setShowTime(bool asTime);
    bool showsTime() const;
    // The Composites button, and whether the popup it opens is showing.
    QToolButton* compositesButton() const { return m_composites; }
    void setCompositesShown(bool shown);
    // Whether To Composite can: on ordinary frames, in the timeline.
    bool canMakeComposite() const;
    void askCompositeName(int id);  // Rename …
    // Custom …'s question; tests answer it without a dialog.
    std::function<std::optional<double>(double now)> askSpeed;

signals:
    void onionSettingsRequested();
    void addFramesRequested();  // Add Multiple …
    void previousRequested();
    void nextRequested();
    void playRequested();
    void newFrameRequested();
    void makeCompositeRequested();
    void openCompositeRequested(int composite, int beat);
    void closeCompositeRequested();  // ← Timeline, while one is open
    void openColourChanged(const QColor& colour);  // the open composite's; an invalid one when none is open any more
    void breakApartRequested(int block);  // on the current track
    void compositeColourRequested(const std::vector<int>& ids, int which);  // colour_menu's
    void trackColourRequested(int track, int which);
    void compositesToggled(bool shown);  // the Composites button
    void duplicateRequested();
    void repeatRequested();  // Repeat …
    void holdSetRequested(int hold);
    void holdAlwaysRequested(bool always);  // on the current track's last frame, the one chosen
    void loopRequested(bool loop);
    void deleteRequested();
    void addSoundRequested();
    void addVideoRequested();
    void firstRequested();
    void lastRequested();
    void exportRequested();
    void hideRequested();
    void keepOnlyRequested();
    void duplicateTrackRequested(int track);
    // The maximise toggle: the timeline as tall as the window allows, or back to its height.
    void maximizeToggled(bool maximized);
    void removeSoundRequested(int id);
    void removeSoundsRequested(const std::vector<int>& ids);
    void addTrackRequested();
    void deleteTrackRequested(int track);
    void clearTrackRequested(int track);
    void trackHiddenRequested(int track, bool hidden);
    void trackLockedRequested(int track, bool locked);
    void clearFramesRequested();
    void soundEndRequested(int id, double seconds);
    void soundStartRequested(int id, double seconds);
    void selectionChanged();
    void refused(const QString& why);

protected:
    void resizeEvent(QResizeEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    QToolButton* makeToolButton(const QString& text, const char* name, const QString& tip);
    QAction* makeAction(QMenu* menu, const QString& text, const char* name);
    QAction* makeSwitch(QMenu* menu, const QString& text, const char* name, const QString& tip);
    QSlider* makeHeight();
    void setSpeed(double speed);
    void syncSwitches();
    QWidget* makeTopBar();
    QWidget* makeTimelineMenu();
    void addOpenComposite(QHBoxLayout* row);
    QWidget* makeFrameMenu();
    QWidget* makePlayButton();
    void addSpeeds(QMenu* menu);
    void setRate(double fps);
    QWidget* makeAddMenu();
    QWidget* makeMoreMenu();
    QWidget* makeTrackBar();
    QWidget* makeBottomBar();
    QWidget* makeTransport();
    QWidget* makeRange();
    // The rate's field, Start's, End's and the Duration, as one set: the bar's, or the folded button's menu's.
    struct RangeFields {
        QDoubleSpinBox* rate = nullptr;
        QSpinBox* start = nullptr;
        QSpinBox* end = nullptr;
        QLabel* duration = nullptr;
    };
    RangeFields makeRangeFields(QWidget* parent, const QStringList& names);
    void fillRangeFields(const RangeFields& fields, bool inBar);
    void foldRange(bool folded);
    void fitBottomBar(bool compact);
    QWidget* makeZoom();
    QWidget* sliderRow(const QString& label, QSlider* slider);
    static double wheelNotches(const QWheelEvent* event);
    bool zoomByWheel(QObject* over, QWheelEvent* event);
    void toggleCollapsed(int track);
    bool scrollLanes(QObject* over, QWheelEvent* event);
    QPushButton* makeButton(const QString& text, const char* name, const QString& tip);
    void syncButtons();
    void syncTopBar();
    void fitTopBar();
    void syncTrackBar();
    void goToTrack(int track);
    void stepFrame(int step);
    void foldHeaders(bool folded);
    void placeHeadersOverLanes();
    bool closesHeadersOverLanes(QObject* watched, QEvent* event);
    void syncRange();
    void setPlayRange(int start, int end);
    void showFrameMenu(int frame, const QPoint& globalPos);
    void showBlockMenu(int block, const QPoint& globalPos);
    void showSoundMenu(int id, const QPoint& globalPos);
    void showTrackMenu(int track, const QPoint& globalPos);
    QWidgetAction* trackOpacityRow(QMenu* menu, int track);
    void askTrackName(int track);
    template <typename T> void report(const T& result);
    void askHold();
    bool holdAlwaysOffered() const;
    QAction* addHoldAlways(QMenu* menu);

    QPointer<Document> m_doc;
    FrameStrip* m_strip;
    TrackHeaders* m_headers;
    FoldedTrackHeaders* m_folded;
    QToolButton* m_unfold = nullptr;  // » over the folded headers
    QObject* m_headersCloser = nullptr;  // on the application while they are open over the lanes
    QGridLayout* m_lanes = nullptr;
    bool m_headersFolded = false;
    TimeRuler* m_ruler = nullptr;
    QScrollArea* m_scroll;
    QToolButton* m_undo = nullptr;
    QToolButton* m_redo = nullptr;
    QWidget* m_title = nullptr;      // the Timeline menu; while a composite is open, these in its place:
    QToolButton* m_back = nullptr;   // ← Timeline,
    CompositeTag* m_openName = nullptr;  // the composite's name on its colour
    QLabel* m_openUses = nullptr;    // and how often the timeline uses it
    QToolButton* m_composites = nullptr;
    QWidget* m_export = nullptr;     // these two are the timeline's own: hidden while a composite is open
    QWidget* m_add = nullptr;
    QToolButton* m_play = nullptr;  // the top bar's Play, with its menu
    QToolButton* m_playBottom = nullptr;
    QAction* m_duplicate = nullptr;
    QAction* m_repeat = nullptr;
    QAction* m_makeComposite = nullptr;
    QAction* m_holdFrame = nullptr;
    QAction* m_holdAlways = nullptr;
    QAction* m_delete = nullptr;
    QAction* m_loop = nullptr;
    QAction* m_onion = nullptr;
    QAction* m_addVideo = nullptr;
    QList<QAction*> m_speeds;
    QAction* m_customSpeed = nullptr;
    QList<QAction*> m_switches;  // the menus' switch items (makeSwitch)
    QAction* m_showTime = nullptr;
    QSlider* m_onionStrength = nullptr;
    QSlider* m_laneHeight = nullptr;
    QSlider* m_zoom = nullptr;
    QWidget* m_side = nullptr;  // + Add Track
    QBoxLayout* m_bottomRows = nullptr;  // the bottom bar: its halves side by side, or one over the other
    QWidget* m_bottomLeft = nullptr;
    QWidget* m_bottomRight = nullptr;
    QList<QWidget*> m_secondary;  // hidden in a narrow timeline (resizeEvent)
    QWidget* m_trackBar = nullptr;
    QToolButton* m_trackEye = nullptr;
    QToolButton* m_trackLock = nullptr;
    QToolButton* m_trackDuplicate = nullptr;
    QToolButton* m_trackDelete = nullptr;
    QDoubleSpinBox* m_rate = nullptr;  // the bar's fields (m_barRange's)
    QSpinBox* m_rangeStart = nullptr;
    QSpinBox* m_rangeEnd = nullptr;
    QLabel* m_duration = nullptr;
    // In a timeline too narrow for the bottom bar's one row, the rate and the play range fold behind one button that shows them
    // (mock 1). Its menu has fields of its own, beside their names: the bar keeps its fields, hidden, so the row with them in it
    // can always be measured.
    RangeFields m_barRange;
    RangeFields m_menuRange;
    QWidget* m_rangeBox = nullptr;  // the bar's fields
    QToolButton* m_rangeButton = nullptr;
    bool m_rangeFolded = false;
    QWidget* m_transport = nullptr;  // the bottom bar's other parts, for its width (fitBottomBar)
    QWidget* m_zoomBox = nullptr;
    QWidget* m_maximize = nullptr;
    int m_volumeKey = 0;  // while a sound track's volume is dragged
};

}
