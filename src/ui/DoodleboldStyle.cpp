#include "ui/DoodleboldStyle.h"

#include "ui/Theme.h"

#include <QAbstractSpinBox>
#include <QDialog>
#include <QProgressDialog>
#include <QPainter>
#include <QPainterPath>
#include <QStyleOption>
#include <QTextLayout>

#include <algorithm>
#include <tuple>
#include <vector>

namespace doodlebold {

namespace {

using Theme::Token;

// The window buttons' glyphs, px at 100 %: half a glyph's side, and the step by which the restore glyph's two squares are offset.
constexpr Theme::PxF kGlyphHalf{4.0};  // component metric, described above
constexpr Theme::PxF kGlyphStep{2.0};  // component metric, described above
// The fields' chevrons, px at 100 % from their middle (component metrics): a combo box's arrow, half its width, how far its
// ends sit above the middle and its point below; a spin box's up and down arrows, half their width and half their height.
constexpr Theme::PxF kComboChevronHalf{3.5};  // component metric, described above
constexpr Theme::PxF kComboChevronRise{1.5};  // component metric, described above
constexpr Theme::PxF kComboChevronDrop{2.0};  // component metric, described above
constexpr Theme::PxF kSpinChevronHalf{3.0};   // component metric, described above
constexpr Theme::PxF kSpinChevronRise{1.5};   // component metric, described above
// QProgressDialog's own least width, px at 100 % (Qt's, in its size hint): its text's margin is at most a tenth of the dialog's
// width, so the width follows the UI size for the margin to.
constexpr Theme::Px kProgressLeastWidth{200};  // component metric, described above

// How deep this thread is in Fusion's pixelMetric: Fusion works some of its sizes out from others it asks this style for (a tab's
// icon from the small icon), so only the outermost call is scaled to the UI size.
thread_local int fusionMetricDepth = 0;

int fusionMetric(const QProxyStyle* style, QStyle::PixelMetric metric, const QStyleOption* option, const QWidget* widget) {
    ++fusionMetricDepth;
    const int value = style->QProxyStyle::pixelMetric(metric, option, widget);
    --fusionMetricDepth;
    return fusionMetricDepth == 0 ? Theme::scaled(value) : value;
}

std::vector<QStyle::SubControl> buttonsFromRight(const QStyleOptionTitleBar& bar) {
    const Qt::WindowFlags flags = bar.titleBarFlags;
    const bool minimized = bar.titleBarState & Qt::WindowMinimized;
    const bool maximized = bar.titleBarState & Qt::WindowMaximized;
    std::vector<QStyle::SubControl> out;
    if (flags & Qt::WindowSystemMenuHint)
        out.push_back(QStyle::SC_TitleBarCloseButton);
    if (flags & Qt::WindowMaximizeButtonHint)
        out.push_back(maximized ? QStyle::SC_TitleBarNormalButton : QStyle::SC_TitleBarMaxButton);
    if (flags & Qt::WindowMinimizeButtonHint)
        out.push_back(minimized ? QStyle::SC_TitleBarNormalButton : QStyle::SC_TitleBarMinButton);
    return out;
}

QRect headerRect(const QRect& bar) {
    const int m = DoodleboldStyle::frameMargin();
    return bar.adjusted(m, m, -m, 0);
}

QRect buttonRect(const QRect& bar, int slot) {
    const QRect header = headerRect(bar);
    const int right = header.right() - DoodleboldStyle::kButtonGap - slot * (DoodleboldStyle::kButtonSize + DoodleboldStyle::kButtonGap);
    return QRect(right - DoodleboldStyle::kButtonSize + 1, header.center().y() - DoodleboldStyle::kButtonSize / 2 + 1,
                 DoodleboldStyle::kButtonSize, DoodleboldStyle::kButtonSize);
}

QPen markPen(const QColor& colour) {
    QPen pen(colour, Theme::kGlyphStroke);
    pen.setCapStyle(Qt::RoundCap);
    pen.setJoinStyle(Qt::RoundJoin);
    return pen;
}

// The tick of a check box and of a menu's item, in a box of the indicator's size.
void drawTick(QPainter* p, const QRectF& box, const QColor& colour) {
    p->save();
    p->setRenderHint(QPainter::Antialiasing);
    p->setPen(markPen(colour));
    const auto at = [&box](double x, double y) { return box.topLeft() + QPointF(box.width() * x, box.height() * y); };
    p->drawPolyline(QPolygonF({at(0.24, 0.52), at(0.43, 0.71), at(0.76, 0.30)}));
    p->restore();
}

void drawButton(QPainter* p, const QRect& r, QStyle::SubControl which, bool hover, bool pressed, bool active) {
    p->save();
    p->setRenderHint(QPainter::Antialiasing);
    p->setPen(Qt::NoPen);
    if (pressed || hover) {
        p->setBrush(Theme::color(pressed ? Token::Pressed : Token::Hover));
        p->drawEllipse(QRectF(r).adjusted(0.5, 0.5, -0.5, -0.5));
    }
    QPen pen(Theme::color(active || hover ? Token::Text : Token::TextMuted), Theme::kGlyphStroke);
    pen.setCapStyle(Qt::RoundCap);
    p->setPen(pen);
    p->setBrush(Qt::NoBrush);
    const QPointF c = QRectF(r).center();
    const double k = kGlyphHalf;
    const double step = kGlyphStep;
    switch (which) {
    case QStyle::SC_TitleBarCloseButton:
        p->drawLine(c + QPointF(-k, -k), c + QPointF(k, k));
        p->drawLine(c + QPointF(-k, k), c + QPointF(k, -k));
        break;
    case QStyle::SC_TitleBarMaxButton: p->drawRect(QRectF(c.x() - k, c.y() - k, 2 * k, 2 * k)); break;
    case QStyle::SC_TitleBarNormalButton:
        p->drawRect(QRectF(c.x() - k, c.y() - k + step, 2 * k - step, 2 * k - step));
        p->drawPolyline(QPolygonF({c + QPointF(-k + step, -k + step - step), c + QPointF(-k + step, -k), c + QPointF(k, -k),
                                   c + QPointF(k, k - step), c + QPointF(k - step, k - step)}));
        break;
    case QStyle::SC_TitleBarMinButton: p->drawLine(c + QPointF(-k, 0), c + QPointF(k, 0)); break;
    default: break;
    }
    p->restore();
}

// The title with an open composite's name in its colour, and the "›" before it quiet. `bar.text` is `title` as Qt cut it at its
// end.
void drawMarkedTitle(QPainter& p, const QRect& at, const QStyleOptionTitleBar& bar, const QString& title,
                     const DoodleboldStyle::TitleMark& mark) {
    const QFont strong = Theme::font(Theme::TextRole::BodyStrong);
    const QString name = title.mid(mark.start, mark.length);
    const int wider = std::max(0, QFontMetrics(strong).horizontalAdvance(name) - p.fontMetrics().horizontalAdvance(name));
    const QString shown = p.fontMetrics().elidedText(bar.text, Qt::ElideRight, at.width() - wider);
    // Only what is left of the name: the "…" of a cut title is no part of it.
    const auto same = std::ranges::mismatch(shown, title).in1 - shown.begin();
    const int left = std::clamp(static_cast<int>(same) - mark.start, 0, mark.length);

    QTextLayout::FormatRange quiet{mark.separator, 1, {}}, coloured{mark.start, left, {}};
    quiet.format.setForeground(Theme::color(Token::TextMuted));
    coloured.format.setForeground(mark.colour);
    coloured.format.setFont(strong);
    QTextLayout line(shown, p.font());
    line.setFormats({quiet, coloured});
    line.beginLayout();
    const QTextLine only = line.createLine();
    line.endLayout();
    line.draw(&p, QPointF(at.left() + (at.width() - only.naturalTextWidth()) / 2.0, at.top() + (at.height() - only.height()) / 2.0));
}
}

int DoodleboldStyle::styleHint(StyleHint hint, const QStyleOption* option, const QWidget* widget, QStyleHintReturn* data) const {
    // Alt is the eyedropper while it is held: letting it go must not put the keyboard in the menu bar.
    if (hint == SH_MenuBar_AltKeyNavigation)
        return 0;
    if (hint == SH_WindowFrame_Mask)
        return 0;  // square corners: Fusion clips two pixels off the title bar's corners, which the outline does not follow
    if (hint == SH_DialogButtonBox_ButtonsHaveIcons)
        return 0;
    if (hint == SH_Workspace_FillSpaceOnMaximize)
        return 1;  // a maximized canvas keeps its header bar: the menu bar's right corner holds the quick bar
    return QProxyStyle::styleHint(hint, option, widget, data);
}

int DoodleboldStyle::pixelMetric(PixelMetric metric, const QStyleOption* option, const QWidget* widget) const {
    switch (metric) {
    case PM_TitleBarHeight: return kTitleBarHeight;
    case PM_MdiSubWindowFrameWidth: return kFrameWidth;
    case PM_TitleBarButtonSize: return kButtonSize;
    case PM_LayoutHorizontalSpacing:
    case PM_LayoutVerticalSpacing:
        if (widget && qobject_cast<const QDialog*>(widget->window()))
            return Theme::metric(metric == PM_LayoutVerticalSpacing ? Theme::Metric::FieldSpacing : Theme::Metric::FieldGap);
        return fusionMetric(this, metric, option, widget);
    case PM_LayoutLeftMargin:
    case PM_LayoutTopMargin:
    case PM_LayoutRightMargin:
    case PM_LayoutBottomMargin:
        if (qobject_cast<const QDialog*>(widget))
            return Theme::metric(Theme::Metric::DialogPadding);
        return fusionMetric(this, metric, option, widget);
    case PM_DockWidgetSeparatorExtent:
        // What two cards' own margins leave of the workspace gap, so the gap between two panels is kWorkspaceGap.
        return Theme::kWorkspaceGap - 2 * Theme::metric(Theme::Metric::CardGap);
    case PM_IndicatorWidth:
    case PM_IndicatorHeight:
    case PM_ExclusiveIndicatorWidth:
    case PM_ExclusiveIndicatorHeight: return kIndicatorSize;
    default:
        // Fusion's own sizes (icons, menu and frame margins, splitters, dock separators) are written for 100 %, as Theme's are.
        return fusionMetric(this, metric, option, widget);
    }
}

QSize DoodleboldStyle::sizeFromContents(ContentsType type, const QStyleOption* option, const QSize& contents, const QWidget* widget) const {
    QSize size = QProxyStyle::sizeFromContents(type, option, contents, widget);
    if (type == CT_ComboBox || type == CT_SpinBox) {
        // The density's control height: a dialog's fields are comfortable, everything else is compact. Fusion's own room
        // round the contents is fixed px (written for 100 %): round a picture (a tip's) it is kept, at the UI size; round
        // text, whose height doesn't shrink in step with the UI size, the text and the border decide only when they need
        // more than the control's height.
        const bool inDialog = widget && qobject_cast<const QDialog*>(widget->window());
        const int control = inDialog ? Theme::comfortable::kControlMd : Theme::compact::kControlMd;
        // A combo given a larger icon size than the style's small icon shows pictures in it.
        const auto* box = qstyleoption_cast<const QStyleOptionComboBox*>(option);
        const bool picture = box && box->iconSize.height() > pixelMetric(PM_SmallIconSize, option, widget);
        const int needed =
            picture ? contents.height() + Theme::scaled(size.height() - contents.height()) : contents.height() + 2 * Theme::kBorder;
        size.setHeight(std::max(needed, control));
    }
    return size;
}

QRect DoodleboldStyle::subControlRect(ComplexControl control, const QStyleOptionComplex* option, SubControl sub,
                                      const QWidget* widget) const {
    const auto* bar = qstyleoption_cast<const QStyleOptionTitleBar*>(option);
    if (control != CC_TitleBar || !bar)
        return QProxyStyle::subControlRect(control, option, sub, widget);
    const std::vector<SubControl> buttons = buttonsFromRight(*bar);
    switch (sub) {
    case SC_TitleBarLabel: {
        int reserve = int(buttons.size()) * (kButtonSize + kButtonGap) + kButtonGap;
        if (widget)
            reserve = std::max(reserve, widget->property(kHeaderInsetProperty).toInt());
        return headerRect(bar->rect).adjusted(reserve, 0, -reserve, 0);
    }
    case SC_TitleBarSysMenu: return {};
    default:
        for (std::size_t i = 0; i < buttons.size(); ++i)
            if (buttons[i] == sub)
                return buttonRect(bar->rect, int(i));
        return {};
    }
}

void DoodleboldStyle::drawComplexControl(ComplexControl control, const QStyleOptionComplex* option, QPainter* painter,
                                         const QWidget* widget) const {
    if (control == CC_TitleBar) {
        if (const auto* bar = qstyleoption_cast<const QStyleOptionTitleBar*>(option)) {
            const bool active = bar->state & State_Active;
            // The bar covers the top of the window's frame: the workspace in the frame's margin, then the header as the
            // top of a card and a line under it. The same quiet edge for the active canvas as for the others (no blue
            // outline); its title is brighter.
            const QRect h = headerRect(bar->rect);  // the margin is left unpainted: what is behind shows through
            const double radius = Theme::metric(Theme::Metric::CardRadius);
            const double half = Theme::kBorder / 2.0;  // the edge is crisp with its middle half its width inside
            QPainterPath card;
            card.addRoundedRect(QRectF(h).adjusted(half, half, -half, 4 * radius), radius, radius);
            painter->save();
            painter->setClipRect(bar->rect);
            painter->setRenderHint(QPainter::Antialiasing);
            painter->setPen(QPen(Theme::color(Token::Border), Theme::kBorder));
            painter->setBrush(Theme::color(Token::Surface));
            painter->drawPath(card);
            painter->restore();
            painter->fillRect(QRect(h.left(), h.bottom(), h.width(), Theme::kBorder), Theme::color(Token::Border));
            const QRect label = subControlRect(CC_TitleBar, bar, SC_TitleBarLabel, widget);
            painter->setPen(Theme::color(active ? Token::Text : Token::TextMuted));
            painter->setFont(widget ? widget->font() : painter->font());
            const QVariant mark = widget ? widget->property(kTitleMarkProperty) : QVariant();
            if (mark.isValid())
                drawMarkedTitle(*painter, label, *bar, widget->windowTitle(), mark.value<TitleMark>());
            else
                painter->drawText(label, Qt::AlignCenter, painter->fontMetrics().elidedText(bar->text, Qt::ElideMiddle, label.width()));
            for (const SubControl b : buttonsFromRight(*bar))
                drawButton(painter, subControlRect(CC_TitleBar, bar, b, widget), b,
                           (bar->activeSubControls & b) && (bar->state & State_MouseOver),
                           (bar->activeSubControls & b) && (bar->state & State_Sunken), active);
            return;
        }
    }
    if (control == CC_ComboBox) {
        if (const auto* box = qstyleoption_cast<const QStyleOptionComboBox*>(option)) {
            const bool enabled = box->state & State_Enabled;
            const bool hover = enabled && (box->state & State_MouseOver);
            const bool focus = enabled && (box->state & State_HasFocus);
            painter->save();
            painter->setRenderHint(QPainter::Antialiasing);
            const double half = Theme::kBorder / 2.0;  // the focus ring is crisp with its middle half its width inside
            const QRectF r = QRectF(box->rect).adjusted(half, half, -half, -half);
            const double radius = std::min<double>(Theme::metric(Theme::Metric::Radius), r.height() / 2.0);
            painter->setPen(focus ? QPen(Theme::color(Token::FocusRing), Theme::kBorder) : QPen(Qt::NoPen));
            painter->setBrush(Theme::color(!enabled ? Token::AlternateBase : hover ? Token::Hover : Token::Base));
            painter->drawRoundedRect(r, radius, radius);
            if (box->subControls & SC_ComboBoxArrow) {
                const QPointF c = QRectF(subControlRect(CC_ComboBox, box, SC_ComboBoxArrow, widget)).center();
                QPen chevron(Theme::color(enabled ? Token::TextMuted : Token::TextDisabled), Theme::kGlyphStroke);
                chevron.setCapStyle(Qt::RoundCap);
                chevron.setJoinStyle(Qt::RoundJoin);
                painter->setPen(chevron);
                painter->setBrush(Qt::NoBrush);
                const double half = kComboChevronHalf, rise = kComboChevronRise;
                painter->drawPolyline(QPolygonF({c + QPointF(-half, -rise), c + QPointF(0, kComboChevronDrop), c + QPointF(half, -rise)}));
            }
            painter->restore();
            return;
        }
    }
    if (control == CC_SpinBox) {
        if (const auto* spin = qstyleoption_cast<const QStyleOptionSpinBox*>(option)) {
            const bool enabled = spin->state & State_Enabled;
            const bool focus = enabled && (spin->state & State_HasFocus);
            painter->save();
            painter->setRenderHint(QPainter::Antialiasing);
            const double half = Theme::kBorder / 2.0;  // the focus ring is crisp with its middle half its width inside
            const QRectF r = QRectF(spin->rect).adjusted(half, half, -half, -half);
            const double radius = std::min<double>(Theme::metric(Theme::Metric::RadiusSmall), r.height() / 2.0);
            painter->setPen(focus ? QPen(Theme::color(Token::FocusRing), Theme::kBorder) : QPen(Qt::NoPen));
            painter->setBrush(Theme::color(enabled ? Token::Base : Token::AlternateBase));
            painter->drawRoundedRect(r, radius, radius);
            painter->setBrush(Qt::NoBrush);
            for (const auto& [sub, up, step] : {std::tuple{SC_SpinBoxUp, true, QAbstractSpinBox::StepUpEnabled},
                                                std::tuple{SC_SpinBoxDown, false, QAbstractSpinBox::StepDownEnabled}}) {
                if (!(spin->subControls & sub))
                    continue;
                const QRectF area = subControlRect(CC_SpinBox, spin, sub, widget);
                const bool can = enabled && (spin->stepEnabled & step);
                const bool hot = can && (spin->activeSubControls & sub) && (spin->state & State_MouseOver);
                QPen chevron(Theme::color(!can ? Token::TextDisabled : hot ? Token::Text : Token::TextMuted), Theme::kGlyphStroke);
                chevron.setCapStyle(Qt::RoundCap);
                chevron.setJoinStyle(Qt::RoundJoin);
                painter->setPen(chevron);
                const QPointF c = area.center();
                const double d = up ? -1.0 : 1.0;
                const double half = kSpinChevronHalf, rise = kSpinChevronRise;
                painter->drawPolyline(QPolygonF({c + QPointF(-half, -rise * d), c + QPointF(0, rise * d), c + QPointF(half, -rise * d)}));
            }
            painter->restore();
            return;
        }
    }
    if (control == CC_MdiControls) {
        const struct {
            SubControl sub;
            SubControl as;
        } parts[] = {{SC_MdiMinButton, SC_TitleBarMinButton},
                     {SC_MdiNormalButton, SC_TitleBarNormalButton},
                     {SC_MdiCloseButton, SC_TitleBarCloseButton}};
        for (const auto& part : parts) {
            if (!(option->subControls & part.sub))
                continue;
            const QRect r = QProxyStyle::subControlRect(control, option, part.sub, widget);
            const int d = std::min({r.width(), r.height(), int(kButtonSize)});
            QRect round(0, 0, d, d);
            round.moveCenter(r.center());
            drawButton(painter, round, part.as, (option->activeSubControls & part.sub) && (option->state & State_MouseOver),
                       (option->activeSubControls & part.sub) && (option->state & State_Sunken), true);
        }
        return;
    }
    QProxyStyle::drawComplexControl(control, option, painter, widget);
}

void DoodleboldStyle::polish(QWidget* widget) {
    QProxyStyle::polish(widget);
    if (auto* progress = qobject_cast<QProgressDialog*>(widget))
        progress->setMinimumWidth(kProgressLeastWidth);
}

QPixmap DoodleboldStyle::generatedIconPixmap(QIcon::Mode mode, const QPixmap& pixmap, const QStyleOption* option) const {
    if (mode != QIcon::Disabled)
        return QProxyStyle::generatedIconPixmap(mode, pixmap, option);
    QPixmap out(pixmap.size());
    out.setDevicePixelRatio(pixmap.devicePixelRatio());
    out.fill(Qt::transparent);
    QPainter p(&out);
    p.setOpacity(kDisabledIconOpacity);
    p.drawPixmap(0, 0, pixmap);
    return out;
}

void DoodleboldStyle::drawPrimitive(PrimitiveElement element, const QStyleOption* option, QPainter* painter, const QWidget* widget) const {
    if (element == PE_IndicatorDockWidgetResizeHandle)
        return;
    if (element == PE_IndicatorMenuCheckMark) {
        // Fusion's is drawn without smoothing, which shows as steps at this size.
        drawTick(painter, option->rect, option->palette.text().color());
        return;
    }
    if (element == PE_IndicatorCheckBox || element == PE_IndicatorRadioButton) {
        const bool enabled = option->state & State_Enabled;
        const bool on = option->state & State_On;
        const bool partly = option->state & State_NoChange;
        const bool hover = enabled && (option->state & State_MouseOver);
        const double half = Theme::kBorder / 2.0;  // the frame is crisp with its middle half its width inside
        const QRectF box = QRectF(option->rect).adjusted(half, half, -half, -half);
        const QColor accent = Theme::color(enabled ? Token::Accent : Token::Border);
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setPen(QPen(Theme::color(hover ? Token::TextMuted : enabled ? Token::BorderStrong : Token::Border), Theme::kBorder));
        painter->setBrush(Theme::color(enabled ? Token::Base : Token::AlternateBase));
        if (element == PE_IndicatorRadioButton) {
            painter->drawEllipse(box);
            if (on) {
                painter->setPen(Qt::NoPen);
                painter->setBrush(accent);
                painter->drawEllipse(box.center(), box.width() / 4.0, box.height() / 4.0);
            }
        } else {
            const double radius = Theme::kRadiusXs;  // a rounded square: at the small radius it looked like a radio button
            if (on || partly) {
                // In a list's selected row, itself in the accent colour, the text's colour round it keeps the box in sight.
                painter->setPen(
                    QPen(enabled && (option->state & State_Selected) ? Theme::color(Token::AccentText) : accent, Theme::kBorder));
                painter->setBrush(accent);
            }
            painter->drawRoundedRect(box, radius, radius);
            const QColor mark = Theme::color(enabled ? Token::AccentText : Token::TextDisabled);
            if (on) {
                drawTick(painter, box, mark);
            } else if (partly) {
                painter->setPen(markPen(mark));
                const auto at = [&box](double x, double y) { return box.topLeft() + QPointF(box.width() * x, box.height() * y); };
                painter->drawLine(at(0.27, 0.5), at(0.73, 0.5));
            }
        }
        painter->restore();
        return;
    }
    if (element == PE_FrameWindow) {
        const int m = frameMargin();
        const double radius = Theme::metric(Theme::Metric::CardRadius);
        const double inset = m + Theme::kBorder / 2.0;  // the edge is crisp with its middle half its width inside the margin
        QPainterPath card;
        card.addRoundedRect(QRectF(option->rect).adjusted(inset, inset, -inset, -inset), radius, radius);
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setPen(QPen(Theme::color(Token::Border), Theme::kBorder));
        painter->setBrush(Qt::NoBrush);
        painter->drawPath(card);
        painter->restore();
        return;
    }
    QProxyStyle::drawPrimitive(element, option, painter, widget);
}

}
