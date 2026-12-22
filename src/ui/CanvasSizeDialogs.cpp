#include "ui/CanvasSizeDialogs.h"

#include "core/document/Document.h"
#include "core/document/LayerOps.h"
#include "core/document/NewCanvas.h"
#include "core/io/FileLimits.h"
#include "ui/ButtonTips.h"
#include "ui/FrameProgress.h"
#include "ui/Components.h"
#include "ui/Theme.h"

#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <functional>

namespace doodlebold {

using components::numberEdit;
using components::parseNumber;
using components::rightLabel;

namespace {

// The anchor's grid is three cells each way; the middle one (index 1) is the centre.
constexpr int kAnchorSide = 3;
constexpr int kAnchorMiddle = 1;
// A side's whole length, in percent.
constexpr double kWholePercent = 100.0;
// The unit combo's entries, in order.
constexpr int kPixelsEntry = 0;
constexpr int kPercentEntry = 1;

constexpr Theme::Px kPreviewSide{160};  // px: a preview box's side (component metric), a little shorter than the fields beside it
// The thumbnail is made at this many times the box's side, so the preview stays sharp on screens scaled up to 200 %.
constexpr int kPreviewOversample = 2;
// A large picture is first cut down fast to this many times the thumbnail's size, then smoothly: four samples each way for each
// thumbnail pixel, as layer thumbnails take, without a smooth pass over the whole canvas.
constexpr int kThumbnailPrepass = 4;
// Image Size's sample: the picture's middle is kept at full size up to this many px each way, enough for the sample's box at
// 100 % when the picture is shrunk to a third (a larger shrink shows a smaller sample).
constexpr int kSampleSourceMost = 512;
// The printed size's decimals, in cm: to the millimetre, as a ruler reads.
constexpr int kPrintDecimals = 1;

QString sizeText(const QSize& size) {
    return QCoreApplication::translate("CanvasSizeDialogs", "%1 × %2 pixels").arg(size.width()).arg(size.height());
}

// "2000 × 1500 pixels, prints at 14.5 × 10.9 cm"
QString printText(const QSize& size, double ppi) {
    const auto cm = [ppi](int px) { return QString::number(fromPixels(px, SizeUnit::Centimeters, ppi), 'f', kPrintDecimals); };
    return QCoreApplication::translate("CanvasSizeDialogs", "%1 × %2 pixels, prints at %3 × %4 cm")
        .arg(QString::number(size.width()), QString::number(size.height()), cm(size.width()), cm(size.height()));
}

// Adds the row both dialogs open with as the grid's first; the next free row.
int addCurrentSize(QGridLayout* grid, const QString& text, QWidget* dialog) {
    auto* currentSize = new QLabel(text, dialog);
    currentSize->setObjectName(QStringLiteral("currentSizeLabel"));
    grid->addWidget(rightLabel(QCoreApplication::translate("CanvasSizeDialogs", "Current Size :"), dialog), 0, 0);
    grid->addWidget(currentSize, 0, 1, 1, 2);
    return 1;
}

// The link between width and height, as the New Canvas dialog has it.
QToolButton* makeLinkButton(QWidget* parent, bool on) {
    auto* link = new QToolButton(parent);
    link->setObjectName(QStringLiteral("linkSizeButton"));
    link->setCheckable(true);
    components::toolButton(link);
    QIcon icon;
    icon.addFile(QStringLiteral(":/icons/mask-link.svg"), {}, QIcon::Normal, QIcon::On);
    icon.addFile(QStringLiteral(":/icons/link-off.svg"), {}, QIcon::Normal, QIcon::Off);
    link->setIcon(icon);
    button_tips::setButtonTip(link, QCoreApplication::translate("CanvasSizeDialogs", "Keep the width and height in proportion"));
    link->setChecked(on);
    return link;
}

QLabel* makeLimitLabel(QWidget* parent) {
    auto* limit = components::mutedLabel(
        QCoreApplication::translate("CanvasSizeDialogs", "Canvases are at most %1 × %1 pixels.").arg(kMaxCanvasSide), parent);
    limit->setObjectName(QStringLiteral("limitLabel"));
    limit->setVisible(false);
    return limit;
}

QDialogButtonBox* okCancel(QDialog* dialog, QPushButton*& ok) {
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, dialog);
    ok = buttons->button(QDialogButtonBox::Ok);
    QObject::connect(buttons, &QDialogButtonBox::accepted, dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    return buttons;
}

// The side `edited` asks for, and the other side in the current size's proportion.
int proportional(double edited, int editedSide, int otherSide) {
    return std::max(1, static_cast<int>(std::lround(edited * otherSide / editedSide)));
}

// What a size field holds that is past the limit.
bool sidePastLimit(const QLineEdit* edit, int along, bool percent) {
    const auto v = parseNumber(edit->text());
    return v && (percent ? *v * along / kWholePercent : *v) > kMaxCanvasSide;
}

QLabel* previewLabel(const QString& name, QWidget* parent) {
    auto* label = new QLabel(parent);
    label->setObjectName(name);
    label->setFixedSize(kPreviewSide, kPreviewSide);
    return label;
}

// A preview box's picture, drawn for the screen's pixels.
QPixmap drawPreview(qreal pixelRatio, const std::function<void(QPainter&)>& draw) {
    QPixmap pixmap(QSize(kPreviewSide, kPreviewSide) * pixelRatio);
    pixmap.setDevicePixelRatio(pixelRatio);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    draw(painter);
    return pixmap;
}

// `area`, in canvas pixels, fitted in the middle of a preview box inside its margin.
QTransform fitInBox(const QRectF& area) {
    const double room = kPreviewSide - 2.0 * Theme::kSpace2;
    const double scale = room / std::max(area.width(), area.height());
    QTransform t;
    t.translate(kPreviewSide / 2.0, kPreviewSide / 2.0);
    t.scale(scale, scale);
    t.translate(-area.center().x(), -area.center().y());
    return t;
}

// The background where the layers are empty, its checkerboard's squares scaled as the canvas is.
void paintBackdrop(QPainter& p, const QRectF& area, const Backdrop& backdrop, double scale) {
    if (backdrop.square > 0)
        components::paintChecker(p, area.toAlignedRect(), std::max(1, static_cast<int>(std::lround(backdrop.square * scale))), backdrop.a,
                                 backdrop.b);
    else
        p.fillRect(area, QColor::fromRgba(backdrop.a));
}

QPen framePen(Theme::Token token, Qt::PenStyle style = Qt::SolidLine) {
    QPen pen(Theme::color(token), Theme::kBorder, style);
    pen.setCosmetic(true);
    return pen;
}

// Canvas Size: the new canvas showing the background where room is added, the picture placed at `offset` in it, cut off at its
// edge, and the old canvas's edge dashed.
QPixmap canvasPreview(const CanvasPicture& picture, const QSize& old, const QSize& size, const QPoint& offset, qreal pixelRatio) {
    return drawPreview(pixelRatio, [&](QPainter& p) {
        const QRect oldRect(offset, old), newRect(QPoint(0, 0), size);
        const QTransform t = fitInBox(QRectF(oldRect.united(newRect)));
        const QRectF oldBox = t.mapRect(QRectF(oldRect)), newBox = t.mapRect(QRectF(newRect));
        paintBackdrop(p, newBox, picture.backdrop, t.m11());
        p.save();
        p.setClipRect(newBox);
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        p.drawImage(oldBox, picture.thumbnail);
        p.restore();
        p.setPen(framePen(Theme::Token::TextMuted, Qt::DashLine));
        p.drawRect(oldBox);
        p.setPen(framePen(Theme::Token::Accent));
        p.drawRect(newBox);
    });
}

// Image Size: the picture at the new proportions.
QPixmap imagePreview(const CanvasPicture& picture, const QSize& size, qreal pixelRatio) {
    return drawPreview(pixelRatio, [&](QPainter& p) {
        const QRectF canvas(QPointF(0, 0), QSizeF(size));
        const QTransform t = fitInBox(canvas);
        const QRectF box = t.mapRect(canvas);
        paintBackdrop(p, box, picture.backdrop, t.m11());
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        p.drawImage(box, picture.thumbnail);
        p.setPen(framePen(Theme::Token::Accent));
        p.drawRect(box);
    });
}

// Image Size: the picture's middle as the resampling chosen makes it, at 100 %. A scale past the box's own side shows as that
// much, where every filter gives a flat colour anyway.
QPixmap samplePreview(const CanvasPicture& picture, const QSize& old, const QSize& size, transform::ScaleFilter filter, qreal pixelRatio) {
    return drawPreview(pixelRatio, [&](QPainter& p) {
        const QRectF box(QPointF(0, 0), QSizeF(kPreviewSide, kPreviewSide));
        if (!picture.centre.isNull()) {
            const double fx = std::min(double(size.width()) / old.width(), double(kPreviewSide));
            const double fy = std::min(double(size.height()) / old.height(), double(kPreviewSide));
            const auto take = [](double factor, int most) {
                return std::clamp(static_cast<int>(std::ceil(kPreviewSide / factor)), 1, most);
            };
            const QSize crop(take(fx, picture.centre.width()), take(fy, picture.centre.height()));
            const QImage part = picture.centre.copy(
                QRect(QPoint((picture.centre.width() - crop.width()) / 2, (picture.centre.height() - crop.height()) / 2), crop));
            TiledImage source(crop);
            source.writeImage(part, QPoint(0, 0));
            const QSize out(std::max(1, static_cast<int>(std::lround(crop.width() * fx))),
                            std::max(1, static_cast<int>(std::lround(crop.height() * fy))));
            const QImage scaled = transform::scaleCanvas(source, out, filter).toImage();
            const QRectF placed(QPointF((kPreviewSide - out.width()) / 2.0, (kPreviewSide - out.height()) / 2.0), QSizeF(out));
            paintBackdrop(p, placed & box, picture.backdrop, 1.0);
            p.save();
            p.setClipRect(box);
            p.drawImage(placed, scaled);
            p.restore();
        }
        p.setPen(framePen(Theme::Token::Border));
        p.drawRect(box);
    });
}

QHBoxLayout* besideTheFields(QGridLayout* grid) {
    auto* row = new QHBoxLayout;
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(Theme::kSpace5);
    row->addLayout(grid, 1);
    return row;
}

}

CanvasPicture canvasPicture(const QImage& composite, const Backdrop& backdrop) {
    CanvasPicture picture;
    picture.backdrop = backdrop;
    if (composite.isNull())
        return picture;
    const int side = kPreviewSide * kPreviewOversample;
    const QImage reduced = std::max(composite.width(), composite.height()) > side * kThumbnailPrepass
                               ? composite.scaled(side * kThumbnailPrepass, side * kThumbnailPrepass, Qt::KeepAspectRatio)
                               : composite;
    picture.thumbnail = reduced.scaled(side, side, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    const QSize centre(std::min(composite.width(), kSampleSourceMost), std::min(composite.height(), kSampleSourceMost));
    picture.centre =
        composite.copy(QRect(QPoint((composite.width() - centre.width()) / 2, (composite.height() - centre.height()) / 2), centre));
    return picture;
}

EditResult<> askCanvasSize(Document& doc, QWidget* parent) {
    CanvasSizeDialog dialog(doc.size(), canvasPicture(doc.projection(), doc.background().backdrop(doc.size())), parent);
    if (dialog.exec() != QDialog::Accepted)
        return EditResult<>::failure(EditError::NoChange);
    return withFrameProgress(parent, CanvasSizeDialog::tr("Canvas Size"), CanvasSizeDialog::tr("Resizing all %1 frames"),
                             everyFrameCount(doc.animation()),
                             [&](const Document::FrameProgress& p) { return doc.resizeCanvas(dialog.newSize(), dialog.anchor(), p); });
}

EditResult<> askImageSize(Document& doc, QWidget* parent) {
    ImageSizeDialog dialog(doc.size(), canvasPicture(doc.projection(), doc.background().backdrop(doc.size())), doc.resolution(), parent);
    if (dialog.exec() != QDialog::Accepted)
        return EditResult<>::failure(EditError::NoChange);
    return withFrameProgress(
        parent, ImageSizeDialog::tr("Image Size"), ImageSizeDialog::tr("Scaling all %1 frames"), everyFrameCount(doc.animation()),
        [&](const Document::FrameProgress& p) { return doc.scaleImage(dialog.newSize(), dialog.filter(), dialog.resolution(), p); });
}

SizeFields::SizeFields(const QSize& current, bool linked, QWidget* dialog) : QObject(dialog), m_current(current), m_dialog(dialog) {
    m_width = numberEdit(QStringLiteral("widthEdit"), dialog);
    m_height = numberEdit(QStringLiteral("heightEdit"), dialog);
    m_link = makeLinkButton(dialog, linked);
    m_unit = new QComboBox(dialog);
    m_unit->setObjectName(QStringLiteral("sizeUnitCombo"));
    m_unit->insertItem(kPixelsEntry, tr("pixels"));
    m_unit->insertItem(kPercentEntry, tr("percent"));
    m_newSize = new QLabel(dialog);
    m_newSize->setObjectName(QStringLiteral("pixelsLabel"));
    showSize(current);

    connect(m_width, &QLineEdit::textEdited, this, [this] { keepProportion(m_width); });
    connect(m_height, &QLineEdit::textEdited, this, [this] { keepProportion(m_height); });
    connect(m_unit, &QComboBox::currentIndexChanged, this, [this](int entry) {
        // The fields show the size they held in the other unit, as far as they hold one.
        const auto w = pixels(m_width, m_current.width()), h = pixels(m_height, m_current.height());
        m_percent = entry == kPercentEntry;
        showSize(QSize(w.value_or(0), h.value_or(0)));
        emit changed();
    });
}

int SizeFields::build(QGridLayout* grid, int row) {
    auto* sizeRow = new QHBoxLayout;
    sizeRow->setContentsMargins(0, 0, 0, 0);
    sizeRow->setSpacing(Theme::metric(Theme::Metric::Gap));
    sizeRow->addWidget(m_link);
    sizeRow->addWidget(m_unit, 1);
    grid->addLayout(sizeRow, row, 2, 2, 1, Qt::AlignVCenter);
    grid->addWidget(rightLabel(tr("Width :"), m_dialog), row, 0);
    grid->addWidget(m_width, row, 1);
    ++row;
    grid->addWidget(rightLabel(tr("Height :"), m_dialog), row, 0);
    grid->addWidget(m_height, row, 1);
    ++row;

    grid->addWidget(rightLabel(tr("New Size :"), m_dialog), row, 0);
    grid->addWidget(m_newSize, row, 1, 1, 2);
    return row + 1;
}

void SizeFields::setEnabled(bool on) {
    for (QWidget* field : std::initializer_list<QWidget*>{m_width, m_height, m_link, m_unit})
        field->setEnabled(on);
}

std::optional<int> SizeFields::pixels(const QLineEdit* edit, int along) const {
    const auto v = parseNumber(edit->text());
    if (!v)
        return std::nullopt;
    const auto px = static_cast<int>(std::lround(m_percent ? *v * along / kWholePercent : *v));
    return px >= 1 ? std::optional(px) : std::nullopt;
}

void SizeFields::showSize(const QSize& size) {
    const auto text = [this](int px, int along) {
        if (px < 1)
            return QString();
        return m_percent ? QString::number(kWholePercent * px / along) : QString::number(px);
    };
    m_width->setText(text(size.width(), m_current.width()));
    m_height->setText(text(size.height(), m_current.height()));
}

void SizeFields::keepProportion(QLineEdit* edited) {
    if (m_link->isChecked()) {
        QLineEdit* other = edited == m_width ? m_height : m_width;
        if (m_percent) {
            other->setText(edited->text());
        } else if (const auto v = parseNumber(edited->text())) {
            other->setText(QString::number(edited == m_width ? proportional(*v, m_current.width(), m_current.height())
                                                             : proportional(*v, m_current.height(), m_current.width())));
        }
    }
    emit changed();
}

QSize SizeFields::newSize() const {
    const auto w = pixels(m_width, m_current.width()), h = pixels(m_height, m_current.height());
    if (!w || !h)
        return {};
    const QSize size(*w, *h);
    return layer_ops::withinCanvasLimits(size) ? size : QSize();
}

bool SizeFields::pastLimit() const {
    return sidePastLimit(m_width, m_current.width(), m_percent) || sidePastLimit(m_height, m_current.height(), m_percent);
}

CanvasSizeDialog::CanvasSizeDialog(const QSize& current, CanvasPicture picture, QWidget* parent)
    : QDialog(parent),
      m_current(current),
      m_picture(std::move(picture)),
      m_fields(new SizeFields(current, false, this)) {  // not linked: a canvas is often widened or heightened on one side only
    setWindowTitle(tr("Canvas Size"));
    auto* grid = new QGridLayout;
    Theme::spaceFields(grid);
    grid->setColumnStretch(1, 1);
    int row = m_fields->build(grid, addCurrentSize(grid, sizeText(current), this));

    // The picture stays at the cell chosen; the arrows round it show which way the canvas grows.
    auto* cells = new QGridLayout;
    cells->setContentsMargins(0, 0, 0, 0);
    cells->setSpacing(Theme::metric(Theme::Metric::Gap));
    const QStringList names{tr("Top Left"), tr("Top"),         tr("Top Right"), tr("Left"),        tr("Center"),
                            tr("Right"),    tr("Bottom Left"), tr("Bottom"),    tr("Bottom Right")};
    for (int cell = 0; cell < kAnchorSide * kAnchorSide; ++cell) {
        auto* b = new QToolButton(this);
        b->setObjectName(QStringLiteral("anchor%1").arg(cell));
        b->setCheckable(true);
        b->setProperty("role", "anchorCell");  // a raised fill, so that each cell reads as a place to click
        components::toolButton(b);
        button_tips::setButtonTip(b, names[cell]);
        connect(b, &QToolButton::clicked, this, [this, cell] { chooseAnchor(cell); });
        cells->addWidget(b, cell / kAnchorSide, cell % kAnchorSide);
        m_anchors[static_cast<std::size_t>(cell)] = b;
    }
    grid->addWidget(rightLabel(tr("Anchor :"), this), row, 0, Qt::AlignRight | Qt::AlignTop);
    grid->addLayout(cells, row, 1, 1, 2, Qt::AlignLeft);
    ++row;
    m_limit = makeLimitLabel(this);
    grid->addWidget(m_limit, row, 1, 1, 2);

    m_preview = previewLabel(QStringLiteral("preview"), this);
    QHBoxLayout* columns = besideTheFields(grid);
    columns->addWidget(m_preview, 0, Qt::AlignTop);
    auto* buttons = okCancel(this, m_ok);
    auto* layout = new QVBoxLayout(this);
    Theme::padDialog(layout);
    layout->addLayout(columns);
    layout->addWidget(buttons);

    connect(m_fields, &SizeFields::changed, this, &CanvasSizeDialog::refresh);
    chooseAnchor(m_anchor);
}

Qt::Alignment CanvasSizeDialog::anchor() const {
    const int row = m_anchor / kAnchorSide, col = m_anchor % kAnchorSide;
    const Qt::Alignment across = col < kAnchorMiddle ? Qt::AlignLeft : col > kAnchorMiddle ? Qt::AlignRight : Qt::AlignHCenter;
    const Qt::Alignment down = row < kAnchorMiddle ? Qt::AlignTop : row > kAnchorMiddle ? Qt::AlignBottom : Qt::AlignVCenter;
    return across | down;
}

void CanvasSizeDialog::chooseAnchor(int cell) {
    m_anchor = cell;
    // Arrows point away from the anchor to the cells beside it: ↖ ↑ ↗ / ← ● → / ↙ ↓ ↘.
    static const QStringList kArrows{QStringLiteral("↖"), QStringLiteral("↑"), QStringLiteral("↗"),
                                     QStringLiteral("←"), QStringLiteral("●"), QStringLiteral("→"),
                                     QStringLiteral("↙"), QStringLiteral("↓"), QStringLiteral("↘")};
    const int ar = cell / kAnchorSide, ac = cell % kAnchorSide;
    for (int i = 0; i < kAnchorSide * kAnchorSide; ++i) {
        const int dr = i / kAnchorSide - ar, dc = i % kAnchorSide - ac;
        const bool beside = std::abs(dr) <= 1 && std::abs(dc) <= 1;
        QToolButton* b = m_anchors[static_cast<std::size_t>(i)];
        b->setText(beside ? kArrows[(dr + kAnchorMiddle) * kAnchorSide + dc + kAnchorMiddle] : QString());
        b->setChecked(i == cell);
    }
    refresh();
}

void CanvasSizeDialog::refresh() {
    const QSize size = newSize();
    const QSize shown = size.isEmpty() ? m_current : size;
    m_preview->setPixmap(
        canvasPreview(m_picture, m_current, shown, layer_ops::canvasOffset(m_current, shown, anchor()), devicePixelRatioF()));
    m_ok->setEnabled(!size.isEmpty());
    const bool pastLimit = m_fields->pastLimit();
    m_limit->setVisible(pastLimit);
    // Past the limit, the limit's note says what is wrong.
    pixelsLabel()->setText(!size.isEmpty() ? sizeText(size) : pastLimit ? QString() : tr("Enter a width and a height."));
}

ImageSizeDialog::ImageSizeDialog(const QSize& current, CanvasPicture picture, double resolution, QWidget* parent)
    : QDialog(parent), m_current(current), m_picture(std::move(picture)), m_resolution(resolution) {
    setWindowTitle(tr("Image Size"));
    auto* grid = new QGridLayout;
    Theme::spaceFields(grid);
    grid->setColumnStretch(1, 1);
    int row = addCurrentSize(
        grid, tr("%1, %2 %3").arg(sizeText(current), formatResolution(resolution), resolutionUnitLabel(ResolutionUnit::PerInch)), this);
    row = addResolutionRows(grid, row);
    // Made after the rows above it, so that Tab goes down the dialog. Linked: a picture scaled keeps its shape unless asked otherwise.
    m_fields = new SizeFields(current, true, this);
    row = m_fields->build(grid, row);

    m_filter = new QComboBox(this);
    m_filter->setObjectName(QStringLiteral("resamplingCombo"));
    m_filter->addItem(tr("Nearest Neighbor (hard edges, pixel art)"), static_cast<int>(transform::ScaleFilter::Nearest));
    m_filter->addItem(tr("Bilinear (smooth)"), static_cast<int>(transform::ScaleFilter::Bilinear));
    m_filter->addItem(tr("Bicubic (smooth, sharper)"), static_cast<int>(transform::ScaleFilter::Bicubic));
    m_filter->setCurrentIndex(m_filter->findData(static_cast<int>(transform::ScaleFilter::Bicubic)));
    grid->addWidget(rightLabel(tr("Resampling :"), this), row, 0);
    grid->addWidget(m_filter, row, 1, 1, 2);
    ++row;
    m_limit = makeLimitLabel(this);
    grid->addWidget(m_limit, row, 1, 1, 2);

    // Above the fields: the whole picture at its new proportions, and a part of it at 100 % as the resampling makes it.
    m_preview = previewLabel(QStringLiteral("preview"), this);
    m_sample = previewLabel(QStringLiteral("sample"), this);
    auto* previews = new QGridLayout;
    previews->setContentsMargins(0, 0, 0, 0);
    previews->setHorizontalSpacing(Theme::kSpace5);
    previews->setVerticalSpacing(Theme::kSpaceHair);
    previews->addWidget(m_preview, 0, 0);
    previews->addWidget(m_sample, 0, 1);
    previews->addWidget(components::mutedLabel(tr("The whole picture"), this), 1, 0, Qt::AlignHCenter);
    previews->addWidget(components::mutedLabel(tr("A detail at 100 %"), this), 1, 1, Qt::AlignHCenter);
    auto* buttons = okCancel(this, m_ok);
    auto* layout = new QVBoxLayout(this);
    Theme::padDialog(layout);
    layout->addLayout(previews);
    layout->addLayout(grid);
    layout->addWidget(buttons);
    connect(m_filter, &QComboBox::currentIndexChanged, this, [this] { refresh(); });
    connect(m_fields, &SizeFields::changed, this, &ImageSizeDialog::refresh);
    connect(m_resolutionEdit, &QLineEdit::textEdited, this, [this](const QString& text) {
        const auto v = parseNumber(text);
        m_resolution = v && *v >= file_limits::kLeastResolution && *v <= file_limits::kMostResolution ? v : std::nullopt;
        refresh();
    });
    connect(m_resample, &QCheckBox::toggled, this, [this](bool on) {
        m_fields->setEnabled(on);
        m_filter->setEnabled(on);
        refresh();
    });
    refresh();
    widthEdit()->setFocus();  // what is changed most, though the resolution comes before it
    widthEdit()->selectAll();
}

int ImageSizeDialog::addResolutionRows(QGridLayout* grid, int row) {
    m_resolutionEdit = numberEdit(QStringLiteral("resolutionEdit"), this);
    m_resolutionEdit->setText(formatResolution(*m_resolution));
    auto* unit = components::mutedLabel(resolutionUnitLabel(ResolutionUnit::PerInch), this);
    unit->setWordWrap(false);
    grid->addWidget(rightLabel(tr("Resolution :"), this), row, 0);
    grid->addWidget(m_resolutionEdit, row, 1);
    grid->addWidget(unit, row, 2);
    ++row;
    m_resample = new QCheckBox(tr("Resample the picture"), this);
    m_resample->setObjectName(QStringLiteral("resampleCheck"));
    m_resample->setChecked(true);
    grid->addWidget(m_resample, row, 1, 1, 2);
    return row + 1;
}

QSize ImageSizeDialog::newSize() const {
    return m_resample->isChecked() ? m_fields->newSize() : m_current;
}

transform::ScaleFilter ImageSizeDialog::filter() const {
    return static_cast<transform::ScaleFilter>(m_filter->currentData().toInt());
}

void ImageSizeDialog::refresh() {
    const QSize size = newSize();
    const QSize shown = size.isEmpty() ? m_current : size;
    m_preview->setPixmap(imagePreview(m_picture, shown, devicePixelRatioF()));
    m_sample->setPixmap(samplePreview(m_picture, m_current, shown, filter(), devicePixelRatioF()));
    pixelsLabel()->setText(newSizeText(size));
    m_ok->setEnabled(!size.isEmpty() && m_resolution);
    m_limit->setVisible(size.isEmpty() && m_fields->pastLimit());
}

QString ImageSizeDialog::newSizeText(const QSize& size) const {
    if (size.isEmpty() && m_fields->pastLimit())
        return {};  // the limit's note says what is wrong
    return size.isEmpty() || !m_resolution ? tr("Enter a size and a resolution.") : printText(size, *m_resolution);
}

}
