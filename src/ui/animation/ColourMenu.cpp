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

QMenu* colourMenuOf(const QMenu* menu) {
    return menu->findChild<QMenu*>(QStringLiteral("compositeColourMenu"));
}

}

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

void tick(QAction* item) {
    item->setText(item->text() + QStringLiteral("  ✓"));
}

void addTo(QMenu* menu, const std::vector<CompositeHandle>& composites) {
    QMenu* colours = menu->addMenu(tr("Colour"));
    colours->setObjectName(QStringLiteral("compositeColourMenu"));
    const Composite& first = *composites.front();
    const bool alike = std::ranges::all_of(
        composites, [&first](const CompositeHandle& c) { return track_labels::colour(*c) == track_labels::colour(first); });
    const auto add = [colours](const QIcon& icon, const QString& name, int which, bool has) {
        QAction* item = colours->addAction(icon, name);
        item->setData(which);
        if (has)
            tick(item);
    };
    for (int label = 1; label <= Composite::kLabels; ++label)
        add(swatch(track_labels::colour(label)), track_labels::name(label), label, alike && !first.colour && first.label == label);
    colours->addSeparator();
    add(swatch(rainbow()), tr("Custom …"), kCustom, alike && first.colour);
}

std::optional<int> picked(const QMenu* menu, const QAction* item) {
    const QMenu* colours = colourMenuOf(menu);
    return item && colours->actions().contains(item) ? std::optional(item->data().toInt()) : std::nullopt;
}

}
