#include "ui/animation/ColourMenu.h"

#include "ui/Theme.h"
#include "ui/animation/TrackLabels.h"

#include <QApplication>
#include <QConicalGradient>
#include <QMenu>
#include <QPainter>

#include <algorithm>

namespace doodlebold::colour_menu {

namespace {

constexpr Theme::Px kMarkSize = Theme::kIconMd;
constexpr Theme::PxF kMarkInset{2.5};  // component metric: a swatch's square inside its icon
constexpr double kTop = 90.0;  // degrees, where the rainbow's first colour is: Qt counts them from the right

QString tr(const char* text) {
    return QCoreApplication::translate("ColourMenu", text);
}

// Custom …'s: the colours above it, round in a ring.
QBrush rainbow() {
    QConicalGradient ring(QPointF(kMarkSize / 2.0, kMarkSize / 2.0), kTop);
    for (int i = 0; i <= Composite::kLabels; ++i)
        ring.setColorAt(1.0 - double(i) / Composite::kLabels, track_labels::colour(i % Composite::kLabels + 1));
    return ring;
}

// A menu item's swatch; an empty square with no brush.
QIcon swatch(const QBrush& fill) {
    const qreal ratio = qApp->devicePixelRatio();
    QPixmap pixmap(QSize(kMarkSize, kMarkSize) * ratio);
    pixmap.setDevicePixelRatio(ratio);
    pixmap.fill(Qt::transparent);
    QPainter p(&pixmap);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(Theme::color(Theme::Token::BorderStrong), Theme::kBorder));
    p.setBrush(fill);
    const double inset = kMarkInset;
    p.drawRoundedRect(QRectF(inset, inset, kMarkSize - 2 * inset, kMarkSize - 2 * inset), Theme::kRadiusXs, Theme::kRadiusXs);
    return QIcon(pixmap);
}

// The item of the colour something has.
void tick(QAction* item) {
    item->setText(item->text() + QStringLiteral("  ✓"));
}

// The colours, then Custom …. `has` is the item of the one there is; none is ticked for one that isn't among them.
void fill(QMenu* colours, bool withNone, std::optional<int> has) {
    const auto add = [&](const QBrush& brush, const QString& name, int which) {
        QAction* item = colours->addAction(swatch(brush), name);
        item->setData(which);
        if (has == which)
            tick(item);
    };
    if (withNone)
        add(QBrush(), track_labels::name(kNone), kNone);
    for (int label = 1; label <= Composite::kLabels; ++label)
        add(track_labels::colour(label), track_labels::name(label), label);
    colours->addSeparator();
    add(rainbow(), tr("Custom …"), kCustom);
}

QMenu* submenu(QMenu* menu, const QString& title, const char* name) {
    QMenu* colours = menu->addMenu(title);
    colours->setObjectName(QLatin1String(name));
    return colours;
}

}

void addTo(QMenu* menu, const std::vector<CompositeHandle>& composites) {
    const Composite& first = *composites.front();
    const bool alike = std::ranges::all_of(
        composites, [&first](const CompositeHandle& c) { return track_labels::colour(*c) == track_labels::colour(first); });
    fill(submenu(menu, tr("Colour"), "compositeColourMenu"), false,
         alike ? std::optional(first.colour ? kCustom : first.label) : std::nullopt);
}

void addTo(QMenu* menu, const AnimationTrack& track) {
    QMenu* colours = submenu(menu, tr("Label Colour"), "trackLabelMenu");
    fill(colours, true, track.colour ? kCustom : track.label);
    for (QAction* item : colours->actions())
        if (const int which = item->data().toInt(); !item->isSeparator())
            item->setObjectName(which == kCustom ? QStringLiteral("trackLabelCustom") : QStringLiteral("trackLabel%1").arg(which));
}

std::optional<int> picked(const QMenu* menu, const QAction* item) {
    for (const QMenu* colours : menu->findChildren<QMenu*>())  // no other submenu is in these menus
        if (colours->actions().contains(item))
            return item->data().toInt();
    return std::nullopt;
}

}
