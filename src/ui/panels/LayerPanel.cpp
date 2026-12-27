#include "ui/panels/LayerPanel.h"

#include "core/document/Document.h"
#include "core/document/LayerOps.h"
#include "ui/BlendModeList.h"
#include "ui/ButtonTips.h"
#include "ui/CharacterLimit.h"
#include "ui/Components.h"
#include "ui/DoodleboldStyle.h"
#include "ui/RowDrag.h"
#include "ui/Theme.h"
#include "ui/panels/LayerTreeModel.h"
#include "ui/tools/CanvasTool.h"
#include "ui/ValueBar.h"

#include <QApplication>
#include <QCheckBox>
#include <QContextMenuEvent>
#include <QComboBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QHoverEvent>
#include <QIcon>
#include <QItemSelectionModel>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QPointingDevice>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QStackedLayout>
#include <QStyleOption>
#include <QStyledItemDelegate>
#include <QTabletEvent>
#include <QTimer>
#include <QToolTip>
#include <QToolButton>
#include <QTreeView>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>

namespace doodlebold {

namespace {

using Theme::Token;

// A layer row's geometry (component metrics where not a token): its height, room for a 40 px thumbnail.
constexpr Theme::Px kRowHeight{44};  // component metric, described above
constexpr Theme::Px kMargin = Theme::kSpace1;
constexpr double kFillInset = 1.0;  // px: a chosen row's fill, and a drop folder's outline, inside the row, so two rows' fills stand apart
// The column the visibility and lock check boxes stand in, one above the other: as wide as the eye that stood there before them, so
// the thumbnails and names stay where they were.
constexpr Theme::Px kCheckColumn = Theme::kIconMd;
// Each box: first Doodlebold's own 14 px check box (DoodleboldStyle::kIndicatorSize), then asked for "a little bit bigger", so as
// wide as the column.
constexpr Theme::Px kCheckSize = Theme::kIconMd;
// The boxes stand this far right of the column, asked for as "shift them to the right by 5px": their middle 5 px right of the 14 px
// boxes' middle. Into the gap before the folder arrow and thumbnail (kTextGap), which don't move.
constexpr Theme::Px kCheckShift{5};  // component metric, described above
// Between the two boxes: 16 + 2 + 16 px centres the pair in the 44 px row, with the gap the approved mock showed.
constexpr Theme::Px kCheckGap = Theme::kSpaceHair;
// A ticked box's eye or lock, inside its frame on each side: a 12 px glyph in the 16 px box at 100 %.
constexpr Theme::Px kGlyphInset = Theme::kSpaceHair;
// A hidden layer's thumbnail, mask and name are drawn at this opacity; its check boxes stay whole so it can be shown again. Chosen by
// trying builds: 35 % first (from 50 % before, on the mock), then 45 %, then 15 %, asked for as "I want the hidden layers to have 15%
// opacity instead, they are too light".
constexpr double kHiddenRowOpacity = 0.15;
constexpr Theme::Px kClipBarWidth{3};  // px, fits in kMargin (component metric)
constexpr Theme::Px kArrowWidth = Theme::kIconSm;
// Each folder a row is inside moves the whole row in by this much: its check boxes, arrow, thumbnail, name and fill. Asked for as "16 px
// a level" on the approved mock, over 12 px; before, only the thumbnail and name moved in, 12 px a level.
constexpr Theme::Px kNestIndent = Theme::kSpace4;
// Rows up to this many folders deep fit the list's width, their names shortened with "…". While a deeper row is shown, every row is the
// list's full width, moved in by its depth past the list's right edge, and the list scrolls sideways: asked for as "scrolled to the
// right and left if there are more than 2 nested folders on the tree", then "the layer cards can have their normal width, no need to
// squeeze them".
constexpr int kFittedDepth = 2;
constexpr Theme::Px kTextGap = Theme::kSpace2;
constexpr Theme::Px kChecker{5};  // px: a thumbnail checkerboard's square (component metric)
constexpr Theme::Px kMaskGap = Theme::kSpace1;
// The layer's thumbnail stands this far into the arrow's lane before it (empty on a layer's row; a folder's arrow keeps clear of its
// icon), so the mask's switches have room as 16 px check boxes in place of 12 px switches: asked for as "Shift the layer preview to the
// left to make space for the new buttons". It is the boxes' growth, so the mask's thumbnail and the name stay where they were.
constexpr Theme::Px kThumbPullback = Theme::kSpace1;
// A folder's open or folded arrow, px at 100 % (component metrics): half its base and its depth to the tip.
constexpr Theme::Px kArrowHalfBase{4};   // component metric, described above
constexpr Theme::Px kArrowBack{2};       // component metric, described above
constexpr Theme::Px kArrowTip{3};        // component metric, described above
constexpr Theme::Px kFolderIcon{26};  // px: a folder in the thumbnail's place (component metric)

// The "fx" mark of a layer that shows layer styles, at the right end of the name's line, px at 100 % (component metrics): the approved
// mock's.
constexpr Theme::Px kStylesMarkWidth{20};  // component metric, described above
constexpr Theme::Px kStylesMarkHeight{16};  // component metric, described above
constexpr Theme::Px kStylesMarkInset = Theme::kSpace2;  // from the row's right edge
constexpr Theme::Px kStylesMarkGap = Theme::kSpace1;  // between a shortened name and the mark

struct RowRects {
    QRect visibleBox;  // the visibility check box, on top
    QRect lockBox;     // the lock check box, under it
    QRect arrow;
    QRect thumb;
    QRect maskSwitch;
    QRect maskLink;
    QRect mask;
    QRect text;
    QRect stylesMark;
};

// Which of a row's check boxes, or its fx mark, the pointer is over, for its hover frame.
enum class RowBox {
    None,
    Visible,
    Lock,
    MaskOn,
    MaskLink,
    Styles
};

// The name's line, `name` px high, in a row's text, the blend mode's line of `mode` px under it, the pair centred in the row.
QRect nameLine(const QRect& text, int name, int mode) {
    return {text.left(), text.top() + (text.height() - name - mode) / 2, text.width(), name};
}

// `row` is the row's own box (rowBox), already moved in for its depth.
RowRects rowRects(const QRect& row, bool hasMask, bool hasStyles) {
    RowRects r;
    const int cy = row.top() + row.height() / 2;
    int x = row.left() + kMargin;
    const int boxesTop = cy - (2 * kCheckSize + kCheckGap) / 2;
    r.visibleBox = QRect(x + (kCheckColumn - kCheckSize) / 2 + kCheckShift, boxesTop, kCheckSize, kCheckSize);
    r.lockBox = r.visibleBox.translated(0, kCheckSize + kCheckGap);
    x += kCheckColumn + kTextGap;
    r.arrow = QRect(x, row.top(), kArrowWidth, row.height());
    x += kArrowWidth - kThumbPullback;
    r.thumb = QRect(x, cy - LayerTreeModel::kThumbSize / 2, LayerTreeModel::kThumbSize, LayerTreeModel::kThumbSize);
    x = r.thumb.right() + 1;
    if (hasMask) {
        x += kMaskGap;
        // Stacked as the visibility and lock boxes are, the mask's on box beside the first, its link box beside the second.
        r.maskSwitch = QRect(x, boxesTop, kCheckSize, kCheckSize);
        r.maskLink = r.maskSwitch.translated(0, kCheckSize + kCheckGap);
        x += kCheckSize + kMaskGap;
        r.mask = QRect(x, r.thumb.top(), LayerTreeModel::kThumbSize, LayerTreeModel::kThumbSize);
        x = r.mask.right() + 1;
    } else {
        x += kThumbPullback;  // the name where it was, as on a row with a mask
    }
    x += kTextGap;
    const int right = row.right() - kMargin;
    r.text = QRect(x, row.top(), std::max(0, right - x + 1), row.height());
    if (hasStyles) {
        const QRect name = nameLine(r.text, QFontMetrics(Theme::font(Theme::TextRole::Body)).height(),
                                    QFontMetrics(Theme::font(Theme::TextRole::Caption)).height());
        r.stylesMark = QRect(row.right() + 1 - kStylesMarkInset - kStylesMarkWidth, name.top() + (name.height() - kStylesMarkHeight) / 2,
                             kStylesMarkWidth, kStylesMarkHeight);
    }
    return r;
}

RowBox boxAt(const RowRects& r, const QPoint& pos) {
    if (r.visibleBox.contains(pos))
        return RowBox::Visible;
    if (r.lockBox.contains(pos))
        return RowBox::Lock;
    if (r.maskSwitch.contains(pos))
        return RowBox::MaskOn;
    if (r.maskLink.contains(pos))
        return RowBox::MaskLink;
    if (r.stylesMark.contains(pos))
        return RowBox::Styles;
    return RowBox::None;
}

int depthOf(const QModelIndex& index) {
    int depth = 0;
    for (QModelIndex p = index.parent(); p.isValid(); p = p.parent())
        ++depth;
    return depth;
}

// A row's own box: the list's row moved in by kNestIndent for each folder it is inside. As wide as the list (`listWidth`, the
// viewport's) less that while the rows fit; as wide as the list while it scrolls sideways, its column (`row`) then wider than the list.
QRect rowBox(const QRect& row, const QModelIndex& index, int listWidth) {
    const int depth = depthOf(index);
    const bool scrolls = row.width() > listWidth;
    return {row.left() + depth * kNestIndent, row.top(), listWidth - (scrolls ? 0 : depth * kNestIndent), row.height()};
}

RowRects rowRectsFor(const QRect& row, const QModelIndex& index, int listWidth) {
    return rowRects(rowBox(row, index, listWidth), index.data(LayerTreeModel::HasMaskRole).toBool(),
                    index.data(LayerTreeModel::StylesRole).toBool());
}

// The list's width a delegate's row is drawn in: its view's viewport, narrower than the row when deep rows widen the list.
int listWidthOf(const QStyleOptionViewItem& option) {
    const auto* view = qobject_cast<const QAbstractItemView*>(option.widget);
    return view ? view->viewport()->width() : option.rect.width();
}

// A folder the row is inside is hidden, so the row isn't shown on the canvas whatever its own box says.
bool insideHiddenFolder(const QModelIndex& index) {
    for (QModelIndex p = index.parent(); p.isValid(); p = p.parent())
        if (!p.data(LayerTreeModel::VisibleRole).toBool())
            return true;
    return false;
}

void drawChecker(QPainter* p, const QRect& r) {
    components::paintChecker(*p, r, kChecker, Theme::kCheckerLight, Theme::kCheckerDark);
}

}

class LayerItemDelegate : public QStyledItemDelegate {
public:
    explicit LayerItemDelegate(QObject* parent = nullptr)
        : QStyledItemDelegate(parent),
          m_visible(QStringLiteral(":/icons/visible.svg")),
          m_lock(QStringLiteral(":/icons/lock.svg")),
          m_folder(QStringLiteral(":/icons/folder.svg")),
          m_folderOpen(QStringLiteral(":/icons/folder-open.svg")),
          m_maskOn(QStringLiteral(":/icons/mask-on-dot.svg")),
          m_maskLink(QStringLiteral(":/icons/mask-link.svg")) {}

    QSize sizeHint(const QStyleOptionViewItem&, const QModelIndex&) const override { return {160, kRowHeight}; }
    void setDimmed(bool dimmed) { m_dimmed = dimmed; }
    // Shift or Ctrl held (LayerPanel::eventFilter): the row's boxes and fold arrow, which don't act then, are drawn as a disabled
    // check box and arrow are, without a hover frame, so it shows that clicking them does nothing.
    void setKeysHeld(bool held) { m_keysHeld = held; }
    bool keysHeld() const { return m_keysHeld; }

    // The check box or fx mark under the pointer (LayerTreeView::trackHover), drawn with the style's hover frame.
    struct BoxHover {
        QPersistentModelIndex row;
        RowBox box = RowBox::None;
    };
    const BoxHover& hover() const { return m_hover; }
    void setHover(const BoxHover& hover) { m_hover = hover; }
    // Rows dragged: nothing is drawn as hovered, so only the drop's own marks show where they would land.
    void setRowsDragged(bool dragged) { m_rowsDragged = dragged; }

    void paint(QPainter* p, const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        const bool folder = index.data(LayerTreeModel::IsFolderRole).toBool();
        const bool chosen = index.data(LayerTreeModel::IsCurrentRole).toBool() || (option.state & QStyle::State_Selected);
        // The list greyed (LayerPanel::setFramesSelected, setOnBlock): no row chosen, its marks faded as a disabled icon is, its text
        // disabled.
        const bool enabled = option.state & QStyle::State_Enabled;
        const bool highlighted = chosen && !m_dimmed && enabled;
        const bool visible = index.data(LayerTreeModel::VisibleRole).toBool();
        const QRect box = rowBox(option.rect, index, listWidthOf(option));
        const RowRects r = rowRectsFor(option.rect, index, listWidthOf(option));

        p->save();
        if (enabled && (chosen || (!m_rowsDragged && (option.state & QStyle::State_MouseOver)))) {
            const double radius = Theme::metric(Theme::Metric::Radius);
            p->setRenderHint(QPainter::Antialiasing);
            p->setPen(Qt::NoPen);
            p->setBrush(Theme::color(highlighted ? Token::Selected : Token::Hover));
            p->drawRoundedRect(QRectF(box).adjusted(kFillInset, kFillInset, -kFillInset, -kFillInset), radius, radius);
            p->setRenderHint(QPainter::Antialiasing, false);
        }

        if (index.data(LayerTreeModel::ClippingRole).toBool())
            p->fillRect(box.left() + 1, box.top() + 1, kClipBarWidth, box.height() - 2, QColor::fromRgba(Theme::kClipBar));

        const bool boxesAct = enabled && !m_keysHeld;
        const RowBox hovered = boxesAct && !m_rowsDragged && m_hover.row == index ? m_hover.box : RowBox::None;
        drawCheckBox(p, option, r.visibleBox, hovered == RowBox::Visible, boxesAct);
        drawCheckBox(p, option, r.lockBox, hovered == RowBox::Lock, boxesAct);
        if (!boxesAct)
            p->setOpacity(DoodleboldStyle::kDisabledIconOpacity);
        if (visible)
            m_visible.paint(p, glyphIn(r.visibleBox));
        if (index.data(LayerTreeModel::LockedRole).toBool())
            m_lock.paint(p, glyphIn(r.lockBox));
        if (enabled)
            p->setOpacity(1.0);  // only the boxes faded while the keys are held

        // Hidden itself or inside a hidden folder, at any depth: either way it isn't shown on the canvas. Its boxes, drawn above, keep
        // its own visibility.
        if ((!visible || insideHiddenFolder(index)) && enabled)
            p->setOpacity(kHiddenRowOpacity);
        if (folder)
            drawArrow(p, r.arrow, option.state & QStyle::State_Open,
                      !boxesAct && enabled ? Token::TextDisabled
                      : highlighted        ? Token::SelectedText
                                           : Token::TextMuted);

        if (folder) {
            const QRect icon =
                QRect(QPoint(), QSize(kFolderIcon, kFolderIcon)).translated(r.thumb.center() - QPoint(kFolderIcon / 2, kFolderIcon / 2));
            (option.state & QStyle::State_Open ? m_folderOpen : m_folder).paint(p, icon);
        } else {
            drawThumbnail(p, r.thumb, qvariant_cast<QImage>(index.data(Qt::DecorationRole)));
        }
        if (index.data(LayerTreeModel::HasMaskRole).toBool())
            drawMask(p, option, r, index, hovered, boxesAct);

        if (!enabled)
            p->setOpacity(1.0);  // TextDisabled is the faded text's own colour
        drawTexts(p, option, index, r, highlighted);
        if (!r.stylesMark.isNull())
            drawStylesMark(p, r.stylesMark, hovered == RowBox::Styles, boxesAct);
        p->restore();
    }

    QWidget* createEditor(QWidget* parent, const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        QWidget* editor = QStyledItemDelegate::createEditor(parent, option, index);
        if (auto* edit = qobject_cast<QLineEdit*>(editor))
            limitCharacters(edit, kMaxLayerNameLength);
        return editor;
    }

    void setEditorData(QWidget* editor, const QModelIndex& index) const override {
        QStyledItemDelegate::setEditorData(editor, index);
        if (auto* edit = qobject_cast<QLineEdit*>(editor))
            edit->selectAll();
    }

    void updateEditorGeometry(QWidget* editor, const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        const QRect text = rowRectsFor(option.rect, index, listWidthOf(option)).text;
        const int h = editor->sizeHint().height();
        editor->setGeometry(text.left(), text.top() + (text.height() - h) / 2, text.width(), h);
    }

private:
    // An empty box as the style draws a check box, never ticked: a ticked one's accent fill would vanish on the chosen row's own
    // blue, so a ticked box shows its glyph (glyphIn) instead.
    static void drawCheckBox(QPainter* p, const QStyleOptionViewItem& option, const QRect& box, bool hovered, bool acts) {
        QStyleOption check;
        check.rect = box;
        check.state = QStyle::State_Off;
        if (acts)
            check.state |= QStyle::State_Enabled;
        if (hovered)
            check.state |= QStyle::State_MouseOver;
        const QStyle* style = option.widget ? option.widget->style() : QApplication::style();
        style->drawPrimitive(QStyle::PE_IndicatorCheckBox, &check, p, option.widget);
    }

    static QRect glyphIn(const QRect& box) { return box.adjusted(kGlyphInset, kGlyphInset, -kGlyphInset, -kGlyphInset); }

    static void drawArrow(QPainter* p, const QRect& area, bool open, Token colour) {
        const QPoint c = area.center();
        p->setRenderHint(QPainter::Antialiasing);
        p->setPen(Qt::NoPen);
        p->setBrush(Theme::color(colour));
        if (open)
            p->drawPolygon(
                QPolygon({c + QPoint(-kArrowHalfBase, -kArrowBack), c + QPoint(kArrowHalfBase, -kArrowBack), c + QPoint(0, kArrowTip)}));
        else
            p->drawPolygon(
                QPolygon({c + QPoint(-kArrowBack, -kArrowHalfBase), c + QPoint(-kArrowBack, kArrowHalfBase), c + QPoint(kArrowTip, 0)}));
        p->setRenderHint(QPainter::Antialiasing, false);
    }

    // The canvas fitted and centred in the square, which is Base past its edge, so every thumbnail is the same size whatever the
    // canvas's shape: asked for as "the same amount of background regardless of the canvas size".
    static void drawThumbnail(QPainter* p, const QRect& box, const QImage& image) {
        if (image.isNull())
            return;
        p->fillRect(box, Theme::color(Token::Base));
        QRect img(QPoint(), image.size());
        img.moveCenter(box.center());
        drawChecker(p, img);
        p->drawImage(img.topLeft(), image);
    }

    // The mask's switches are check boxes as the visibility and lock boxes are: empty when off, their glyph in them when on.
    void drawMask(QPainter* p, const QStyleOptionViewItem& option, const RowRects& r, const QModelIndex& index, RowBox hovered,
                  bool boxesAct) const {
        drawCheckBox(p, option, r.maskSwitch, hovered == RowBox::MaskOn, boxesAct);
        drawCheckBox(p, option, r.maskLink, hovered == RowBox::MaskLink, boxesAct);
        const double opacity = p->opacity();
        if (boxesAct != bool(option.state & QStyle::State_Enabled))  // keys held: faded as a disabled icon (the greyed list is already)
            p->setOpacity(opacity * DoodleboldStyle::kDisabledIconOpacity);
        if (index.data(LayerTreeModel::MaskEnabledRole).toBool())
            m_maskOn.paint(p, glyphIn(r.maskSwitch));
        if (index.data(LayerTreeModel::MaskLinkedRole).toBool())
            m_maskLink.paint(p, glyphIn(r.maskLink));
        p->setOpacity(opacity);
        const QImage image = qvariant_cast<QImage>(index.data(LayerTreeModel::MaskThumbRole));
        if (image.isNull())
            return;
        const QRectF square = onWholeDevicePixels(*p, r.mask);
        p->fillRect(square, Theme::color(Token::Base));  // as the layer's thumbnail (drawThumbnail)
        QRect img(QPoint(), image.size());
        img.moveCenter(r.mask.center());
        p->save();
        p->setClipRect(square, Qt::IntersectClip);
        p->drawImage(img.topLeft(), image);
        p->restore();
        if (index.data(LayerTreeModel::MaskTargetRole).toBool()) {  // no frame otherwise, as the layer's thumbnail has none
            // Inside the square, its outer edge on the square's edge, so it never stands past the row's fill: asked for as "its popping
            // out of the layer border. It should instead stay inside of it". Mitred, so its corners are whole: the default bevel left
            // each outer corner pixel half the mask's.
            const double width = onWholeDevicePixels(*p, Theme::kBorderStrong);
            const double half = width / 2.0;  // the frame is crisp with its middle half its width inside
            p->setRenderHint(QPainter::Antialiasing);
            p->setBrush(Qt::NoBrush);
            p->setPen(QPen(QColor::fromRgba(Theme::kMaskFrame), width, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
            p->drawRect(square.adjusted(half, half, -half, -half));
            p->setRenderHint(QPainter::Antialiasing, false);
        }
    }

    // The part of `square` on whole device pixels. On a screen scaled part way (125 %) the square's edges fall inside device pixels,
    // which the fill and the picture cover whole and the smoothed frame only in part, so the mask showed past the frame: "some white
    // bleeding through the mask on the preview". The fill, the picture and the frame's outer edge all keep to this.
    static QRectF onWholeDevicePixels(const QPainter& p, const QRect& square) {
        const QTransform& toDevice = p.deviceTransform();
        const QRectF device = toDevice.mapRect(QRectF(square));
        const QRectF whole(QPointF(std::ceil(device.left()), std::ceil(device.top())),
                           QPointF(std::floor(device.right()), std::floor(device.bottom())));
        return toDevice.inverted().mapRect(whole);
    }

    // `width` rounded to whole device pixels, half up as the UI size rounds, and never under one: on a screen scaled part way the
    // frame's 2 px would be 2.5 device px at 125 %, leaving a part-covered pixel inside the frame. Asked for as "Yes, whole pixels".
    static double onWholeDevicePixels(const QPainter& p, double width) {
        const double scale = p.deviceTransform().m11();
        return std::max(1.0, std::round(width * scale)) / scale;
    }

    // Whole on a hidden layer's row, as its check boxes are: it still opens the dialog.
    static void drawStylesMark(QPainter* p, const QRect& mark, bool hovered, bool acts) {
        p->setOpacity(acts ? 1.0 : DoodleboldStyle::kDisabledIconOpacity);
        p->setRenderHint(QPainter::Antialiasing);
        p->setPen(QPen(Theme::color(Token::BorderStrong), Theme::kBorder));
        p->setBrush(Theme::color(hovered ? Token::Pressed : Token::Base));
        const double half = Theme::kBorder / 2.0;
        p->drawRoundedRect(QRectF(mark).adjusted(half, half, -half, -half), Theme::kRadiusXs, Theme::kRadiusXs);
        p->setRenderHint(QPainter::Antialiasing, false);
        p->setPen(Theme::color(Token::Text));
        p->setFont(Theme::font(Theme::TextRole::Caption));
        p->drawText(mark, Qt::AlignCenter, tr("fx"));
    }

    static void drawTexts(QPainter* p, const QStyleOptionViewItem& option, const QModelIndex& index, const RowRects& r, bool onSelected) {
        const QFont modeFont = Theme::font(Theme::TextRole::Caption);
        const QFontMetrics nameMetrics(option.font);
        const QFontMetrics modeMetrics(modeFont);
        const QRect nameRect = nameLine(r.text, nameMetrics.height(), modeMetrics.height());
        const QRect modeRect(r.text.left(), nameRect.bottom() + 1, r.text.width(), modeMetrics.height());

        const bool enabled = option.state & QStyle::State_Enabled;
        p->setPen(Theme::color(!enabled ? Token::TextDisabled : onSelected ? Token::SelectedText : Token::Text));
        QRect name = nameRect;
        if (!r.stylesMark.isNull())
            name.setRight(r.stylesMark.left() - 1 - kStylesMarkGap);
        if (index.data(LayerTreeModel::IsTextRole).toBool()) {
            QFont t = option.font;
            t.setWeight(QFont::DemiBold);
            t.setStyleHint(QFont::Serif);
            t.setFamily(QStringLiteral("serif"));
            p->setFont(t);
            const int w = QFontMetrics(t).horizontalAdvance(QLatin1Char('T')) + 3;
            p->drawText(QRect(name.left(), name.top(), w, name.height()), Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("T"));
            name.setLeft(name.left() + w);
        }
        p->setFont(option.font);
        p->drawText(name, Qt::AlignLeft | Qt::AlignVCenter,
                    nameMetrics.elidedText(index.data(Qt::DisplayRole).toString(), Qt::ElideRight, std::max(0, name.width())));
        const QColor muted = Theme::color(!enabled ? Token::TextDisabled : onSelected ? Token::SelectedText : Token::TextMuted);
        p->setFont(modeFont);
        p->setPen(muted);
        const QString mode = modeMetrics.elidedText(index.data(LayerTreeModel::ModeTextRole).toString(), Qt::ElideRight, modeRect.width());
        p->drawText(modeRect, Qt::AlignLeft | Qt::AlignVCenter, mode);
        if (index.data(LayerTreeModel::PaperRole).toBool()) {
            const int x = modeRect.left() + modeMetrics.horizontalAdvance(mode) + modeMetrics.horizontalAdvance(QLatin1Char(' '));
            p->setPen(Theme::color(onSelected ? Token::SelectedText : Token::Success));
            p->drawText(QRect(x, modeRect.top(), std::max(0, modeRect.right() - x + 1), modeRect.height()),
                        Qt::AlignLeft | Qt::AlignVCenter, tr("Pap"));
        }
    }

    QIcon m_visible, m_lock, m_folder, m_folderOpen, m_maskOn, m_maskLink;
    bool m_dimmed = false;  // LayerPanel::setCurrentDimmed: the chosen rows drawn with the hover fill
    bool m_keysHeld = false;  // setKeysHeld
    bool m_rowsDragged = false;  // setRowsDragged
    BoxHover m_hover;
};

// Where a row dragged in the layer list lands, as Qt's item views place a drop: within this many px of a row's top or bottom edge, its
// height divided by kDropEdgeShare and held between kDropEdgeLeast and kDropEdgeMost, above or below it; between, onto it when it is a
// folder. The same numbers as Qt's, so the layers land where the mouse's drag put them before it moved into the list.
constexpr double kDropEdgeShare = 5.5;
constexpr Theme::Px kDropEdgeLeast{2};  // px (component metric)
constexpr Theme::Px kDropEdgeMost{12};  // px (component metric)
// The drop bar, a kBorderStrong line with a ring at its left end, as in the approved mock.
constexpr Theme::Px kDropRing = Theme::kSpace2;  // the ring's width
constexpr Theme::Px kDropRingInset{3};  // component metric: the ring's left edge from the left of the rows of the level it stands for
constexpr Theme::Px kDropBarRightInset = Theme::kSpace1;  // the line's end from those rows' right
// A folder's row that takes the drop is filled with the bar's colour at this opacity, inside its outline: the approved mock's.
constexpr float kDropFillOpacity = 0.15F;
// The list scrolls when the pointer is within its autoScrollMargin of the top or bottom edge, as Qt's drag did (feedback: "Add both
// back"). How often it scrolls a step while the pointer is held at its edge: Qt's own item views' intervals, a row a step when the list
// scrolls by rows and a pixel step when it scrolls by pixels, so it scrolls as fast as the mouse's drag did.
constexpr int kAutoScrollByRowMs = 150;
constexpr int kAutoScrollByPixelMs = 50;

// The layer list moves its rows itself, with the mouse and with the pen alike, rather than through Qt's drag and drop (QDrag): that
// goes through the window system, and on Wayland a pen, which speaks the tablet protocol rather than the pointer's, can't start one
// (feedback: "When using the pen, i cant drag the layers up and down"). The drop is the model's own, as before: one undo step,
// several rows together, into and out of folders, refused where a folder would go inside itself. Past the list's edges the panel shows
// the drag and takes the drop (LayerPanel::showDrag, dropOutside).
class LayerTreeView : public QTreeView {
public:
    explicit LayerTreeView(QWidget* parent) : QTreeView(parent) {
        header()->setStretchLastSection(false);  // the column's width is set in updateGeometries
        m_autoScroll.setSingleShot(false);
        connect(&m_autoScroll, &QTimer::timeout, this, [this] { scrollTowardsPointer(); });
    }

    std::function<void(LayerId, Qt::KeyboardModifiers, bool mask)> selectFromLayer;
    std::function<void(LayerId, bool mask)> chooseTarget;
    // Back to the current layer's pixels from its mask (a thumbnail Shift+clicked).
    std::function<void()> leaveMask;
    std::function<void(const QModelIndex&)> openStyles;  // its fx mark was pressed
    // A drag of rows began, moved or ended.
    std::function<void()> moveChanged;
    // These rows were let go outside the list, at `pos` in its viewport.
    std::function<void(const std::vector<LayerId>& layers, const QPoint& pos)> droppedOutside;
    // Beside the list and taking its rows: the list doesn't scroll while they are dragged over it.
    const QWidget* dropButtons = nullptr;

    bool moving() const { return m_move != nullptr; }
    QPoint movePointer() const { return m_move->pointer; }  // of the drag under way, in the viewport
    // As Qt's drag did on Escape: the rows stay where they were.
    void cancelMove() {
        endMove();
        m_pressTaken = true;  // still pressed: its next moves would drag them again
    }
    // True when `event`, wherever in the program it goes, shows that the drag under way was let go without the list being told, as when a
    // message opened over it: a new press, or a move with nothing pressed. The pen's drag goes by the pen's events alone, since some
    // desktops (COSMIC) move the mouse with the pen, its button up.
    bool letGoUnseen(const QEvent& event) const {
        if (!m_move)
            return false;
        switch (event.type()) {
        case QEvent::MouseButtonPress: return !m_move->byPen && static_cast<const QMouseEvent&>(event).button() == Qt::LeftButton;
        case QEvent::MouseMove: return !m_move->byPen && !(static_cast<const QMouseEvent&>(event).buttons() & Qt::LeftButton);
        case QEvent::TabletPress: return m_move->byPen;
        case QEvent::TabletMove: {
            const auto& pen = static_cast<const QTabletEvent&>(event);
            return m_move->byPen && pen.buttons() == Qt::NoButton && pen.pressure() <= 0.0;
        }
        default: return false;
        }
    }

    // Choosing or revealing a row keeps the list where it was scrolled sideways: Qt's own scrollTo returns it to the left whenever the
    // column is wider than the list.
    void scrollTo(const QModelIndex& index, ScrollHint hint = EnsureVisible) override {
        const int sideways = horizontalScrollBar()->value();
        QTreeView::scrollTo(index, hint);
        horizontalScrollBar()->setValue(sideways);
    }

protected:
    // The one column is as wide as the list while the rows fit it. With a row deeper than kFittedDepth shown, it is wider by the
    // deepest row's indent, so that row is the list's full width too: the list's sideways range. Folding the deep rows away narrows it
    // again, and the list returns to its left.
    void updateGeometries() override {
        if (model() && header()->count() > 0) {
            const int deepest = deepestShown({}, 0);
            header()->resizeSection(0, viewport()->width() + (deepest > kFittedDepth ? deepest * kNestIndent : 0));
        }
        QTreeView::updateGeometries();
    }

    // Shift and the wheel scroll the list sideways ("Its a feature that must be implemented via shift and wheel"). The turn goes to the
    // sideways bar without Shift, which a scroll bar takes as a page a notch.
    void wheelEvent(QWheelEvent* event) override {
        if (!(event->modifiers() & Qt::ShiftModifier)) {
            QTreeView::wheelEvent(event);
            return;
        }
        QWheelEvent sideways(event->position(), event->globalPosition(), event->pixelDelta(), event->angleDelta(), event->buttons(),
                             event->modifiers() & ~Qt::ShiftModifier, event->phase(), event->inverted(), event->source());
        QCoreApplication::sendEvent(horizontalScrollBar(), &sideways);
        event->setAccepted(sideways.isAccepted());
    }

    // The mouse: Qt's item view decides when a press has become a drag, past the drag distance on a selected row, as before.
    void startDrag(Qt::DropActions) override { beginMove(false); }

    void mouseMoveEvent(QMouseEvent* event) override {
        if (m_move) {
            trackMove(event->position().toPoint());
            event->accept();
            return;
        }
        if (m_pressTaken) {  // Qt's view never saw the press, and would start a drag of the row pressed before it from its moves
            event->accept();
            return;
        }
        // The pen's move has landed, and its mouse moves still come, made by the platform behind its tablet events. Qt's view, its
        // drag begun and ended, would take them as a selection drag over every row from the press (feedback: "When dragging a layer
        // over other layers with the pen, it selects them"). They end with the mouse release.
        if (m_penMoved) {
            event->accept();
            return;
        }
        // Pressed with Shift or Ctrl held, a row is only chosen: its moves neither drag it nor choose the rows passed over.
        if ((event->buttons() & Qt::LeftButton) && choosingKeys(m_pressKeys | event->modifiers())) {
            event->accept();
            return;
        }
        QTreeView::mouseMoveEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent* event) override {
        if (m_move && event->button() == Qt::LeftButton) {
            finishMove(event->position().toPoint());
            event->accept();
            return;
        }
        if (m_penMoved || m_pressTaken) {  // the release Qt makes from the pen's after its move landed, or of a press a switch took
            m_penMoved = m_pressTaken = false;
            setState(NoState);
            event->accept();
            return;
        }
        QTreeView::mouseReleaseEvent(event);
    }

    // The pen: its press and release go on to make the mouse's (selecting the row, the check boxes), but once it has moved the drag
    // distance on a row, its moves are the list's own, so no mouse move is made from them and nothing starts Qt's drag.
    bool viewportEvent(QEvent* event) override {
        switch (event->type()) {
        case QEvent::TabletPress:
        case QEvent::TabletMove:
        case QEvent::TabletRelease:
            // Greyed, the pen moves nothing: its events reach here though the list is off.
            if (isEnabled() && penMove(static_cast<QTabletEvent*>(event)))
                return true;
            break;
        case QEvent::HoverEnter:
        case QEvent::HoverMove: trackHover(static_cast<QHoverEvent*>(event)->position().toPoint()); break;
        case QEvent::HoverLeave: trackHover(QPoint(-1, -1)); break;  // outside every row
        case QEvent::ToolTip:
            if (showBoxTip(*static_cast<QHelpEvent*>(event)))
                return true;
            break;
        default: break;
        }
        return QTreeView::viewportEvent(event);
    }

    void paintEvent(QPaintEvent* event) override {
        QTreeView::paintEvent(event);
        if (!m_move || !m_move->drop.allowed)
            return;
        QPainter painter(viewport());
        if (m_move->drop.ontoFolder())
            paintDropFolder(painter, false);
        else
            paintDropBar(painter);
    }

    void drawRow(QPainter* p, const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        if (m_move && m_move->drop.allowed && m_move->drop.ontoFolder() && m_move->drop.parent == index)
            paintDropFolder(*p, true);  // under the row's own marks
        QTreeView::drawRow(p, option, index);
        if (m_move && std::ranges::find(m_move->ids, LayerId(index.data(LayerTreeModel::LayerIdRole).toUInt())) != m_move->ids.end())
            row_drag::fade(*p, boxOf(index));
    }

    void mousePressEvent(QMouseEvent* event) override {
        if (m_move) {  // the pen's drag under way: the platform's mouse press for it, made behind its tablet events
            event->accept();
            return;
        }
        // Or that press come after the pen's move has landed, as after a quick flick: taken, it would drag the row now there to the same
        // place, and on Delete Layer a second layer would go.
        if (m_penMoved && event->pointingDevice()->type() == QInputDevice::DeviceType::Stylus) {
            event->accept();
            return;
        }
        m_pressKeys = event->modifiers();
        m_penMoved = false;
        m_pressTaken = toggleAt(event);
        if (m_pressTaken)
            return;
        const QModelIndex index = indexAt(event->position().toPoint());
        if (event->button() == Qt::LeftButton && event->modifiers() == Qt::ShiftModifier && index.isValid()) {
            selectRowsTo(index);
            event->accept();
            return;
        }
        if (!(event->modifiers() & Qt::ShiftModifier))
            m_rangeStart = index;
        QTreeView::mousePressEvent(event);
    }

    void mouseDoubleClickEvent(QMouseEvent* event) override {
        m_pressTaken = toggleAt(event);
        if (m_pressTaken)
            return;
        const QModelIndex index = indexAt(event->position().toPoint());
        if (event->button() == Qt::LeftButton && index.isValid() &&
            rectsOf(index).text.contains(event->position().toPoint())) {
            edit(index);
            return;
        }
        QTreeView::mouseDoubleClickEvent(event);
    }

private:
    struct Drop {
        int row = -1;  // among the parent's rows; -1 onto the parent itself
        QModelIndex parent;
        QRect indicator;  // in the viewport: a line between rows or under the last, or the folder's row
        bool allowed = false;

        bool ontoFolder() const { return row < 0 && parent.isValid(); }  // without a parent, below all the rows
    };
    struct Move {
        std::unique_ptr<QMimeData> layers;
        std::vector<LayerId> ids;  // the same layers
        Drop drop;
        QPoint pointer;  // in the viewport
        bool byPen = false;
    };

    // The folder's row the layers would go into: its fill, or its outline, along the edge of the row's own fill (LayerItemDelegate).
    // Closed at the list's edges where the row goes on past them.
    void paintDropFolder(QPainter& p, bool fill) const {
        const double inset = fill ? kFillInset : kFillInset + Theme::kBorderStrong / 2.0;  // a line's middle is half its width inside
        const double radius = Theme::metric(Theme::Metric::Radius) - (inset - kFillInset);
        const QRectF row = QRectF(m_move->drop.indicator & viewport()->rect()).adjusted(inset, inset, -inset, -inset);
        QColor colour = Theme::color(Token::FocusRing);
        p.save();
        p.setRenderHint(QPainter::Antialiasing);
        if (fill) {
            colour.setAlphaF(kDropFillOpacity);
            p.setPen(Qt::NoPen);
            p.setBrush(colour);
        } else {
            p.setPen(QPen(colour, Theme::kBorderStrong));
            p.setBrush(Qt::NoBrush);
        }
        p.drawRoundedRect(row, radius, radius);
        p.restore();
    }

    // Moved in from the list's edges where it would be cut off: above the first row, below the last one shown, and scrolled sideways.
    void paintDropBar(QPainter& p) const {
        const QRect& where = m_move->drop.indicator;
        const QRect view = viewport()->rect();
        const int room = kDropRing / 2 + 1;  // from the line's middle, and a pixel for the ring's smoothed edge
        const int middle = std::clamp(where.top(), view.top() + room, std::max(view.top() + room, view.bottom() + 1 - room));
        const int left = std::max(where.left() + kDropRingInset, view.left());
        const int right = std::min(where.right(), view.right()) - kDropBarRightInset;
        const QRect line(left + kDropRing / 2, middle - Theme::kBorderStrong / 2, right - left - kDropRing / 2 + 1, Theme::kBorderStrong);
        const QColor colour = Theme::color(Token::FocusRing);
        p.fillRect(line, colour);

        const double half = (kDropRing - Theme::kBorderStrong) / 2.0;  // to the middle of the ring's own line
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(QPen(colour, Theme::kBorderStrong));
        p.setBrush(Theme::color(Token::Surface));  // the card's: the ring is open, the line ending at it
        p.drawEllipse(QPointF(left + kDropRing / 2.0, line.top() + line.height() / 2.0), half, half);
    }

    LayerItemDelegate* layerDelegate() const { return static_cast<LayerItemDelegate*>(itemDelegate()); }
    QRect boxOf(const QModelIndex& index) const { return rowBox(visualRect(index), index, viewport()->width()); }
    RowRects rectsOf(const QModelIndex& index) const { return rowRectsFor(visualRect(index), index, viewport()->width()); }

    // A row's check box under the pointer says what it does: asked for as "add tooltips when hovering over them so users know what
    // they are". Elsewhere the list shows the tip it always has.
    bool showBoxTip(const QHelpEvent& help) {
        const QModelIndex index = indexAt(help.pos());
        if (!index.isValid())
            return false;
        const RowRects r = rectsOf(index);
        const bool folder = index.data(LayerTreeModel::IsFolderRole).toBool();
        QString text;
        QRect area;
        switch (boxAt(r, help.pos())) {
        case RowBox::Visible:
            text = folder ? tr("Show or hide this folder") : tr("Show or hide this layer");
            area = r.visibleBox;
            break;
        case RowBox::Lock:
            text = folder ? tr("Lock this folder so it can't be changed") : tr("Lock this layer so it can't be changed");
            area = r.lockBox;
            break;
        case RowBox::MaskOn:
            text = tr("Turn the layer mask on or off");
            area = r.maskSwitch;
            break;
        case RowBox::MaskLink:
            text = tr("Link the mask to the layer, so moving the layer moves the mask");
            area = r.maskLink;
            break;
        case RowBox::Styles:
            text = tr("Layer Styles");
            area = r.stylesMark;
            break;
        case RowBox::None: return false;
        }
        QToolTip::showText(help.globalPos(), components::tipHtml(text), viewport(), area);
        return true;
    }

    // How many folders deep the deepest row shown under `parent` is, its rows being `depth` deep: rows in folded folders aren't shown.
    int deepestShown(const QModelIndex& parent, int depth) const {
        int deepest = 0;
        for (int row = 0; row < model()->rowCount(parent); ++row) {
            const QModelIndex index = model()->index(row, 0, parent);
            deepest = std::max(deepest, isExpanded(index) ? deepestShown(index, depth + 1) : depth);
        }
        return std::max(deepest, depth);
    }

    // The lowest row the list shows of `index` and what is open inside it.
    QModelIndex lastShown(QModelIndex index) const {
        while (isExpanded(index) && model()->rowCount(index) > 0)
            index = model()->index(model()->rowCount(index) - 1, 0, index);
        return index;
    }

    Drop dropAt(const QPoint& pos) const {
        Drop drop;
        if (!viewport()->rect().contains(pos))
            return drop;
        const QModelIndex index = indexAt(pos);
        if (!index.isValid()) {  // below the rows: the bottom of the top level, a line under the last row
            const QModelIndex lastTop = model()->index(model()->rowCount() - 1, 0);
            const QRect top = boxOf(lastTop);
            drop.indicator = QRect(top.left(), visualRect(lastShown(lastTop)).bottom() + 1, top.width(), 0);
        } else {
            const QRect rect = visualRect(index);
            const int edge = std::clamp<int>(static_cast<int>(std::lround(rect.height() / kDropEdgeShare)), kDropEdgeLeast, kDropEdgeMost);
            const bool folder = model()->flags(index) & Qt::ItemIsDropEnabled;
            const bool above = pos.y() - rect.top() < edge || (!folder && pos.y() < rect.center().y());
            const bool below = !above && (rect.bottom() - pos.y() < edge || !folder);
            // The line and the folder's frame start where the row's own box does, so they show which folder the layers land in.
            const QRect box = boxOf(index);
            if (below && isExpanded(index) && model()->rowCount(index) > 0 && !selectionModel()->isSelected(index)) {
                // Under an open folder's row is over its top layer, and the line there reads as inside it: the rows go in, at its top
                // (feedback: "I cannot drag layers into folders"). Before, they landed below everything the folder holds. A folder
                // being dragged itself (the dragged rows are the selected ones) keeps the old place, so it isn't refused inside itself.
                drop.row = 0;
                drop.parent = index;
                const QRect first = boxOf(model()->index(0, 0, index));
                drop.indicator = QRect(first.left(), box.bottom() + 1, first.width(), 0);
            } else if (above || below) {
                drop.row = index.row() + (below ? 1 : 0);
                drop.parent = index.parent();
                drop.indicator = QRect(box.left(), below ? box.bottom() + 1 : box.top(), box.width(), 0);
            } else {
                drop.parent = index;
                drop.indicator = box;
            }
        }
        drop.allowed = model()->canDropMimeData(m_move->layers.get(), Qt::MoveAction, drop.row, 0, drop.parent);
        return drop;
    }

    void beginMove(bool byPen) {
        QModelIndexList rows;
        for (const QModelIndex& index : selectedIndexes())
            if (model()->flags(index) & Qt::ItemIsDragEnabled)
                rows << index;
        // In the list's order, top first, so the rows keep their order where they land, whichever was chosen first.
        std::ranges::sort(rows, [this](const QModelIndex& a, const QModelIndex& b) { return visualRect(a).top() < visualRect(b).top(); });
        std::unique_ptr<QMimeData> layers(rows.isEmpty() ? nullptr : model()->mimeData(rows));
        if (!layers)
            return;
        m_move = std::make_unique<Move>();
        m_move->layers = std::move(layers);
        for (const QModelIndex& row : rows)
            m_move->ids.emplace_back(row.data(LayerTreeModel::LayerIdRole).toUInt());
        m_move->byPen = byPen;
        // The pen's first moves, short of the drag distance, went on as mouse moves and put Qt's view in its own drag state, which
        // nothing of Qt's ends once the move is the list's: it would draw its drop indicator, from an empty place, as a dot at the
        // list's corner. The mouse's drag leaves that state as this returns.
        setState(NoState);
        layerDelegate()->setRowsDragged(true);
        // The list keeps the pointer until it is let go, so its cursor shows over the buttons too.
        viewport()->setCursor(row_drag::cursor(viewport()->devicePixelRatioF()));
        viewport()->update();
        if (moveChanged)
            moveChanged();
    }

    void trackMove(const QPoint& pos) {
        m_move->pointer = pos;
        m_move->drop = dropAt(pos);
        const bool atEdge = !overDropButtons(pos) && (pos.y() < autoScrollMargin() || pos.y() >= viewport()->height() - autoScrollMargin());
        if (atEdge && !m_autoScroll.isActive())
            m_autoScroll.start(verticalScrollMode() == ScrollPerItem ? kAutoScrollByRowMs : kAutoScrollByPixelMs);
        else if (!atEdge)
            m_autoScroll.stop();
        viewport()->update();
        if (moveChanged)
            moveChanged();
    }

    bool overDropButtons(const QPoint& pos) const {
        return dropButtons && dropButtons->rect().contains(dropButtons->mapFromGlobal(viewport()->mapToGlobal(pos)));
    }

    // A step towards the edge the pointer is held at, and the drop under the pointer again, as the rows moved beneath it.
    void scrollTowardsPointer() {
        if (!m_move) {
            m_autoScroll.stop();
            return;
        }
        QScrollBar* bar = verticalScrollBar();
        const bool up = m_move->pointer.y() < autoScrollMargin();
        bar->setValue(bar->value() + (up ? -bar->singleStep() : bar->singleStep()));
        trackMove(m_move->pointer);
    }

    void finishMove(const QPoint& pos) {
        const Drop drop = dropAt(pos);
        const std::unique_ptr<Move> move = std::move(m_move);
        endMove();
        if (drop.allowed)
            model()->dropMimeData(move->layers.get(), Qt::MoveAction, drop.row, 0, drop.parent);
        else if (droppedOutside && !viewport()->rect().contains(pos))
            droppedOutside(move->ids, pos);
    }

    void endMove() {
        m_autoScroll.stop();
        m_move.reset();
        layerDelegate()->setRowsDragged(false);
        setState(NoState);
        viewport()->unsetCursor();
        viewport()->update();
        if (moveChanged)
            moveChanged();
    }

    // True when the pen's event is the list's move and taken here.
    bool penMove(QTabletEvent* event) {
        const QPoint pos = event->position().toPoint();
        if (event->type() == QEvent::TabletPress) {
            m_penDown = event->button() == Qt::LeftButton;
            m_penKeys = event->modifiers();
            m_penPressed = pos;
            m_penRow = indexAt(pos);
            // The mouse release that ends the last press may never have come (a message opened over the list): this press is its own.
            m_penMoved = m_pressTaken = false;
            return false;
        }
        if (event->type() == QEvent::TabletRelease) {
            m_penDown = false;
            if (!m_move)
                return false;
            finishMove(pos);
            m_penMoved = true;
            event->ignore();  // Qt still makes the mouse's release from it, which ends the press it began
            return false;
        }
        if (!m_move && m_penDown && !m_pressTaken && m_penRow.isValid() && !choosingKeys(m_penKeys | event->modifiers()) &&
            (pos - m_penPressed).manhattanLength() > QApplication::startDragDistance() &&
            (model()->flags(m_penRow) & Qt::ItemIsDragEnabled)) {
            if (!selectionModel()->isSelected(m_penRow))  // the mouse's press selects it; a pen's press without one, here
                selectionModel()->setCurrentIndex(m_penRow, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
            beginMove(true);
        }
        if (!m_move)
            return false;
        trackMove(pos);
        event->accept();
        return true;
    }

    std::unique_ptr<Move> m_move;  // a drag of rows under way
    QTimer m_autoScroll;  // runs while the pointer is held at the list's top or bottom edge during a drag
    bool m_penDown = false;
    QPoint m_penPressed;
    QPersistentModelIndex m_penRow;
    bool m_penMoved = false;  // the pen's move landed; the mouse events made from it until the release are the move's, not a click
    bool m_pressTaken = false;  // a switch in the row (a check box, the mask's) took the press: no drag comes of it
    Qt::KeyboardModifiers m_pressKeys;  // held at the mouse's press
    Qt::KeyboardModifiers m_penKeys;  // held at the pen's press

    // While Shift or Ctrl is held a click on a row only chooses rows (Shift a range, Ctrl one more or less): it drags nothing, and the
    // row's boxes and fold arrow don't act (asked for as "Ignore clicks to any of the layer card buttons" while Shift is held, and the
    // same for Ctrl).
    static bool choosingKeys(Qt::KeyboardModifiers keys) { return keys & (Qt::ShiftModifier | Qt::ControlModifier); }

    // Every row shown from the last row clicked without Shift to `index`. Qt's own Shift+click selected only the clicked row
    // when the range went into a folder here.
    void selectRowsTo(const QModelIndex& index) {
        QModelIndex first =
            m_rangeStart.isValid() && selectionModel()->isSelected(m_rangeStart) ? QModelIndex(m_rangeStart) : currentIndex();
        QModelIndex last = index;
        if (!first.isValid())
            first = index;
        if (visualRect(first).top() > visualRect(last).top())
            std::swap(first, last);
        QItemSelection rows;
        for (QModelIndex row = first; row.isValid(); row = indexBelow(row)) {
            rows.select(row, row);
            if (row == last)
                break;
        }
        selectionModel()->setCurrentIndex(index, QItemSelectionModel::NoUpdate);
        selectionModel()->select(rows, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    }

    QPersistentModelIndex m_rangeStart;

    // Qt repaints a row when the pointer comes onto it or leaves it, not as it moves within it: the rows whose hovered check box
    // changed are repainted here.
    void trackHover(const QPoint& pos) {
        LayerItemDelegate* delegate = layerDelegate();
        const QModelIndex index = indexAt(pos);
        const RowBox box = index.isValid() ? boxAt(rectsOf(index), pos) : RowBox::None;
        const QModelIndex row = box == RowBox::None ? QModelIndex() : index;
        const QModelIndex was = delegate->hover().row;
        if (was == row && delegate->hover().box == box)
            return;
        delegate->setHover({row, box});
        update(was);
        update(row);
    }

    bool toggleAt(QMouseEvent* event) {
        const QPoint pos = event->position().toPoint();
        const QModelIndex index = indexAt(pos);
        if (event->button() != Qt::LeftButton || !index.isValid())
            return false;
        const RowRects r = rectsOf(index);
        const LayerId id(index.data(LayerTreeModel::LayerIdRole).toUInt());
        const bool onThumb = r.thumb.contains(pos), onMask = r.mask.contains(pos);
        if ((event->modifiers() & Qt::ControlModifier) && (onThumb || onMask) && selectFromLayer) {
            selectFromLayer(id, event->modifiers(), onMask);
        } else if (choosingKeys(event->modifiers())) {
            // Shift on a thumbnail switches nothing, and a mask being edited is let go ("If the mask is selected, deselect it").
            if ((onThumb || onMask) && leaveMask && event->type() == QEvent::MouseButtonPress)
                leaveMask();
            return false;  // the row chosen, as Shift or Ctrl chooses it
        } else if (r.maskSwitch.contains(pos)) {
            model()->setData(index, !index.data(LayerTreeModel::MaskEnabledRole).toBool(), LayerTreeModel::MaskEnabledRole);
        } else if (r.maskLink.contains(pos)) {
            model()->setData(index, !index.data(LayerTreeModel::MaskLinkedRole).toBool(), LayerTreeModel::MaskLinkedRole);
        } else if ((onMask || (onThumb && index.data(LayerTreeModel::HasMaskRole).toBool())) && chooseTarget &&
                   event->type() == QEvent::MouseButtonPress) {
            chooseTarget(id, onMask);
            return false;  // the stock press still selects the row (and may start a drag)
        } else if (r.visibleBox.contains(pos)) {
            model()->setData(index, !index.data(LayerTreeModel::VisibleRole).toBool(), LayerTreeModel::VisibleRole);
        } else if (r.lockBox.contains(pos)) {
            model()->setData(index, !index.data(LayerTreeModel::LockedRole).toBool(), LayerTreeModel::LockedRole);
        } else if (r.stylesMark.contains(pos)) {
            // A double click's second press falls on the dialog the first opened, or here as it opens: once is enough.
            if (openStyles && event->type() == QEvent::MouseButtonPress)
                openStyles(index);
        } else if (index.data(LayerTreeModel::IsFolderRole).toBool() && r.arrow.contains(pos)) {
            setExpanded(index, !isExpanded(index));
        } else {
            return false;
        }
        event->accept();
        return true;
    }
};

LayerPanel::LayerPanel(QWidget* parent) : QWidget(parent) {
    m_model = new LayerTreeModel(this);

    m_controls = new QWidget(this);

    m_modeCombo = new QComboBox(m_controls);
    m_modeCombo->setObjectName(QStringLiteral("blendModeCombo"));
    m_modeCombo->setMaxVisibleItems(40);

    m_opacityBar = new ValueBar(m_controls);
    m_opacityBar->setObjectName(QStringLiteral("opacityBar"));
    m_opacityBar->setRange(0, 100);
    m_opacityBar->setSuffix(QStringLiteral("%"));

    m_preserveCheck = new QCheckBox(tr("Preserve Opacity"), m_controls);
    m_preserveCheck->setObjectName(QStringLiteral("preserveOpacityCheck"));
    m_clippingCheck = new QCheckBox(tr("Clipping Group"), m_controls);
    m_clippingCheck->setObjectName(QStringLiteral("clippingCheck"));
    m_lockCheck = new QCheckBox(tr("Lock"), m_controls);
    m_lockCheck->setObjectName(QStringLiteral("lockCheck"));

    auto* opacityRow = new QHBoxLayout;
    opacityRow->setSpacing(Theme::kPanelColumnGap);
    opacityRow->addWidget(new QLabel(tr("Opacity"), m_controls));
    opacityRow->addWidget(m_opacityBar, 1);
    auto* switches = new QGridLayout;
    switches->addWidget(m_preserveCheck, 0, 0);
    switches->addWidget(m_lockCheck, 0, 1);
    switches->addWidget(m_clippingCheck, 1, 0);
    auto* controlsLayout = new QVBoxLayout(m_controls);
    controlsLayout->setContentsMargins(0, 0, 0, 0);
    controlsLayout->setSpacing(Theme::compact::kRowGap);
    controlsLayout->addWidget(m_modeCombo);
    controlsLayout->addLayout(opacityRow);
    controlsLayout->addLayout(switches);

    m_buttons = new QWidget(this);
    // Two rows: nine buttons do not fit the column's width. Making things, and masks; merging, and emptying or removing.
    auto* buttonRows = new QGridLayout(m_buttons);
    buttonRows->setContentsMargins(0, 0, 0, 0);
    buttonRows->setSpacing(Theme::compact::kControlGap);
    buttonRows->setColumnStretch(3, 1);
    const auto addButton = [this, buttonRows](int row, int column, const char* icon, const QString& tip, const char* name,
                                              const char* command) {
        auto* b = new QToolButton(m_buttons);
        b->setObjectName(QString::fromLatin1(name));
        b->setIcon(QIcon(QStringLiteral(":/icons/%1.svg").arg(QString::fromLatin1(icon))));
        components::toolButton(b);
        if (command)
            button_tips::setCommandTip(b, tip, QString::fromLatin1(command));
        else
            button_tips::setButtonTip(b, tip);
        b->setAutoRaise(true);
        buttonRows->addWidget(b, row, column);
        return b;
    };
    m_newLayerButton = addButton(0, 0, "layer-new", tr("New Layer"), "newLayerButton", "layer.newNormal");
    m_newFolderButton = addButton(0, 1, "folder-new", tr("New Layer Folder"), "newFolderButton", "layer.newFolder");
    auto* duplicate = addButton(0, 2, "layer-duplicate", tr("Duplicate Layer"), "duplicateButton", "layer.copy");
    m_newMaskButton = addButton(0, 4, "mask-new", tr("New Layer Mask"), "newMaskButton", nullptr);
    m_applyMaskButton = addButton(0, 5, "mask-apply", tr("Apply Layer Mask"), "applyMaskButton", nullptr);
    auto* mergeDown = addButton(1, 0, "layer-merge-down", tr("Merge Down"), "mergeDownButton", "layer.merge");
    m_mergeButton = addButton(1, 1, "layer-merge", tr("Merge Layers"), "mergeLayersButton", "layer.merge");
    auto* clear = addButton(1, 4, "layer-clear", tr("Clear Layer"), "clearLayerButton", "layer.erase");
    m_deleteButton = addButton(1, 5, "layer-delete", tr("Delete Layer"), "deleteButton", "layer.delete");
    m_oneLayerButtons = {m_newLayerButton, mergeDown};
    m_dropButtons = {m_newLayerButton, duplicate, clear, m_deleteButton};

    m_view = new LayerTreeView(this);
    m_view->setObjectName(QStringLiteral("layerTree"));
    m_view->setModel(m_model);
    m_delegate = new LayerItemDelegate(m_view);
    m_view->setItemDelegate(m_delegate);
    m_view->setHeaderHidden(true);
    m_view->setRootIsDecorated(false);
    m_view->setIndentation(0);
    m_view->setUniformRowHeights(true);
    // Folders open and close at once ("No fold animation"). Qt animates them from the style's hint, and after every change to the layers
    // the list opens its folders again (restoreExpansion): a mouse press while that ran was taken as a selection drag, so the layer
    // dragged from it went nowhere.
    m_view->setAnimated(false);
    m_view->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_view->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_view->selectFromLayer = [this](LayerId id, Qt::KeyboardModifiers mods, bool mask) { selectionFromLayer(id, mods, mask); };
    m_view->chooseTarget = [this](LayerId id, bool mask) {
        if (!m_doc)
            return;
        m_doc->setCurrentLayer(id);
        m_doc->setMaskTarget(mask);
    };
    m_view->openStyles = [this](const QModelIndex& index) {
        // One of several chosen rows becomes the current one among them, as Ctrl leaves the others; another row is chosen alone.
        QItemSelectionModel* rows = m_view->selectionModel();
        rows->setCurrentIndex(index, rows->isSelected(index) ? QItemSelectionModel::NoUpdate
                                                             : QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        emit stylesAsked();
    };
    m_view->leaveMask = [this] {
        if (m_doc)
            m_doc->setMaskTarget(false);
    };
    m_view->dropButtons = m_buttons;
    m_view->moveChanged = [this] { showDrag(); };
    m_view->droppedOutside = [this](const std::vector<LayerId>& layers, const QPoint& pos) { dropOutside(layers, pos); };
    m_view->setEditTriggers(QAbstractItemView::NoEditTriggers);
    // Shown only while there is a sideways range, more than kFittedDepth folders deep (LayerTreeView::updateGeometries): asked for as
    // "no horizontal scrollbar at the bottom of the layer panel" when there are more than 2 nested layers.
    m_view->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    m_view->setMouseTracking(true);
    m_view->setDragEnabled(true);
    m_view->setAcceptDrops(true);
    qApp->installEventFilter(this);  // Shift and Ctrl wherever the keyboard is (eventFilter)
    m_view->setDragDropMode(QAbstractItemView::InternalMove);
    m_view->setDefaultDropAction(Qt::MoveAction);
    m_view->setDropIndicatorShown(true);

    auto* layout = new QVBoxLayout(this);
    const int pad = Theme::metric(Theme::Metric::Padding);
    layout->setContentsMargins(pad, pad, pad, pad);
    layout->setSpacing(pad);
    layout->addWidget(m_controls);
    layout->addWidget(m_buttons);
    m_listArea = new QStackedLayout;
    layout->addLayout(m_listArea, 1);
    m_framesNote = components::mutedLabel(tr("Multiple frames selected"), this);
    m_framesNote->setObjectName(QStringLiteral("multipleFramesNote"));
    m_framesNote->setAlignment(Qt::AlignCenter);
    m_compositeNote = components::mutedLabel(tr("Composite selected"), this);
    m_compositeNote->setObjectName(QStringLiteral("compositeSelectedNote"));
    m_compositeNote->setAlignment(Qt::AlignCenter);
    m_listArea->addWidget(m_view);
    m_listArea->addWidget(m_framesNote);
    m_listArea->addWidget(m_compositeNote);

    // Controls → document. Syncing from the document blocks these signals, so it never creates an undo step.
    connect(m_modeCombo, &QComboBox::currentIndexChanged, this, [this] {
        const QVariant mode = m_modeCombo->currentData();
        if (mode.isValid())
            editCurrent([m = static_cast<BlendMode>(mode.toInt())](LayerProps& p) { p.mode = m; });
    });
    // One drag is one undo step: all its changes carry the merge key made when the handle was pressed.
    connect(m_opacityBar, &ValueBar::dragStarted, this, [this] {
        m_dragging = true;
        ++m_dragKey;
    });
    connect(m_opacityBar, &ValueBar::dragFinished, this, [this] { m_dragging = false; });
    connect(m_opacityBar, &ValueBar::valueChanged, this, [this](double value) {
        if (!greyed())  // an opacity being typed as the panel greys is dropped: the bar gives it as its field loses the keyboard
            editCurrent([v = int(std::lround(value))](LayerProps& p) { p.opacity = v; }, m_dragging ? m_dragKey : 0);
    });
    connect(m_preserveCheck, &QCheckBox::toggled, this, [this](bool on) { editCurrent([on](LayerProps& p) { p.preserveOpacity = on; }); });
    connect(m_clippingCheck, &QCheckBox::toggled, this, [this](bool on) { editCurrent([on](LayerProps& p) { p.clipping = on; }); });
    connect(m_lockCheck, &QCheckBox::toggled, this, [this](bool on) { editCurrent([on](LayerProps& p) { p.locked = on; }); });

    const auto refuseIfFailed = [this](const auto& result) {
        if (!result)
            refuse(result.error());
    };
    connect(m_newLayerButton, &QToolButton::clicked, this, [this, refuseIfFailed] {
        if (m_doc)
            refuseIfFailed(m_doc->addLayer());
    });
    connect(m_newFolderButton, &QToolButton::clicked, this, [this, refuseIfFailed] {
        if (m_doc)
            refuseIfFailed(m_selected.size() > 1 ? m_doc->addFolderHolding(m_selected) : m_doc->addFolder());
    });
    connect(duplicate, &QToolButton::clicked, this, [this, refuseIfFailed] {
        if (!m_doc)
            return;
        if (m_selected.size() <= 1) {
            refuseIfFailed(m_doc->duplicateLayer(m_doc->currentLayerId()));
            return;
        }
        const auto copies = m_doc->duplicateLayers(m_selected);
        if (copies)
            selectLayers(copies.value());
        refuseIfFailed(copies);
    });
    connect(mergeDown, &QToolButton::clicked, this, [this, refuseIfFailed] {
        if (m_doc)
            refuseIfFailed(m_doc->mergeDown(m_doc->currentLayerId()));
    });
    connect(m_mergeButton, &QToolButton::clicked, this, [this, refuseIfFailed] {
        if (m_doc)
            refuseIfFailed(m_doc->mergeLayers(m_selected));
    });
    connect(clear, &QToolButton::clicked, this, [this, refuseIfFailed] {
        if (m_doc)
            refuseIfFailed(m_selected.size() > 1 ? m_doc->clearLayers(m_selected) : m_doc->clearLayer(m_doc->currentLayerId()));
    });
    connect(m_deleteButton, &QToolButton::clicked, this, [this, refuseIfFailed] {
        if (!m_doc)
            return;
        // With the mask as the editing target, Delete removes the mask only (no question asked).
        if (m_selected.size() > 1)
            refuseIfFailed(m_doc->deleteLayers(m_selected));
        else
            refuseIfFailed(m_doc->maskTarget() ? m_doc->deleteLayerMask(m_doc->currentLayerId())
                                               : m_doc->deleteLayer(m_doc->currentLayerId()));
    });
    connect(m_newMaskButton, &QToolButton::clicked, this, [this, refuseIfFailed] {
        if (m_doc)
            refuseIfFailed(m_doc->addLayerMask(m_doc->currentLayerId()));
    });
    connect(m_applyMaskButton, &QToolButton::clicked, this, [this, refuseIfFailed] {
        if (m_doc)
            refuseIfFailed(m_doc->applyLayerMask(m_doc->currentLayerId()));
    });

    connect(m_view->selectionModel(), &QItemSelectionModel::currentChanged, this,
            [this](const QModelIndex& current) { onTreeSelectionChanged(current); });
    connect(m_view->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] { onTreeRowsSelected(); });
    m_rowMenu = new QMenu(this);
    m_rowMenu->setObjectName(QStringLiteral("layerRowMenu"));
    m_view->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_view, &QWidget::customContextMenuRequested, this, &LayerPanel::showRowMenu);
    connect(m_view, &QTreeView::expanded, this, [this](const QModelIndex& i) { rememberExpanded(i, true); });
    connect(m_view, &QTreeView::collapsed, this, [this](const QModelIndex& i) { rememberExpanded(i, false); });
    connect(m_model, &QAbstractItemModel::modelAboutToBeReset, this, &LayerPanel::noteRows);
    connect(m_model, &QAbstractItemModel::modelReset, this, &LayerPanel::onModelReset);
    connect(m_model, &LayerTreeModel::editRefused, this, &LayerPanel::editRefused);

    syncControls();
}

void LayerPanel::setCurrentDimmed(bool dimmed) {
    m_currentDimmed = dimmed;
    m_delegate->setDimmed(dimmed);
    m_view->viewport()->update();
}

void LayerPanel::setRowCommands(const QList<QList<QAction*>>& groups, const QList<QAction*>& rasterize) {
    m_rowCommands = groups;
    m_rasterizeCommands = rasterize;
}

void LayerPanel::showRowMenu(const QPoint& pos) {
    const QModelIndex index = m_view->indexAt(pos);
    if (!index.isValid() || m_rowCommands.isEmpty())
        return;
    // Filled for each row: the commands are the menu bar's own, so hiding one here would hide it there.
    m_rowMenu->clear();
    QList<QList<QAction*>> groups = m_rowCommands;
    if (index.data(LayerTreeModel::IsTextRole).toBool() || index.data(LayerTreeModel::StylesRole).toBool())
        groups << m_rasterizeCommands;
    for (const QList<QAction*>& group : std::as_const(groups)) {
        if (!m_rowMenu->isEmpty())
            m_rowMenu->addSeparator();
        m_rowMenu->addActions(group);
    }
    m_view->selectionModel()->setCurrentIndex(index, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    m_rowMenu->popup(m_view->viewport()->mapToGlobal(pos));
}

// Of m_dropButtons, the one at `pos` in the list's viewport, if it takes a drop. New Layer does with several layers too, though it is
// greyed while they are chosen; Delete, greyed on a frame's only layer, doesn't.
QToolButton* LayerPanel::dropButtonAt(const QPoint& pos) const {
    const QPoint global = m_view->viewport()->mapToGlobal(pos);
    for (QToolButton* button : m_dropButtons)
        if ((button->isEnabled() || button == m_newLayerButton) && button->rect().contains(button->mapFromGlobal(global)))
            return button;
    return nullptr;
}

// Rows dragged: the buttons that take them stand out, the one under the pointer most, and the others are greyed (syncControls).
void LayerPanel::showDrag() {
    const bool moving = m_view->moving();
    if (std::exchange(m_rowsDragged, moving) != moving) {
        if (moving) {
            // Installed again, the filter comes before those put on since, such as the open Composites popup's, which takes Escape.
            qApp->installEventFilter(this);
        }
        syncControls();
    }
    const QToolButton* under = moving ? dropButtonAt(m_view->movePointer()) : nullptr;
    for (QToolButton* button : std::as_const(m_dropButtons))
        row_drag::setDropLook(button, !moving ? QString() : button == under ? row_drag::kUnderPointer : row_drag::kTakesDrop);
}

void LayerPanel::dropOutside(const std::vector<LayerId>& layers, const QPoint& pos) {
    QToolButton* button = dropButtonAt(pos);
    // The buttons act on the chosen rows: those dragged, unless the canvas or its layers changed meanwhile.
    if (!m_doc || !button || !std::ranges::is_permutation(layers, m_selected))
        return;
    if (button != m_newLayerButton) {
        button->click();
        return;
    }
    m_doc->setCurrentLayer(layer_ops::topMost(m_doc->layers(), layers).back());  // a new layer goes above the current one
    if (const auto added = m_doc->addLayer(); !added)
        refuse(added.error());
}

void LayerPanel::setFramesSelected(bool several) {
    if (several == m_framesSelected)
        return;
    m_framesSelected = several;
    syncGreyed();
}

void LayerPanel::setOnBlock(bool onBlock) {
    if (onBlock == m_onBlock)
        return;
    m_onBlock = onBlock;
    syncGreyed();
    if (!onBlock)
        putRowsBack();
}

// Before the list's rows are replaced: those of a drawing, as they are. A block's own aren't shown.
void LayerPanel::noteRows() {
    if (!m_onBlock)
        m_rowsLeft = {m_selected, QPoint(m_view->horizontalScrollBar()->value(), m_view->verticalScrollBar()->value())};
}

// Off a block again, onto the drawing left for it: its rows as they were. The open folders are kept for every frame (m_expanded).
void LayerPanel::putRowsBack() {
    const LayerId current = m_doc ? m_doc->currentLayerId() : kNoLayer;
    const std::vector<LayerId>& chosen = m_rowsLeft.chosen;
    if (std::ranges::find(chosen, current) == chosen.end() ||
        !std::ranges::all_of(chosen, [this](LayerId id) { return m_model->indexOf(id).isValid(); }))
        return;  // another drawing
    m_selected = chosen;
    selectCurrent(false);
    m_view->horizontalScrollBar()->setValue(m_rowsLeft.scroll.x());
    m_view->verticalScrollBar()->setValue(m_rowsLeft.scroll.y());
    m_putBack = current;
}

void LayerPanel::syncGreyed() {
    if (greyed()) {
        m_dragging = false;  // greyed, the opacity bar isn't told when it is let go
        // Qt passes a greyed widget's keyboard on to the next one, which might be a field that takes the keys meant for the frames.
        // The settings' is let go by itself, as what holds them is greyed with them.
        if (m_view->hasFocus())
            m_view->clearFocus();
    }
    syncControls();
    if (greyed())
        m_listArea->setCurrentWidget(m_framesSelected ? m_framesNote : m_compositeNote);
    else
        m_listArea->setCurrentWidget(m_view);
}

void LayerPanel::setDocument(Document* doc) {
    if (doc && doc == m_doc.data())
        return;
    if (m_view->moving())
        m_view->cancelMove();  // the rows dragged are the other canvas's
    if (m_doc)
        m_doc->disconnect(this);
    m_doc = doc;
    m_expanded.clear();
    m_selected.clear();
    m_dragging = false;
    m_model->setDocument(doc);
    m_rowsLeft = {};  // the other canvas's
    if (doc) {
        connect(doc, &Document::layersChanged, this, &LayerPanel::onLayersChanged);
        connect(doc, &Document::currentLayerChanged, this, &LayerPanel::onCurrentLayerChanged);
        connect(doc, &Document::maskTargetChanged, this, &LayerPanel::syncControls);
        connect(doc, &QObject::destroyed, this, [this] { setDocument(nullptr); });
    }
    selectCurrent(true);
    syncControls();
}

void LayerPanel::onLayersChanged() {
    selectCurrent(false);
    syncControls();
}

void LayerPanel::onCurrentLayerChanged() {
    // The drawing putRowsBack put back is told of as a new current layer next, which isn't to scroll the list to it.
    selectCurrent(std::exchange(m_putBack, kNoLayer) != m_doc->currentLayerId());
    syncControls();
}

void LayerPanel::onModelReset() {
    m_syncing = true;
    restoreExpansion({});
    m_syncing = false;
    selectCurrent(false);
    syncControls();
}

void LayerPanel::onTreeSelectionChanged(const QModelIndex& current) {
    // Ctrl+click on a selected row makes it the view's current index while taking it out of the selection.
    if (m_syncing || !m_doc || !m_view->selectionModel()->isSelected(current))
        return;
    const LayerId id = m_model->layerAt(current);
    if (id)
        m_doc->setCurrentLayer(id);
}

void LayerPanel::onTreeRowsSelected() {
    if (m_syncing || !m_doc)
        return;
    const QModelIndexList rows = m_view->selectionModel()->selectedRows();
    if (rows.isEmpty()) {  // the last selected row was Ctrl+clicked: the current layer stays selected
        m_selected.clear();
        selectCurrent(false);
        syncControls();
        emit layersChosen();
        return;
    }
    m_selected.clear();
    for (const QModelIndex& row : rows)
        m_selected.push_back(m_model->layerAt(row));
    // A click moves the view's current index first and selects after: the row last clicked is the current layer.
    const QModelIndex clicked = m_view->currentIndex();
    if (m_view->selectionModel()->isSelected(clicked))
        m_doc->setCurrentLayer(m_model->layerAt(clicked));
    else if (std::ranges::find(m_selected, m_doc->currentLayerId()) == m_selected.end())
        m_doc->setCurrentLayer(m_selected.back());
    syncControls();
    emit layersChosen();
}

// Key events go to the widget with the keyboard, often the canvas, so the application's events are watched for Shift and Ctrl. A key
// let go while another window had the keyboard is never heard: the pointer's next move over the list says what is held.
bool LayerPanel::eventFilter(QObject* watched, QEvent* event) {
    // Escape is the drag's, wherever the keyboard is: the window's own shortcuts are asked first (ShortcutOverride).
    if (m_view->moving() && (event->type() == QEvent::ShortcutOverride || event->type() == QEvent::KeyPress) &&
        static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape) {
        event->accept();
        if (event->type() == QEvent::KeyPress)
            m_view->cancelMove();
        return true;
    }
    // Greyed, hidden or with another window in front, the list may not be told when its rows are let go.
    const bool listGone = watched == m_view && (event->type() == QEvent::Hide || event->type() == QEvent::EnabledChange ||
                                                event->type() == QEvent::WindowDeactivate);
    if (m_view->moving() && (listGone || m_view->letGoUnseen(*event)))
        m_view->cancelMove();
    switch (event->type()) {
    case QEvent::KeyPress:
    case QEvent::KeyRelease: {
        const auto* key = static_cast<QKeyEvent*>(event);
        const bool down = event->type() == QEvent::KeyPress;
        if (key->key() == Qt::Key_Shift)
            noteChoosingKeys(down, m_ctrlHeld);
        else if (key->key() == Qt::Key_Control)
            noteChoosingKeys(m_shiftHeld, down);
        break;
    }
    case QEvent::HoverEnter:
    case QEvent::HoverMove:
        if (watched == m_view->viewport()) {
            const Qt::KeyboardModifiers keys = static_cast<QHoverEvent*>(event)->modifiers();
            noteChoosingKeys(keys & Qt::ShiftModifier, keys & Qt::ControlModifier);
        }
        break;
    default: break;
    }
    return QWidget::eventFilter(watched, event);
}

// The boxes are drawn greyed while either is held (LayerItemDelegate::setKeysHeld). The list is drawn again only while the pointer is
// over the panel or it has the keyboard: Shift and Ctrl pressed on the canvas while painting don't repaint it.
void LayerPanel::noteChoosingKeys(bool shift, bool ctrl) {
    m_shiftHeld = shift;
    m_ctrlHeld = ctrl;
    const bool held = shift || ctrl;
    if (held == m_delegate->keysHeld())
        return;
    m_delegate->setKeysHeld(held);
    if (underMouse() || isAncestorOf(QApplication::focusWidget()))
        m_view->viewport()->update();
}

void LayerPanel::selectLayers(const std::vector<LayerId>& ids) {
    m_selected = ids;
    selectCurrent(true);
    syncControls();
    emit layersChosen();
}

void LayerPanel::syncControls() {
    const LayerNode* layer = m_doc ? m_doc->currentLayer() : nullptr;
    const bool several = m_selected.size() > 1;
    m_controls->setEnabled(layer != nullptr && !several && !greyed());
    m_buttons->setEnabled(layer != nullptr && !greyed());
    m_view->setEnabled(m_doc != nullptr && !greyed());

    for (QToolButton* button : std::as_const(m_oneLayerButtons))
        button->setEnabled(!several);
    m_newFolderButton->setEnabled(true);  // off only while layers are dragged, below
    m_mergeButton->setEnabled(several || (layer && layer->isFolder()));  // a folder alone collapses into one layer
    m_deleteButton->setEnabled(m_doc && (m_doc->frameLayerCount() > 1 || m_doc->maskTarget()));  // the mask goes, not the layer
    m_newMaskButton->setEnabled(layer && !several && !layer->mask);
    m_applyMaskButton->setEnabled(layer && !several && layer->mask && !layer->isFolder() && !layer->isText());
    if (m_rowsDragged) {
        for (QToolButton* button : m_buttons->findChildren<QToolButton*>())
            if (!m_dropButtons.contains(button))
                button->setEnabled(false);
        m_newLayerButton->setEnabled(true);
    }

    const QSignalBlocker b1(m_modeCombo), b3(m_opacityBar), b4(m_preserveCheck), b5(m_clippingCheck), b6(m_lockCheck);
    if (!layer) {
        m_modeCombo->clear();
        m_modesKey = -1;
        m_opacityBar->setValue(100);
        for (QCheckBox* box : {m_preserveCheck, m_clippingCheck, m_lockCheck})
            box->setChecked(false);
        return;
    }
    const LayerProps& p = layer->props;
    rebuildModes(*layer);
    m_modeCombo->setCurrentIndex(m_modeCombo->findData(static_cast<int>(p.mode)));
    // Its styles need the folder's own picture, which passing through it hasn't.
    const bool drawnNormal = p.mode == BlendMode::PassThrough && p.styles.shows();
    m_modeCombo->setToolTip(drawnNormal ? components::tipHtml(tr("Drawn as Normal while the folder has layer styles")) : QString());
    m_opacityBar->setValue(p.opacity);
    m_preserveCheck->setChecked(p.preserveOpacity);
    m_preserveCheck->setEnabled(!layer->isFolder());  // folders have no pixels to protect
    m_clippingCheck->setChecked(p.clipping);
    m_lockCheck->setChecked(p.locked);
}

void LayerPanel::rebuildModes(const LayerNode& layer) {
    const bool isFolder = layer.isFolder();
    const int key = isFolder ? 1 : 0;
    if (key == m_modesKey)
        return;
    m_modesKey = key;

    listBlendModes(m_modeCombo, isFolder);
}

void LayerPanel::selectCurrent(bool reveal) {
    if (!m_doc)
        return;
    const LayerId currentId = m_doc->currentLayerId();
    const QModelIndex index = m_model->indexOf(currentId);
    const bool wasSyncing = std::exchange(m_syncing, true);
    // The selection outlives edits and model resets as long as the current layer stays in it; another current layer ends it.
    std::erase_if(m_selected, [this](LayerId id) { return !m_doc->layer(id); });
    if (std::ranges::find(m_selected, currentId) == m_selected.end())
        m_selected = {currentId};
    if (!index.isValid()) {
        m_selected.clear();
        m_view->selectionModel()->clear();
    } else {
        if (reveal) {
            for (QModelIndex a = index.parent(); a.isValid(); a = a.parent()) {
                if (!m_view->isExpanded(a)) {
                    m_view->setExpanded(a, true);
                    m_expanded[m_model->layerAt(a)] = true;
                }
            }
        }
        QItemSelection rows;
        for (const LayerId id : m_selected) {
            const QModelIndex row = m_model->indexOf(id);
            rows.select(row, row);
        }
        m_view->selectionModel()->select(rows, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        m_view->selectionModel()->setCurrentIndex(index, QItemSelectionModel::NoUpdate);
        if (reveal)
            m_view->scrollTo(index);
    }
    m_syncing = wasSyncing;
}

// A model reset forgets the view's expansion; folders keep what the user last chose, and start as the file says.
void LayerPanel::restoreExpansion(const QModelIndex& parent) {
    for (int row = 0; row < m_model->rowCount(parent); ++row) {
        const QModelIndex index = m_model->index(row, 0, parent);
        if (!m_model->data(index, LayerTreeModel::IsFolderRole).toBool())
            continue;
        const LayerId id = m_model->layerAt(index);
        if (!m_expanded.contains(id)) {
            const LayerNode* node = m_doc ? m_doc->layer(id) : nullptr;
            m_expanded[id] = node ? node->props.expanded : true;
        }
        m_view->setExpanded(index, m_expanded[id]);
        restoreExpansion(index);
    }
}

void LayerPanel::rememberExpanded(const QModelIndex& folder, bool expanded) {
    if (!m_syncing)
        m_expanded[m_model->layerAt(folder)] = expanded;
}

void LayerPanel::editCurrent(const std::function<void(LayerProps&)>& change, int mergeKey) {
    const LayerNode* layer = m_doc ? m_doc->currentLayer() : nullptr;
    if (!layer)
        return;
    LayerProps props = layer->props;
    change(props);
    const auto result = m_doc->setLayerProps(props.id, props, mergeKey);
    if (!result) {
        refuse(result.error());
        syncControls();  // put the control back to what the layer really has
    }
}

void LayerPanel::selectionFromLayer(LayerId id, Qt::KeyboardModifiers mods, bool mask) {
    if (!m_doc)
        return;
    // Ctrl replaces, Shift+Ctrl adds, Alt+Ctrl subtracts, Alt+Shift+Ctrl intersects.
    const auto result = mask ? m_doc->selectionFromMask(id, combineModeFor(mods)) : m_doc->selectionFromLayer(id, combineModeFor(mods));
    if (!result && result.error() != EditError::NoChange)
        refuse(result.error());
}

void LayerPanel::refuse(EditError error) {
    if (error != EditError::NoChange)
        emit editRefused(describe(error));
}

}
