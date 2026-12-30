#pragma once

#include "core/document/Clipboard.h"
#include "core/document/EditError.h"
#include "core/io/PluginLoader.h"
#include "core/layers/CanvasBackground.h"
#include "core/layers/LayerId.h"
#include "core/layers/LayerStyles.h"
#include "core/options/KeyTable.h"
#include "core/selection/SelectionMask.h"
#include "core/transform/Resample.h"

#include <QHash>
#include <QMainWindow>
#include <QPointer>

#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

class QAction;
class QDockWidget;
class QDragEnterEvent;
class QDropEvent;
class QLabel;
class QMenu;

namespace doodlebold {

class BrushResourceLibrary;
class UndoDisk;
class FrameStore;
class ColorAssets;
class ColumnDivider;
class ColorAssetsStore;
class ColorPanel;

namespace animation_ops {
struct FrameCell;
}

namespace menu {
struct Entry;
struct KeyCommand;
}

class CanvasView;
class AppOptions;
class Document;
class DocumentTabs;
class UsageMeters;
class FileController;
class LayerPanel;
class NavigatorPanel;
class QuickBar;
class CrashReportDialog;
class RecoveryController;
class ToastStack;
class MemoryNotice;
class UpdateNotice;
class TabletStats;
class ToolBox;
class ToolBoxStore;
class ToolPanel;
class TimelapseController;
class EffectController;
class AnimationController;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(QWidget* parent = nullptr);
    ~MainWindow() override;

    DocumentTabs* tabs() const { return m_tabs; }
    ToolBox* tools() const { return m_tools; }

    FileController* files() const { return m_files; }
    QuickBar* quickBar() const { return m_quickBar; }
    AppOptions* options() const { return m_options; }
    EffectController* effects() const { return m_effects; }
    AnimationController* animation() const { return m_animation; }
    RecoveryController* recovery() const { return m_recovery; }
    UndoDisk* undoDisk() const { return m_undoDisk.get(); }
    FrameStore* frameStore() const { return m_frameStore.get(); }

    // The action of a menu entry or key command by its id in MenuSpec ("file.new", "tool.pencil"); null if there is no
    // such command.
    QAction* command(const QString& id) const { return m_actions.value(id); }
    // A plugin filter's command id, the same from run to run: "effects.plugin.<plugin's name>.<filter's id>", the two
    // percent-encoded. No two loaded filters share one: the loader skips a second filter of one plugin name and id.
    static QString filterCommandId(const PluginFilter& filter);
    int outerGap() const;

    bool startReplay(Document* doc);
    void endReplay();
    bool isReplaying() const { return !m_replayDoc.isNull(); }

    void setCanvasBackground(BackgroundMode mode);

    // Once the window shows: unless Options › View turned it off, the once-a-day check that speaks only of a newer release.
    void checkForUpdatesAtStart();

    // Before the user's session ends (a shutdown, a sign-out): asks about unsaved canvases as closing the window does, where the
    // system lets it ask. False keeps the session going.
    bool readyForSessionEnd(bool mayAsk);

public slots:
    void newDocument();
    void openFiles(const QStringList& paths);
    void showTabletDiagnostics();
    void showAbout();
    CrashReportDialog* showCrashReport(const QString& report, bool afterCrash);
    // The canvases a run that didn't close left recovery copies of, if there are any.
    void offerRecovery();
    // At start: the last run's crash report if it crashed, then the questions about plugins (askAboutPlugins), then the canvases
    // to recover, one after the other so that no dialog covers another.
    void showStartDialogs(const QString& crashReport);
    // The plugins the start found (main.cpp), for the questions at start and Options › Plugins; `startedWithout` when the user
    // started without them (Shift held, or --no-plugins).
    void setPlugins(io::PluginLoadReport plugins, bool startedWithout);
    // The settings key for a size in the layout (the window's geometry, the panels' state, the navigator's and the timeline's
    // heights) at the UI size this run draws at: each UI size keeps a layout of its own. At 100 % it is `key` itself, where
    // layouts were kept before, so those belong to 100 %; at another size it is in a group named for that size.
    static QString layoutKey(const QString& key);

protected:
    void closeEvent(QCloseEvent* e) override;
    void dragEnterEvent(QDragEnterEvent* e) override;
    void dropEvent(QDropEvent* e) override;
    void changeEvent(QEvent* e) override;
    void resizeEvent(QResizeEvent* e) override;
    bool eventFilter(QObject* watched, QEvent* e) override;

private:
    enum class Enable {
        Always,
        Document,
        Selection,
        SelectionOrFrames,  // or frames chosen in the timeline (FrameStrip::framesChosen)
        Copy,               // SelectionOrFrames, or a layer mask as the target: Edit › Copy takes the whole mask
        CanUndo,
        CanRedo,
        Paste,
        PasteOrFrames,
        Clipboard,
        SeveralLayers,
        Deletable,
        Recording,
        SeveralFrames,
        LayerMask,   // the current layer or folder has a mask
        CopiedMask,  // a mask has been copied (MainWindow::m_maskClip)
        LayerStyles,        // the current layer or folder shows a layer style
        ChosenLayerStyles,  // one of the layers chosen in the Layers panel does
        CopiedStyles        // layer styles have been copied (MainWindow::m_stylesClip)
    };
    struct Binding {
        std::function<void()> run;
        std::function<void(bool)> toggled;
        Enable enable = Enable::Document;
        bool checkedAtStart = false;
        bool movesOnlyView = false;  // CanvasView::markMovesOnlyView
    };

    void buildMenus();
    void registerFileCommands();
    void registerEditCommands();
    void registerCanvasCommands();
    void registerLayerCommands();
    void registerEffectCommands();
    void showFilterMenus();
    QString filterMenuTitle(const PluginFilter& filter) const;
    void registerSelectionCommands();
    void registerViewCommands();
    void registerWindowCommands();
    void registerOtherCommands();
    void registerKeyCommands();
    // Options › Keys (MainWindowKeys.cpp): the user's keys for commands and tray tools.
    void bindKeys();
    KeyTable keyTable() const;
    void applyKeyTable(const KeyTable& table);
    void rebuildTrayKeys();
    // The timeline and the animation commands (MainWindowAnimation.cpp).
    void buildTimeline();
    void registerAnimationCommands();
    // Space plays and stops the timeline wherever the keyboard is, but for the canvas (it pans), a timelapse replay (it pauses)
    // and a field being typed in.
    bool playsOnSpace(QObject* watched, QEvent* e);
    // The canvas while several frames are selected: a press there selects its frame alone; its keys that change one layer or
    // the selection do nothing. True: the event is used up.
    bool canvasWithSeveralFrames(QObject* watched, QEvent* e);
    // Duplicate Layer's key while several frames are selected and it is greyed: the frames are duplicated. True: used up.
    bool duplicatesFrames(QObject* watched, QEvent* e);
    void setTimelineShown(bool shown);
    // Delete deletes the timeline's selection instead of clearing the layer while the timeline holds it (FrameStrip::selectionActive).
    bool deleteInTimeline();
    bool framesChosenInTimeline() const;
    // Several frames selected (MainWindowFrames.cpp): more than one of the current track's frames selected in the timeline, and
    // the timeline used last (FrameStrip::framesChosen). The Layer menu is then Frames, and its commands and Effects' change
    // every selected frame.
    bool severalFramesSelected() const;
    int selectedFrameCount() const;
    std::vector<animation_ops::FrameCell> selectedCells() const;  // the timeline's, of every track
    // The menus as the frames make them: Canvas's whole-canvas commands say they change all frames of an animation; with several
    // frames selected, Layer is named Frames with the commands that make one layer greyed, Frames' and Effects' commands say
    // they change the selected frames, and Selection is disabled. Run at the end of updateCommandStates.
    void updateFrameMenus();
    // The Layers panel greyed while the current frame is a composite's block. While it plays the panel stays as it was when Play was
    // pressed, rather than flicker as blocks and drawings pass.
    void greyLayersOnBlock();
    QMenu* topMenu(const QString& name) const;
    // Frames › Bulk Change …: one change to many layers of the selected frames.
    void showBulkChange();
    // A Frames or Effects command run on the selected frames, after asking; false when `id` isn't one or fewer than two frames are
    // selected, and the command runs as ever. Clear from the Delete key isn't one: the key deletes the selected frames.
    bool runOnSelectedFrames(const QString& id);
    // The question before a Frames command changes the selected `frames`, as approved: "Change 4 selected frames?", which frames
    // `command` changes, those passed by for lacking the layer named `name`, and that one undo takes it back; Clear's red. True to
    // go on.
    bool confirmOnFrames(const QString& command, const std::vector<animation_ops::FrameCell>& frames,
                         const std::vector<animation_ops::FrameCell>& passedBy, const QString& name, bool clear);
    void watchLayerMenu();
    void updateFrameStatus();
    void bind(const QString& id, std::function<void()> run, Enable enable = Enable::Document);
    void bindView(const QString& id, std::function<void(CanvasView*)> move);
    void bindCheck(const QString& id, bool checked, std::function<void(bool)> toggled, Enable enable = Enable::Always);
    QAction* actionFor(std::string_view id);
    bool populate(const menu::Entry& entry, QMenu* menu);
    bool isEnabled(Enable e) const;
    void updateCommandStates();
    // Whether the system clipboard holds a picture, asked when it says it changed rather than whenever a command's state is
    // checked: asking costs a few ms a time, and a stroke's undo step checks them all.
    void noteClipboard();
    void setReplayState(bool replaying);
    void watchDocument(Document* doc);

    void rebuildRecentMenu(QMenu* menu);
    void rebuildViewList(QMenu* viewMenu);
    void updateBackgroundMenu();
    void specifyBackgroundColor();
    void applyOptions();
    // Where Edit › Options… opens: its first page, Performance › Memory, or Keys at the row `keysRow` with its Key field listening.
    enum class OptionsAt {
        Start,
        Memory,
        Keys
    };
    void showOptions(OptionsAt at = OptionsAt::Start, const QString& keysRow = {});
    void startFrameStore();
    void buildMemoryNotice();
    void applyPanelVisibility();
    void bindColorPanel();
    void fitColorDock();
    void setColorDockHeight(int height);
    void arrangeDocks();
    // Window > Reset Panel Layout: the four panels shown and docked as Doodlebold first starts, at their first sizes.
    void resetPanelLayout();
    // The cards at the window's edges, the menu bar and the status bar get an extra edge gap, so that the gap there equals
    // the gap between two cards (outerGap()); the canvas area gets the same through its margins.
    void scheduleCardEdges();
    void syncCardEdges();
    // Two panel columns side by side leave a gap that sets the width of the column at the window's edge: the other one
    // keeps its width and the canvas gives or takes the room. Qt's own separator there only trades width between the two
    // columns, which are usually both at their least, so it would not move.
    struct ColumnDrag {
        QDockWidget* edge = nullptr;
        QDockWidget* inner = nullptr;
        int edgeWidth = 0, innerWidth = 0, least = 0, most = 0;
        int direction = 1;  // what moving right does to the edge column's width
    };
    std::pair<QDockWidget*, QDockWidget*> sideBySideColumns() const;
    void placeColumnDivider();
    void startColumnDrag();
    void dragColumnDivider(int dx);
    // A panel column dragged below a share of its least width (the gap between the columns, or Qt's line at the canvas) or
    // whose card's ‹ is clicked collapses whole: each card its own bar (PanelCard::setCollapsed). A bar's › opens the column
    // at the width it had. A column is named by its top dock, the navigator's or the colour's.
    QDockWidget* columnTop(QDockWidget* d) const;
    std::vector<QDockWidget*> columnDocks(QDockWidget* top) const;
    QDockWidget* shownDockOf(QDockWidget* top) const;
    bool columnCollapsed(QDockWidget* top) const;
    int columnLeastWidth(QDockWidget* top) const;
    void collapseColumn(QDockWidget* top, int openWidth);
    void openColumn(QDockWidget* top);
    void openAllColumns();
    // Qt's line between a column and the canvas: a press on it starts a drag that collapses the column below its share.
    struct CanvasEdgeDrag {
        QDockWidget* top = nullptr;
        int width = 0, least = 0, pressX = 0;
        int direction = 1;  // what moving right does to the column's width
    };
    QDockWidget* columnAtCanvasEdge(const QPoint& pos, int* direction) const;
    void followCanvasEdgeDrag(QEvent* e);
    // Whether a point is on the gap between two panels of a column that neither panel's height lets move, such as under the
    // Color card with only its circle. Qt gives every gap a resize cursor and a drag; these get neither.
    bool isStuckPanelGap(const QPoint& pos) const;
    // The navigator keeps the height it was given (by the first arrangement, a drag of the line under it or the saved layout)
    // when its column grows or shrinks: the layers take the difference. Qt would share it out among both in proportion, so
    // a column briefly shorter as the window first opens gave a remembered navigator back taller than it was left.
    bool navigatorAboveLayers() const;
    void keepNavigatorHeight();
    void addDocument(Document* doc, bool restoreView);
    void setUpView(CanvasView* view, bool restoreView);
    void updateTitle();
    void buildPanels();
    void copyOrCut(bool cut, bool bounds = false);
    void canvasFromClipboard();
    void paste(bool keepSelection);
    // Copy Layer Mask keeps the current layer's mask and marks the system clipboard with it, so the latest copy decides what
    // Edit › Paste pastes (maskCopiedLast); Paste Layer Mask gives the kept mask to the current layer.
    void copyLayerMask();
    void pasteLayerMask();
    bool maskCopiedLast() const;
    void applyTurn(transform::Turn turn);
    void showLayerStyles();
    void showGrowDialog(bool dilate);
    void populateQuickBar();
    void placeQuickBar();
    // Shows why an edit was refused. "Nothing to change" is not worth a message.
    template <typename T> void report(const EditResult<T>& result) {
        if (!result && result.error() != EditError::NoChange)
            showRefusal(result.error());
    }
    void showRefusal(EditError error);
    void applyCanvasOptions(CanvasView* view);
    void settleStrokesBefore(QObject* watched, QEvent* e);
    bool worksWhileAStrokePaints(const QWidget* widget) const;
    void showError(const QString& text);
    void refusePainting(EditError why);
    // Played without its sound: the message offers to set FFmpeg up.
    void offerSoundSetUp();
    // A plugin the last crash was in waits for the user's say; one not seen before (or changed) is offered.
    void askAboutPlugins();
    void withCanvas(const std::function<void(CanvasView*)>& f);
    void withLayer(const std::function<void(Document*, LayerId)>& f);
    void onCurrentDocumentChanged();
    void syncViewChecks();
    void saveLayout();
    void restoreLayout();

    TabletStats* m_stats;
    ToolBox* m_tools;
    DocumentTabs* m_tabs;
    ToastStack* m_toasts = nullptr;
    io::PluginLoadReport m_plugins;
    // The loaded plugins' filters in Effects (showFilterMenus): the separator over them, a submenu for each plugin, and their commands.
    QAction* m_filterSeparator = nullptr;
    std::vector<QMenu*> m_filterMenus;
    QStringList m_filterCommands;
    bool m_startedWithoutPlugins = false;
    FileController* m_files = nullptr;
    AppOptions* m_options = nullptr;
    RecoveryController* m_recovery = nullptr;
    // The undo steps kept on disk, in AppOptions::undoFolder(). The canvases' steps share it, so it goes with the last of them.
    std::shared_ptr<UndoDisk> m_undoDisk;
    // The animation frames kept out of memory (AppOptions::frameStoreRoot), as the frames' handles share it. Its folder is the
    // one chosen when the program started.
    std::shared_ptr<FrameStore> m_frameStore;
    MemoryNotice* m_memoryNotice = nullptr;
    UpdateNotice* m_updateNotice = nullptr;
    QHash<QString, Binding> m_bindings;
    QHash<QString, QAction*> m_actions;
    std::vector<QAction*> m_trayKeyActions;  // one for each tray tool with a key
    std::vector<QMetaObject::Connection> m_documentConnections;
    std::vector<QAction*> m_viewListActions;
    struct Panel {
        QString id;
        QWidget* widget;
        bool shownAtStart = true;
    };
    std::vector<Panel> m_panels;
    bool m_cardEdgesPending = false;
    QDockWidget* m_navigatorDock = nullptr;
    QDockWidget* m_colorDock = nullptr;
    QHash<int, std::vector<QSize>> m_colorLayouts;
    std::vector<QSize> dockSizes() const;
    void setDockSizes(const std::vector<QSize>& sizes);
    int m_colorViews = -1;
    int colorViewsShown() const;
    bool m_docksArranged = false;
    int m_arrangement = 0;  // an arrangement's second pass is dropped once a later one or a restored layout has replaced it
    ColumnDivider* m_columnDivider = nullptr;
    ColumnDrag m_columnDrag;
    CanvasEdgeDrag m_canvasEdgeDrag;
    QHash<QDockWidget*, int> m_openWidths;  // a collapsed column's width when open, by its top dock
    int m_navigatorHeight = 0;  // what keepNavigatorHeight gives the navigator; 0 until there is one
    bool m_panelLineHeld = false;  // a press on the window (a line between panels) not released yet: the user is resizing
    QDockWidget* m_toolsDock = nullptr;
    QDockWidget* m_layersDock = nullptr;
    LayerPanel* m_layers = nullptr;
    NavigatorPanel* m_navigator = nullptr;
    ToolPanel* m_toolPanel = nullptr;
    ToolBoxStore* m_toolStore = nullptr;
    BrushResourceLibrary* m_brushResources = nullptr;
    TimelapseController* m_timelapse = nullptr;
    EffectController* m_effects = nullptr;
    AnimationController* m_animation = nullptr;
    QLabel* m_frameStatus = nullptr;
    // The entry the Layer menu closed on, until the events of that click are handled: Clear chosen there clears the selected
    // frames, where the Delete key, the same command, deletes them.
    QPointer<QAction> m_layerMenuPick;
    // The counts the menus' notes were last written for (updateFrameMenus): every frame of an animation (0 for a picture) and the
    // frames selected (0 for one). None after the keys or the plugins' commands were set again.
    std::optional<std::pair<int, int>> m_menuNotes;
    QPointer<Document> m_replayDoc;
    ColorAssets* m_colorAssets = nullptr;
    ColorAssetsStore* m_colorStore = nullptr;
    ColorPanel* m_colorPanel = nullptr;
    QuickBar* m_quickBar = nullptr;
    std::optional<ClipboardImage> m_clip;
    bool m_clipboardHasImage = false;
    // What the current canvas's undo stack last said, so its signals, sent at every undo step, update the commands only on a change.
    bool m_canUndo = false;
    bool m_canRedo = false;
    QByteArray m_clipTag;  // marks our copy on the system clipboard (this process, this copy)
    std::optional<SelectionMask> m_maskClip;  // the mask Copy Layer Mask kept, until another is copied
    // The styles Copy Layer Styles kept, until others are copied. Not on the system clipboard, where they would take the place of a
    // picture or mask copied for Edit › Paste.
    LayerStylesRef m_stylesClip;
    QByteArray m_maskClipTag;  // marks that copy on the system clipboard, as m_clipTag does a picture's
    bool m_clipboardHasMask = false;  // maskCopiedLast, noted as m_clipboardHasImage is
    QString m_title;
    UsageMeters* m_usage = nullptr;
};

}
