#pragma once

#include "core/document/DocumentState.h"

#include <QColor>
#include <QDialog>
#include <QPoint>
#include <QString>
#include <QStringList>

#include <optional>
#include <vector>

class QButtonGroup;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QRadioButton;
class QSpinBox;
class QGridLayout;

namespace doodlebold {

class ValueBar;

// A layer of a selected frame as Bulk Change matches it: read once as the dialog opens, so typing a pattern never reads the
// frames again, however long the animation.
struct BulkLayer {
    int frame = 0;
    QString name;
    QStringList folders;  // the names of the folders it is in, the outermost first
};
// Every layer, folders left out, of the current track's `frames`.
std::vector<BulkLayer> bulkLayersOf(const DocumentState& s, const std::vector<int>& frames);

// What Bulk Change does, A to Z as the dialog lists them.
enum class BulkChangeKind {
    DeleteLayers,
    DuplicateLayers,
    FillLayers,
    LayerOpacity,
    LayerVisibility,
    TransformLayers
};

// Which layers of the selected frames it does it to.
enum class BulkTarget {
    AllLayers,
    LayersNamed,           // a pattern matching any part of the layer's name
    LayersInFoldersNamed,  // a pattern matching any part of the name of a folder it is in
};

enum class BulkFlip {
    None,
    Horizontal,
    Vertical
};

// The dialog's fields.
struct BulkChange {
    // Percent: a layer at full strength: the opacity bar's most, and where it starts, as a new layer's opacity.
    static constexpr int kFullOpacity = 100;
    // Percent: no scaling, Transform Layers' Scale at first.
    static constexpr double kWholeScale = 100.0;

    BulkChangeKind kind = BulkChangeKind::LayerOpacity;
    BulkTarget target = BulkTarget::AllLayers;
    QString pattern;  // a regular expression, for the two "named" targets
    QColor fill;
    int opacity = kFullOpacity;
    bool visible = true;
    bool duplicateAtTop = false;  // Duplicate Layers: the copies at the top of each frame, rather than each above its layer
    QPoint move;                  // px
    double scale = kWholeScale;   // percent
    double rotate = 0.0;          // degrees, clockwise
    BulkFlip flip = BulkFlip::None;
};

// Frames › Bulk Change …: one change to many layers of the selected frames, those the target matches, around the canvas's centre
// for a transform; the same in every frame. It counts what it would change as the target is typed. The changes themselves are
// still to come: its button is greyed, "Coming soon".
class BulkChangeDialog : public QDialog {
    Q_OBJECT
public:
    // Least and most Scale, percent. Chosen, not measured: 1 % keeps a pixel of a 100 px drawing, and ten times is past what
    // a canvas of a common size (2000 px) can grow to within the largest canvas (kMaxCanvasSide, 16384).
    static constexpr double kLeastScale = 1.0;
    static constexpr double kMostScale = 1000.0;
    // Degrees: Rotate from a half turn one way to a half turn the other, every angle once.
    static constexpr double kHalfTurn = 180.0;

    // `mainColor`: Fill Layers' colour at first. `hasSelection`: whether a fill covers only the selection.
    BulkChangeDialog(std::vector<BulkLayer> layers, int frameCount, const QColor& mainColor, bool hasSelection, QWidget* parent = nullptr);

    BulkChange change() const;
    void setKind(BulkChangeKind kind);
    void setTarget(BulkTarget target, const QString& pattern = {});
    // The layers and frames the target matches; none for a pattern that isn't a regular expression.
    struct Matches {
        int layers = 0;
        int frames = 0;
    };
    std::optional<Matches> matches() const;
    QString countText() const;

private:
    // A row of fields that shows only for its change.
    void addRow(BulkChangeKind kind, const QString& label, QWidget* field);
    void showFill();
    void update();

    struct Row {
        BulkChangeKind kind;
        QWidget* label;  // none for a note across both columns
        QWidget* field;
    };
    std::vector<BulkLayer> m_layers;
    int m_frameCount;
    QColor m_fill;
    std::vector<Row> m_rows;
    QGridLayout* m_form;
    QComboBox* m_kind;
    ValueBar* m_opacity;
    QRadioButton* m_visible;
    QPushButton* m_fillButton;
    QSpinBox* m_moveX;
    QSpinBox* m_moveY;
    QDoubleSpinBox* m_scale;
    QDoubleSpinBox* m_rotate;
    QComboBox* m_flip;
    QRadioButton* m_atTop;
    QComboBox* m_target;
    QLineEdit* m_pattern;
    QLabel* m_patternHint;
    QLabel* m_count;
    QPushButton* m_apply;
};

}
