#pragma once

#include "core/document/EditError.h"
#include "core/layers/CanvasBackground.h"
#include "core/transform/Resample.h"

#include <QDialog>
#include <QImage>
#include <QSize>

#include <array>
#include <optional>

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QToolButton;

namespace doodlebold {

class Document;

// What the dialogs' previews show, made once when a dialog opens: never from the whole canvas on each change.
struct CanvasPicture {
    QImage thumbnail;   // the composited picture, small
    QImage centre;      // its middle at full size, for Image Size's sample of the resampling
    // What shows where the layers are empty, as the Background setting has it, with the current canvas's squares: the composite
    // shows those, so room added around it continues them.
    Backdrop backdrop;
};
CanvasPicture canvasPicture(const QImage& composite, const Backdrop& backdrop);

// Canvas Size… and Image Size… on `doc`: its dialog, then the change as one undo step. NoChange when cancelled.
EditResult<> askCanvasSize(Document& doc, QWidget* parent);
EditResult<> askImageSize(Document& doc, QWidget* parent);

// Canvas › Canvas Size…: the new width and height in pixels, and which side or corner of the picture stays put. Nothing is
// scaled: room added is empty, edges past the new size are cut off.
class CanvasSizeDialog : public QDialog {
    Q_OBJECT
public:
    explicit CanvasSizeDialog(const QSize& current, CanvasPicture picture = {}, QWidget* parent = nullptr);

    // Empty while a field holds no size a canvas can have.
    QSize newSize() const;
    Qt::Alignment anchor() const;

    QLineEdit* widthEdit() const { return m_width; }
    QLineEdit* heightEdit() const { return m_height; }
    QToolButton* linkButton() const { return m_link; }
    // The anchor's cells, a row at a time from the top left.
    QToolButton* anchorButton(int cell) const { return m_anchors[static_cast<std::size_t>(cell)]; }
    QPushButton* okButton() const { return m_ok; }
    QLabel* limitLabel() const { return m_limit; }
    // The picture placed in the new canvas at the anchor: the room added shows the background, a dashed frame the old canvas.
    QLabel* preview() const { return m_preview; }

private:
    void keepProportion(QLineEdit* edited);
    void chooseAnchor(int cell);
    void refresh();

    QSize m_current;
    CanvasPicture m_picture;
    QLabel* m_preview = nullptr;
    QLineEdit* m_width = nullptr;
    QLineEdit* m_height = nullptr;
    QToolButton* m_link = nullptr;
    std::array<QToolButton*, 9> m_anchors{};
    int m_anchor = 4;  // the centre cell
    QPushButton* m_ok = nullptr;
    QLabel* m_limit = nullptr;
};

// Canvas › Image Size…: every layer's pixels scaled to a new width and height, in pixels or percent, with a choice of resampling.
class ImageSizeDialog : public QDialog {
    Q_OBJECT
public:
    explicit ImageSizeDialog(const QSize& current, CanvasPicture picture = {}, QWidget* parent = nullptr);

    QSize newSize() const;
    transform::ScaleFilter filter() const;

    QLineEdit* widthEdit() const { return m_width; }
    QLineEdit* heightEdit() const { return m_height; }
    QComboBox* unitCombo() const { return m_unit; }
    QToolButton* linkButton() const { return m_link; }
    QComboBox* filterCombo() const { return m_filter; }
    QLabel* pixelsLabel() const { return m_pixels; }
    QPushButton* okButton() const { return m_ok; }
    QLabel* limitLabel() const { return m_limit; }
    // The picture at the new proportions, and a part of it at 100 % as the resampling chosen makes it.
    QLabel* preview() const { return m_preview; }
    QLabel* sample() const { return m_sample; }

private:
    // A field's value in pixels along the side of `along` pixels: none while the field is empty or zero.
    std::optional<int> pixels(const QLineEdit* edit, int along) const;
    void showSize(const QSize& size);
    void keepProportion(QLineEdit* edited);
    void refresh();

    QSize m_current;
    CanvasPicture m_picture;
    QLabel* m_preview = nullptr;
    QLabel* m_sample = nullptr;
    QLineEdit* m_width = nullptr;
    QLineEdit* m_height = nullptr;
    QComboBox* m_unit = nullptr;
    QToolButton* m_link = nullptr;
    QComboBox* m_filter = nullptr;
    QLabel* m_pixels = nullptr;
    QPushButton* m_ok = nullptr;
    QLabel* m_limit = nullptr;
    bool m_percent = false;  // the fields show percent of the current size
};

}
