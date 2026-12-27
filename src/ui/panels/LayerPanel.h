#pragma once

#include "core/layers/LayerId.h"

#include <QList>
#include <QPoint>
#include <QPointer>
#include <QWidget>

#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

class QAction;
class QCheckBox;
class QLabel;
class QComboBox;
class QMenu;
class QModelIndex;
class QSlider;
class QSpinBox;
class QStackedLayout;
class QToolButton;

namespace doodlebold {

class Document;
class LayerTreeModel;
class LayerItemDelegate;
class LayerTreeView;
class ValueBar;
enum class EditError;
struct LayerNode;
struct LayerProps;

class LayerPanel : public QWidget {
    Q_OBJECT
public:
    explicit LayerPanel(QWidget* parent = nullptr);

    void setDocument(Document* doc);
    Document* document() const { return m_doc.data(); }
    void selectionFromLayer(LayerId id, Qt::KeyboardModifiers mods, bool mask = false);
    // The rows selected in the tree; the current layer is always one of them. View state, never written to the Document.
    const std::vector<LayerId>& selectedLayers() const { return m_selected; }
    // Chooses these rows (layers pasted together); the current layer must be one of them, or it alone stays chosen.
    void selectLayers(const std::vector<LayerId>& ids);
    // While frames are chosen in the timeline (FrameStrip::framesChosen) the current layer's row is greyed, the hover fill in
    // place of the selection's: the keys act on the frames. It stays the layer painted on.
    void setCurrentDimmed(bool dimmed);
    bool currentDimmed() const { return m_currentDimmed; }
    // While several frames are selected (MainWindow::severalFramesSelected) the panel is greyed, and "Multiple frames selected" stands in
    // place of the rows: they would be one frame's, and the Frames menu changes the selected frames.
    void setFramesSelected(bool several);
    bool framesSelected() const { return m_framesSelected; }
    // While the current frame is a composite's block (MainWindow::greyLayersOnBlock) the panel is greyed too, and "Composite selected"
    // stands in place of the rows: its layers are copies, changed only inside the composite. No line above the settings: one that came
    // and went with each step between drawings and blocks would make the panel jump. With several frames selected it says that instead.
    void setOnBlock(bool onBlock);
    // The layer list's right-click menu: these groups of commands (the layer styles', the layer mask's, the menu bar's own) with a
    // separator between, acting on the row clicked, which is made current first as a left click would. The menu of a layer that is text
    // or shows layer styles lists `rasterize` too, as a last group.
    void setRowCommands(const QList<QList<QAction*>>& groups, const QList<QAction*>& rasterize);

signals:
    void editRefused(const QString& message);
    // Other rows are chosen (selectedLayers), whether or not the current layer is another too.
    void layersChosen();
    // The fx mark of the current layer's row was pressed.
    void stylesAsked();

protected:
    // Shift and Ctrl, pressed or let go wherever the keyboard is (the canvas too), and as the pointer over the list finds them.
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void noteChoosingKeys(bool shift, bool ctrl);
    void onLayersChanged();
    void onCurrentLayerChanged();
    void onModelReset();
    void onTreeSelectionChanged(const QModelIndex& current);
    void onTreeRowsSelected();
    void showRowMenu(const QPoint& pos);
    // Layers dragged out of the list, onto New Layer, Duplicate Layer, Clear Layer or Delete Layer (m_dropButtons): the button does what
    // it does to them. Points are in the list's viewport.
    QToolButton* dropButtonAt(const QPoint& pos) const;
    void showDrag();
    void dropOutside(const std::vector<LayerId>& layers, const QPoint& pos);

    bool greyed() const { return m_framesSelected || m_onBlock; }
    void syncGreyed();
    void noteRows();
    void putRowsBack();
    void syncControls();
    void rebuildModes(const LayerNode& layer);
    void selectCurrent(bool reveal);
    void restoreExpansion(const QModelIndex& parent);
    void rememberExpanded(const QModelIndex& folder, bool expanded);

    void editCurrent(const std::function<void(LayerProps&)>& change, int mergeKey = 0);
    void refuse(EditError error);

    QPointer<Document> m_doc;
    LayerTreeModel* m_model = nullptr;
    LayerTreeView* m_view = nullptr;
    LayerItemDelegate* m_delegate = nullptr;
    bool m_currentDimmed = false;
    bool m_framesSelected = false;
    bool m_onBlock = false;
    bool m_shiftHeld = false;  // eventFilter
    bool m_ctrlHeld = false;
    QLabel* m_framesNote = nullptr;  // "Multiple frames selected", shown with m_framesSelected
    QStackedLayout* m_listArea = nullptr;  // m_view, or m_framesNote or m_compositeNote in its place
    QLabel* m_compositeNote = nullptr;
    QWidget* m_controls = nullptr;
    QComboBox* m_modeCombo = nullptr;
    ValueBar* m_opacityBar = nullptr;
    QCheckBox* m_preserveCheck = nullptr;
    QCheckBox* m_clippingCheck = nullptr;
    QCheckBox* m_lockCheck = nullptr;
    QWidget* m_buttons = nullptr;
    QToolButton* m_newLayerButton = nullptr;
    QToolButton* m_newFolderButton = nullptr;
    QToolButton* m_newMaskButton = nullptr;
    QToolButton* m_applyMaskButton = nullptr;
    QToolButton* m_mergeButton = nullptr;
    QToolButton* m_deleteButton = nullptr;
    QList<QToolButton*> m_oneLayerButtons;  // off while several layers are selected
    QList<QToolButton*> m_dropButtons;  // take layers dragged from the list
    bool m_rowsDragged = false;  // showDrag
    QMenu* m_rowMenu = nullptr;
    QList<QList<QAction*>> m_rowCommands;  // setRowCommands
    QList<QAction*> m_rasterizeCommands;
    std::vector<LayerId> m_selected;
    struct Rows {
        std::vector<LayerId> chosen;
        QPoint scroll;  // the scroll bars' values
    };
    Rows m_rowsLeft;  // noteRows
    LayerId m_putBack = kNoLayer;  // putRowsBack: the current layer then, until the document next tells of one

    int m_modesKey = -1;
    int m_dragKey = 0;           // undo merge key of the running opacity slider drag; new for every drag
    bool m_dragging = false;
    bool m_syncing = false;      // selection or expansion is being set from the document, not by the user
    std::unordered_map<LayerId, bool> m_expanded;  // folder expansion: view state, never written to the Document
};

}
