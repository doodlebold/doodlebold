#include "ui/CanvasSizeDialogs.h"

#include "core/document/CanvasMemory.h"
#include "core/document/Document.h"
#include "core/document/LayerOps.h"
#include "core/document/NewCanvas.h"
#include "core/io/FileLimits.h"
#include "core/paint/StrokeMemory.h"
#include "ui/ButtonTips.h"
#include "ui/FrameProgress.h"
#include "ui/Components.h"
#include "ui/PointingTip.h"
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
#include <QPainterPath>
#include <QPixmap>
#include <QPushButton>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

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

constexpr Theme::Px kPreviewSide{160};  // component metric: the preview boxes' height, and the width of Image Size's two
constexpr double kCutOffOpacity = 0.25;  // of the part of the picture Canvas Size cuts off: dark on the box, and still to be made out
// The thumbnail is made at this many times the box's side, so the preview stays sharp on screens scaled up to 200 %.
constexpr int kPreviewOversample = 2;
// A large picture is first cut down fast to this many times the thumbnail's size, then smoothly: four samples each way for each
// thumbnail pixel, as layer thumbnails take, without a smooth pass over the whole canvas.
constexpr int kThumbnailPrepass = 4;
// Image Size's sample: the picture's middle is kept at full size up to this many px each way, enough for the sample's box at
// 100 % when the picture is shrunk to a third (a larger shrink shows a smaller sample).
constexpr int kSampleSourceMost = 512;
constexpr QSizeF kLargest(kMaxCanvasSide, kMaxCanvasSide);
// The printed size's decimals, in cm: to the millimetre, as a ruler reads.
constexpr int kPrintDecimals = 1;

// Whole numbers, in digits: a size typed may be far past what an int holds.
QString digits(double wholePixels) {
    return QString::number(wholePixels, 'f', 0);
}

QString sizeText(const QSizeF& size) {
    return QCoreApplication::translate("CanvasSizeDialogs", "%1 × %2 pixels").arg(digits(size.width()), digits(size.height()));
}

// "2000 × 1500 pixels, prints at 14.5 × 10.9 cm"
QString printText(const QSizeF& size, double ppi) {
    const auto cm = [ppi](double px) { return QString::number(fromPixels(px, SizeUnit::Centimeters, ppi), 'f', kPrintDecimals); };
    return QCoreApplication::translate("CanvasSizeDialogs", "%1 × %2 pixels, prints at %3 × %4 cm")
        .arg(digits(size.width()), digits(size.height()), cm(size.width()), cm(size.height()));
}

// A size told in small print across a dialog, above or below its preview, with room for `longest`.
QLabel* sizeLine(const QString& name, QWidget* dialog, const QString& longest) {
    QLabel* line = components::readoutLabel(name, dialog, longest);
    line->setProperty("role", "hint");
    line->setFont(Theme::font(Theme::TextRole::Caption));
    line->setAlignment(Qt::AlignCenter);
    return line;
}

// Adds the dialog's first line, the current size. The layout returned takes the preview, close under it.
QVBoxLayout* addCurrentSize(QVBoxLayout* layout, const QString& size, QWidget* dialog) {
    const QString text = QCoreApplication::translate("CanvasSizeDialogs", "Current Size: %1").arg(size);
    QLabel* line = sizeLine(QStringLiteral("currentSizeLabel"), dialog, text);
    line->setText(text);
    auto* top = new QVBoxLayout;
    top->setSpacing(Theme::kSpace2);
    top->addWidget(line);
    layout->addLayout(top);
    return top;
}

QString newSizeLine(const QString& size) {
    return QCoreApplication::translate("CanvasSizeDialogs", "New Size: %1").arg(size);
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

QDialogButtonBox* okCancel(QDialog* dialog, QPushButton*& ok) {
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, dialog);
    ok = buttons->button(QDialogButtonBox::Ok);
    QObject::connect(buttons, &QDialogButtonBox::accepted, dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    return buttons;
}

// The side `edited` asks for, and the other side in the current size's proportion.
double proportional(double edited, int editedSide, int otherSide) {
    return std::max(1.0, std::round(edited * otherSide / editedSide));
}

// `area`, in canvas pixels, fitted in the middle of `box` inside its margin.
QTransform fitInBox(const QRectF& area, const QRectF& box) {
    const double margin = 2.0 * Theme::kSpace2;
    const double scale = std::min((box.width() - margin) / area.width(), (box.height() - margin) / area.height());
    QTransform t;
    t.translate(box.center().x(), box.center().y());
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

// The current size dashed, and the new one over it.
void drawSizes(QPainter& p, const QRectF& current, const QRectF& now) {
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(Theme::color(Theme::Token::TextMuted), Theme::kBorder, Qt::DashLine));
    p.drawRect(current);
    p.setRenderHint(QPainter::Antialiasing);  // the line isn't a whole number of pixels wide
    p.setPen(QPen(Theme::color(Theme::Token::Accent), Theme::kGlyphStroke));
    p.drawRect(now);
}

// Canvas Size: the picture placed at `offset` in the new canvas, which shows its background where room is added; what is cut off is
// darkened.
void drawCanvas(QPainter& p, const QRectF& box, const CanvasPicture& picture, const QSize& old, const QSize& size, const QPoint& offset) {
    const QRectF oldRect(offset, old), newRect(QPointF(0, 0), size);
    const QTransform t = fitInBox(oldRect.united(newRect), box);
    const QRectF current = t.mapRect(oldRect), now = t.mapRect(newRect);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    p.save();
    p.setOpacity(kCutOffOpacity);
    p.drawImage(current, picture.thumbnail);
    p.restore();
    paintBackdrop(p, now, picture.backdrop, t.m11());
    p.save();
    p.setClipRect(now, Qt::IntersectClip);
    p.drawImage(current, picture.thumbnail);
    p.restore();
    drawSizes(p, current, now);
}

// Image Size: the picture at its new size and shape, on the middle of the size it has.
void drawImage(QPainter& p, const QRectF& box, const CanvasPicture& picture, const QSize& old, const QSize& size) {
    const QRectF oldRect(QPointF(-old.width() / 2.0, -old.height() / 2.0), old),
        newRect(QPointF(-size.width() / 2.0, -size.height() / 2.0), size);
    const QTransform t = fitInBox(oldRect.united(newRect), box);
    const QRectF current = t.mapRect(oldRect), now = t.mapRect(newRect);
    paintBackdrop(p, now, picture.backdrop, t.m11() * size.width() / old.width());
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    p.drawImage(now, picture.thumbnail);
    drawSizes(p, current, now);
}

// Image Size: the picture's middle as the resampling chosen makes it, at 100 %. A scale past the box's own side shows as that
// much, where every filter gives a flat colour anyway.
void drawSample(QPainter& p, const QRectF& box, const CanvasPicture& picture, const QSize& old, const QSize& size,
                transform::ScaleFilter filter) {
    if (picture.centre.isNull())
        return;
    const double fx = std::min(double(size.width()) / old.width(), double(kPreviewSide));
    const double fy = std::min(double(size.height()) / old.height(), double(kPreviewSide));
    const auto take = [](double factor, int most) { return std::clamp(static_cast<int>(std::ceil(kPreviewSide / factor)), 1, most); };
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
    p.drawImage(placed, scaled);
}

}

// A box that keeps its place and size, with a picture drawn in it for the screen's pixels. Its width is the layout's, unless fixed.
class PreviewBox : public QLabel {
public:
    PreviewBox(const QString& name, QWidget* parent) : QLabel(parent) {
        setObjectName(name);
        setFixedHeight(kPreviewSide);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);  // not the drawing's own width, which follows the box's
    }

    // `draw` is given the box, inside which it draws.
    void setDrawing(std::function<void(QPainter&, const QRectF& box)> draw) {
        m_draw = std::move(draw);
        redraw();
    }

protected:
    void resizeEvent(QResizeEvent* event) override {
        QLabel::resizeEvent(event);
        if (m_draw)
            redraw();
    }

private:
    void redraw() {
        QPixmap pixmap(size() * devicePixelRatioF());
        pixmap.setDevicePixelRatio(devicePixelRatioF());
        pixmap.fill(Qt::transparent);
        QPainter p(&pixmap);
        p.setRenderHint(QPainter::Antialiasing);
        const double inset = Theme::kBorder / 2.0;
        const QRectF box = QRectF(rect()).adjusted(inset, inset, -inset, -inset);
        QPainterPath frame;
        frame.addRoundedRect(box, Theme::kRadiusXs, Theme::kRadiusXs);
        p.fillPath(frame, Theme::color(Theme::Token::Window));
        p.save();
        p.setClipPath(frame);
        p.setRenderHint(QPainter::Antialiasing, false);
        m_draw(p, box);
        p.restore();
        p.setPen(QPen(Theme::color(Theme::Token::Border), Theme::kBorder));
        p.drawPath(frame);
        p.end();
        setPixmap(pixmap);
    }

    std::function<void(QPainter&, const QRectF&)> m_draw;
};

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

namespace {

// Only a size larger some way is ever refused for its memory.
bool grows(const QSize& from, const QSize& to) {
    return to.width() > from.width() || to.height() > from.height();
}

// What an edit makes of a frame's layers, for a new size and where the old canvas's corner lands in it.
using NewTiles = std::int64_t (*)(const canvas_memory::Painted&, const QSize& size, const QPoint& offset);

std::int64_t scaledTiles(const canvas_memory::Painted& painted, const QSize& size, const QPoint&) {
    return painted.scaledBytes(size);
}

std::int64_t resizedTiles(const canvas_memory::Painted& painted, const QSize& size, const QPoint& offset) {
    return painted.resizedBytes(size, offset);
}

// Whether a new size of `doc` fits in memory, by what it is painted with now, looked up once.
SizeRefusal memoryRefusal(const Document& doc, NewTiles newTiles) {
    return [needs = canvas_memory::CanvasNeeds(doc.state()), left = canvas_memory::Left(), newTiles](const QSize& size,
                                                                                                     const QPoint& offset) mutable {
        return left.whyNot(needs.total(size, [&](const canvas_memory::Painted& painted) { return newTiles(painted, size, offset); }));
    };
}

// Runs `edit`, which makes the canvas `size`, once there is room for it. An animation is checked again frame by frame, since the dialog
// can't count the frames that wait in a file: if one doesn't fit, the canvas stays as it was and `refused` is told why.
EditResult<> resizeWithin(Document& doc, QWidget* parent, const ShowRefused& refused, const QString& title, const QString& doing,
                          const QSize& size, const QPoint& offset, NewTiles newTiles,
                          const std::function<EditResult<>(const Document::FrameProgress&, const Document::FrameFits&)>& edit) {
    const auto tilesOf = [&](const canvas_memory::Painted& painted) { return newTiles(painted, size, offset); };
    std::optional<canvas_memory::FrameCheck> check;
    if (grows(doc.size(), size)) {
        canvas_memory::makeRoom(canvas_memory::CanvasNeeds(doc.state()).total(size, tilesOf));
        if (doc.animation().isAnimation())
            check.emplace(doc.state(), size, tilesOf);
    }
    const Document::FrameFits fits = check ? [&](const DocumentState& frame) { return check->fits(frame); } : Document::FrameFits();
    const EditResult<> done = withFrameProgress(parent, title, doing, everyFrameCount(doc.animation()),
                                                [&](const Document::FrameProgress& progress) { return edit(progress, fits); });
    if (!check || check->whyNot().isEmpty())
        return done;
    stroke_memory::giveBackFreedSoon();  // what the frames done so far had taken
    refused(check->whyNot());
    return EditResult<>::failure(EditError::NoChange);  // it has been said
}

}

EditResult<> askCanvasSize(Document& doc, QWidget* parent, const ShowRefused& refused) {
    CanvasSizeDialog dialog(doc.size(), canvasPicture(doc.projection(), doc.background().backdrop(doc.size())), parent,
                            memoryRefusal(doc, resizedTiles));
    if (dialog.exec() != QDialog::Accepted)
        return EditResult<>::failure(EditError::NoChange);
    return resizeWithin(doc, parent, refused, CanvasSizeDialog::tr("Canvas Size"), CanvasSizeDialog::tr("Resizing all %1 frames"),
                        dialog.newSize(), layer_ops::canvasOffset(doc.size(), dialog.newSize(), dialog.anchor()), resizedTiles,
                        [&](const Document::FrameProgress& progress, const Document::FrameFits& fits) {
                            return doc.resizeCanvas(dialog.newSize(), dialog.anchor(), progress, fits);
                        });
}

EditResult<> askImageSize(Document& doc, QWidget* parent, const ShowRefused& refused) {
    ImageSizeDialog dialog(doc.size(), canvasPicture(doc.projection(), doc.background().backdrop(doc.size())), doc.resolution(), parent,
                           memoryRefusal(doc, scaledTiles));
    if (dialog.exec() != QDialog::Accepted)
        return EditResult<>::failure(EditError::NoChange);
    return resizeWithin(doc, parent, refused, ImageSizeDialog::tr("Image Size"), ImageSizeDialog::tr("Scaling all %1 frames"),
                        dialog.newSize(), {}, scaledTiles, [&](const Document::FrameProgress& progress, const Document::FrameFits& fits) {
                            return doc.scaleImage(dialog.newSize(), dialog.filter(), dialog.resolution(), progress, fits);
                        });
}

SizeFields::SizeFields(const QSize& current, bool linked, QWidget* dialog) : QObject(dialog), m_current(current), m_dialog(dialog) {
    m_width = numberEdit(QStringLiteral("widthEdit"), dialog);
    m_height = numberEdit(QStringLiteral("heightEdit"), dialog);
    m_link = makeLinkButton(dialog, linked);
    m_unit = new QComboBox(dialog);
    m_unit->setObjectName(QStringLiteral("sizeUnitCombo"));
    m_unit->insertItem(kPixelsEntry, tr("pixels"));
    m_unit->insertItem(kPercentEntry, tr("percent"));
    showSize(current);

    connect(m_width, &QLineEdit::textEdited, this, [this] { keepProportion(m_width); });
    connect(m_height, &QLineEdit::textEdited, this, [this] { keepProportion(m_height); });
    connect(m_unit, &QComboBox::currentIndexChanged, this, [this](int entry) {
        // The fields show the size they held in the other unit, as far as they hold one.
        const auto w = pixels(m_width, m_current.width()), h = pixels(m_height, m_current.height());
        m_percent = entry == kPercentEntry;
        showSize(QSizeF(w.value_or(0), h.value_or(0)));
        emit changed();
    });
}

int SizeFields::build(QGridLayout* grid, UnitPlace unit) {
    grid->addWidget(rightLabel(tr("Width :"), m_dialog), 0, 0);
    grid->addWidget(m_width, 0, 1);
    grid->addWidget(rightLabel(tr("Height :"), m_dialog), 1, 0);
    grid->addWidget(m_height, 1, 1);
    // Halfway between the two rows.
    if (unit == UnitPlace::OwnRow) {
        grid->addWidget(m_link, 0, 2, 2, 1, Qt::AlignVCenter);
        grid->addWidget(rightLabel(tr("Unit :"), m_dialog), 2, 0);
        grid->addWidget(m_unit, 2, 1);
        return 3;
    }
    auto* beside = new QHBoxLayout;
    beside->setContentsMargins(0, 0, 0, 0);
    beside->setSpacing(Theme::metric(Theme::Metric::Gap));
    beside->addWidget(m_link);
    beside->addWidget(m_unit, 1);
    grid->addLayout(beside, 0, 2, 2, 1, Qt::AlignVCenter);
    return 2;
}

void SizeFields::setEnabled(bool on) {
    for (QWidget* field : std::initializer_list<QWidget*>{m_width, m_height, m_link, m_unit})
        field->setEnabled(on);
}

std::optional<double> SizeFields::pixels(const QLineEdit* edit, int along) const {
    const auto v = parseNumber(edit->text());
    if (!v)
        return std::nullopt;
    const double px = std::round(m_percent ? *v * along / kWholePercent : *v);
    return px >= 1 ? std::optional(px) : std::nullopt;
}

void SizeFields::showSize(const QSizeF& size) {
    const auto text = [this](double px, int along) {
        if (px < 1)
            return QString();
        return m_percent ? QString::number(kWholePercent * px / along) : digits(px);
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
            other->setText(digits(edited == m_width ? proportional(*v, m_current.width(), m_current.height())
                                                    : proportional(*v, m_current.height(), m_current.width())));
        }
    }
    emit changed();
}

QSizeF SizeFields::asked() const {
    const auto w = pixels(m_width, m_current.width()), h = pixels(m_height, m_current.height());
    return w && h ? QSizeF(*w, *h) : QSizeF();
}

QSize SizeFields::newSize() const {
    return pastLimit() ? QSize() : asked().toSize();
}

bool SizeFields::pastLimit() const {
    return std::max(asked().width(), asked().height()) > kMaxCanvasSide;
}

QString SizeFields::whyNot(const SizeRefusal& refusal, const QPoint& offset) const {
    if (pastLimit())
        return canvasLimitText();
    const QSize size = newSize();
    return refusal && !size.isEmpty() && grows(m_current, size) ? refusal(size, offset) : QString();
}

CanvasSizeDialog::CanvasSizeDialog(const QSize& current, CanvasPicture picture, QWidget* parent, SizeRefusal refusal)
    : QDialog(parent),
      m_current(current),
      m_picture(std::move(picture)),
      m_refusal(std::move(refusal)),
      // Not linked: a canvas is often widened or heightened on one side only.
      m_fields(new SizeFields(current, false, this)) {
    setWindowTitle(tr("Canvas Size"));
    auto* grid = new QGridLayout;
    Theme::spaceFields(grid);
    grid->setColumnStretch(1, 1);
    const int row = m_fields->build(grid, SizeFields::UnitPlace::OwnRow);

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
    // Across all the columns, so that the cells stand under the preview's middle.
    auto* anchor = new QVBoxLayout;
    anchor->setSpacing(Theme::metric(Theme::Metric::FieldGap));
    anchor->addWidget(new QLabel(tr("Anchor"), this), 0, Qt::AlignHCenter);
    anchor->addLayout(cells);
    anchor->setAlignment(cells, Qt::AlignHCenter);
    grid->addLayout(anchor, row, 0, 1, grid->columnCount());

    m_preview = new PreviewBox(QStringLiteral("preview"), this);
    m_preview->setMinimumWidth(2 * kPreviewSide + Theme::kSpace5);  // as Image Size's two boxes and the gap between them
    auto* buttons = okCancel(this, m_ok);
    auto* layout = new QVBoxLayout(this);
    Theme::padDialog(layout);
    m_newSize = sizeLine(QStringLiteral("pixelsLabel"), this, newSizeLine(sizeText(kLargest)));
    QVBoxLayout* top = addCurrentSize(layout, sizeText(current), this);
    top->addWidget(m_preview);
    top->addWidget(m_newSize);
    layout->addLayout(grid);
    layout->addWidget(buttons);
    m_tip = new PointingTip(m_ok);

    connect(m_fields, &SizeFields::changed, this, &CanvasSizeDialog::refresh);
    chooseAnchor(m_anchor);
    widthEdit()->setFocus();
    widthEdit()->selectAll();
}

QLabel* CanvasSizeDialog::preview() const {
    return m_preview;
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
    const QString whyNot = m_fields->whyNot(m_refusal, layer_ops::canvasOffset(m_current, size, anchor()));
    const QSize shown = size.isEmpty() || !whyNot.isEmpty() ? m_current : size;
    m_preview->setDrawing([this, shown, offset = layer_ops::canvasOffset(m_current, shown, anchor())](QPainter& p, const QRectF& box) {
        drawCanvas(p, box, m_picture, m_current, shown, offset);
    });
    m_ok->setEnabled(!size.isEmpty() && whyNot.isEmpty());
    m_tip->setText(whyNot);
    const QSizeF asked = m_fields->asked();
    m_newSize->setText(asked.isEmpty() ? tr("Enter a width and a height.") : newSizeLine(sizeText(asked)));
}

ImageSizeDialog::ImageSizeDialog(const QSize& current, CanvasPicture picture, double resolution, QWidget* parent, SizeRefusal refusal)
    : QDialog(parent), m_current(current), m_picture(std::move(picture)), m_refusal(std::move(refusal)), m_resolution(resolution) {
    setWindowTitle(tr("Image Size"));
    auto* grid = new QGridLayout;
    Theme::spaceFields(grid);
    grid->setColumnStretch(1, 1);
    // The rows are made in the order they are shown in, so that Tab goes down the dialog.
    // Linked: a picture scaled keeps its shape unless asked otherwise.
    m_fields = new SizeFields(current, true, this);
    const int row = addResolutionRows(grid, m_fields->build(grid, SizeFields::UnitPlace::BesideLink));

    m_filter = new QComboBox(this);
    m_filter->setObjectName(QStringLiteral("resamplingCombo"));
    m_filter->addItem(tr("Nearest Neighbor (hard edges, pixel art)"), static_cast<int>(transform::ScaleFilter::Nearest));
    m_filter->addItem(tr("Bilinear (smooth)"), static_cast<int>(transform::ScaleFilter::Bilinear));
    m_filter->addItem(tr("Bicubic (smooth, sharper)"), static_cast<int>(transform::ScaleFilter::Bicubic));
    m_filter->setCurrentIndex(m_filter->findData(static_cast<int>(transform::ScaleFilter::Bicubic)));
    grid->addWidget(rightLabel(tr("Resampling :"), this), row, 0);
    grid->addWidget(m_filter, row, 1, 1, 2);

    // Above the fields, under the current size: the whole picture at its new size, and a part of it at 100 % as the resampling makes it.
    m_preview = new PreviewBox(QStringLiteral("preview"), this);
    m_sample = new PreviewBox(QStringLiteral("sample"), this);
    for (PreviewBox* box : {m_preview, m_sample})
        box->setFixedWidth(kPreviewSide);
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
    const QString currentSize =
        tr("%1, %2 %3").arg(sizeText(current), formatResolution(resolution), resolutionUnitLabel(ResolutionUnit::PerInch));
    auto* top = new QVBoxLayout;
    top->setSpacing(Theme::kSpace3);
    layout->addLayout(top);
    addCurrentSize(top, currentSize, this)->addLayout(previews);
    top->addWidget(components::divider(this));
    // Room for the largest canvas's printed size at the default resolution; at a lower one the end of a size in metres may be cut.
    m_newSize = sizeLine(QStringLiteral("pixelsLabel"), this, newSizeLine(printText(kLargest, kDefaultResolution)));
    top->addWidget(m_newSize);
    layout->addLayout(grid);
    layout->addWidget(buttons);
    m_tip = new PointingTip(m_ok);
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
    widthEdit()->setFocus();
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

QLabel* ImageSizeDialog::preview() const {
    return m_preview;
}

QLabel* ImageSizeDialog::sample() const {
    return m_sample;
}

QSize ImageSizeDialog::newSize() const {
    return m_resample->isChecked() ? m_fields->newSize() : m_current;
}

transform::ScaleFilter ImageSizeDialog::filter() const {
    return static_cast<transform::ScaleFilter>(m_filter->currentData().toInt());
}

void ImageSizeDialog::refresh() {
    const QSize size = newSize();
    const QString whyNot = m_resample->isChecked() ? m_fields->whyNot(m_refusal) : QString();
    const QSize shown = size.isEmpty() || !whyNot.isEmpty() ? m_current : size;
    m_preview->setDrawing([this, shown](QPainter& p, const QRectF& box) { drawImage(p, box, m_picture, m_current, shown); });
    m_sample->setDrawing([this, shown](QPainter& p, const QRectF& box) { drawSample(p, box, m_picture, m_current, shown, filter()); });
    m_newSize->setText(newSizeText());
    m_ok->setEnabled(!size.isEmpty() && m_resolution && whyNot.isEmpty());
    m_tip->setText(whyNot);
}

QString ImageSizeDialog::newSizeText() const {
    const QSizeF asked = m_resample->isChecked() ? m_fields->asked() : QSizeF(m_current);
    return asked.isEmpty() || !m_resolution ? tr("Enter a size and a resolution.") : newSizeLine(printText(asked, *m_resolution));
}

}
