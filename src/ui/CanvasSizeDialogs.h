#pragma once

#include "core/document/DocumentState.h"
#include "core/document/EditError.h"
#include "core/layers/CanvasBackground.h"
#include "core/transform/Resample.h"

#include <QDialog>
#include <QImage>
#include <QSize>

#include <array>
#include <functional>
#include <optional>

class QCheckBox;
class QComboBox;
class QGridLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QToolButton;

namespace doodlebold {

class Document;
class PointingTip;
class PreviewBox;

// What the dialogs' previews show, made once when a dialog opens: never from the whole canvas on each change.
struct CanvasPicture {
    QImage thumbnail;   // the composited picture, small
    QImage centre;      // its middle at full size, for Image Size's sample of the resampling
    // What shows where the layers are empty, as the Background setting has it, with the current canvas's squares: the composite
    // shows those, so room added around it continues them.
    Backdrop backdrop;
};
CanvasPicture canvasPicture(const QImage& composite, const Backdrop& backdrop);

// Why a size a canvas can have can't be had now, in words for the user; empty when it can. `offset`: where the old canvas's corner
// lands in it (Canvas Size).
using SizeRefusal = std::function<QString(const QSize& size, const QPoint& offset)>;

// Canvas Size… and Image Size… on `doc`: its dialog, then the change as one undo step. NoChange when cancelled, and
// when a frame of an animation turns out too large for the memory left: `refused` is then given why, in the tooltip's words.
using ShowRefused = std::function<void(const QString& why)>;
EditResult<> askCanvasSize(Document& doc, QWidget* parent, const ShowRefused& refused);
EditResult<> askImageSize(Document& doc, QWidget* parent, const ShowRefused& refused);

// The rows both dialogs share: the new width and height in pixels or percent of the current size with the link between them, and
// the new size in pixels, whose text the dialog sets.
class SizeFields : public QObject {
    Q_OBJECT
public:
    // `longestText`: the new size's text always has room for it.
    SizeFields(const QSize& current, bool linked, const QString& longestText, QWidget* dialog);

    // Each adds its rows to the grid from `row`, and gives the next free row: the width and height with the link beside them, and the unit
    // beside the link or in a row of its own; the new size.
    enum class UnitPlace {
        BesideLink,
        OwnRow
    };
    int addSides(QGridLayout* grid, int row, UnitPlace unit);
    int addNewSize(QGridLayout* grid, int row);
    // Greyed, the fields keep what they hold.
    void setEnabled(bool on);

    // The size typed, in whole pixels, whether a canvas can have it or not; empty while a field holds none. Not a QSize: a side typed
    // or kept in proportion may be past what an int holds.
    QSizeF asked() const;
    // Empty while the size typed is none a canvas can have.
    QSize newSize() const;
    // A side of the size typed is longer than a canvas's may be.
    bool pastLimit() const;
    // Why the size typed can't be had, by the limit, else by `refusal`; empty when it can or there is none. A size no larger than
    // the current one always can.
    QString whyNot(const SizeRefusal& refusal, const QPoint& offset = {}) const;

    QLineEdit* widthEdit() const { return m_width; }
    QLineEdit* heightEdit() const { return m_height; }
    QComboBox* unitCombo() const { return m_unit; }
    QToolButton* linkButton() const { return m_link; }
    QLabel* newSizeLabel() const { return m_newSize; }

signals:
    void changed();

private:
    // A field's value in pixels along the side of `along` pixels: none while the field is empty or zero.
    std::optional<double> pixels(const QLineEdit* edit, int along) const;
    void showSize(const QSizeF& size);
    void keepProportion(QLineEdit* edited);

    QSize m_current;
    QWidget* m_dialog;
    QLineEdit* m_width = nullptr;
    QLineEdit* m_height = nullptr;
    QComboBox* m_unit = nullptr;
    QToolButton* m_link = nullptr;
    QLabel* m_newSize = nullptr;
    bool m_percent = false;  // the fields show percent of the current size
};

// Canvas › Canvas Size…: the new width and height, in pixels or percent, and which side or corner of the picture stays put. Nothing
// is scaled: room added is empty, edges past the new size are cut off.
class CanvasSizeDialog : public QDialog {
    Q_OBJECT
public:
    explicit CanvasSizeDialog(const QSize& current, CanvasPicture picture = {}, QWidget* parent = nullptr, SizeRefusal refusal = {});

    QSize newSize() const { return m_fields->newSize(); }
    Qt::Alignment anchor() const;

    QLineEdit* widthEdit() const { return m_fields->widthEdit(); }
    QLineEdit* heightEdit() const { return m_fields->heightEdit(); }
    QComboBox* unitCombo() const { return m_fields->unitCombo(); }
    QToolButton* linkButton() const { return m_fields->linkButton(); }
    QLabel* pixelsLabel() const { return m_fields->newSizeLabel(); }
    // The anchor's cells, a row at a time from the top left.
    QToolButton* anchorButton(int cell) const { return m_anchors[static_cast<std::size_t>(cell)]; }
    QPushButton* okButton() const { return m_ok; }
    // Points at OK and says why it is greyed.
    PointingTip* tip() const { return m_tip; }
    // The picture placed in the new canvas at the anchor: the room added shows the background, what is cut off is darkened.
    QLabel* preview() const;

private:
    void chooseAnchor(int cell);
    void refresh();

    QSize m_current;
    CanvasPicture m_picture;
    SizeRefusal m_refusal;
    SizeFields* m_fields;
    PreviewBox* m_preview = nullptr;
    std::array<QToolButton*, 9> m_anchors{};
    int m_anchor = 4;  // the centre cell
    QPushButton* m_ok = nullptr;
    PointingTip* m_tip = nullptr;
};

// Canvas › Image Size…: every layer's pixels scaled to a new width and height, in pixels or percent, with a choice of resampling,
// and the resolution the picture prints at. Without resampling only the resolution changes.
class ImageSizeDialog : public QDialog {
    Q_OBJECT
public:
    explicit ImageSizeDialog(const QSize& current, CanvasPicture picture = {}, double resolution = kDefaultResolution,
                             QWidget* parent = nullptr, SizeRefusal refusal = {});

    // The current size without resampling, whatever the greyed fields hold.
    QSize newSize() const;
    // Pixels per inch, as typed; no value while the field holds none a file can.
    std::optional<double> resolution() const { return m_resolution; }
    transform::ScaleFilter filter() const;

    QLineEdit* widthEdit() const { return m_fields->widthEdit(); }
    QLineEdit* heightEdit() const { return m_fields->heightEdit(); }
    QComboBox* unitCombo() const { return m_fields->unitCombo(); }
    QToolButton* linkButton() const { return m_fields->linkButton(); }
    QComboBox* filterCombo() const { return m_filter; }
    QLineEdit* resolutionEdit() const { return m_resolutionEdit; }
    QCheckBox* resampleCheck() const { return m_resample; }
    QLabel* pixelsLabel() const { return m_fields->newSizeLabel(); }
    QPushButton* okButton() const { return m_ok; }
    PointingTip* tip() const { return m_tip; }
    // The picture at its new size beside the one it has, and a part of it at 100 % as the resampling chosen makes it.
    QLabel* preview() const;
    QLabel* sample() const;

private:
    int addResolutionRows(QGridLayout* grid, int row);
    void refresh();
    QString newSizeText() const;

    QSize m_current;
    CanvasPicture m_picture;
    SizeRefusal m_refusal;
    // Kept apart from the field, which shows it rounded: left alone, it stays exactly what it was.
    std::optional<double> m_resolution;
    QLineEdit* m_resolutionEdit = nullptr;
    QCheckBox* m_resample = nullptr;
    SizeFields* m_fields = nullptr;
    PreviewBox* m_preview = nullptr;
    PreviewBox* m_sample = nullptr;
    QComboBox* m_filter = nullptr;
    QPushButton* m_ok = nullptr;
    PointingTip* m_tip = nullptr;
};

}
