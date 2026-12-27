#include "ui/BulkChangeDialog.h"

#include "core/animation/AnimationOps.h"
#include "core/animation/Composites.h"
#include "core/io/FileLimits.h"
#include "ui/Components.h"
#include "ui/Theme.h"
#include "ui/ValueBar.h"

#include <QAbstractButton>
#include <QButtonGroup>
#include <QColorDialog>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QRegularExpression>
#include <QStyle>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <map>
#include <utility>

namespace doodlebold {

namespace {

// px: the fields' column at its least, wide enough that the pattern's hint and the notes stay on one line each, so the dialog
// with Transform Layers' rows fits a 1280 × 720 screen at 150 % (646 px tall of its 672; over it when they wrapped).
constexpr Theme::Px kFieldColumn{420};  // component metric: Bulk Change's fields column
// px: Fill Layers' colour swatch, twice as wide as it is tall (comfortable::kControlSm), as the mock draws it.
constexpr Theme::Px kSwatchWidth{48};  // component metric: Fill Layers' colour swatch

void collect(const LayerNode& n, animation_ops::FrameCell cell, QStringList folders, std::vector<BulkLayer>& out) {
    if (!n.isFolder()) {
        out.push_back({cell.frame, n.props.name, folders, cell.track});
        return;
    }
    folders << n.props.name;
    for (const LayerNode& c : n.children)
        collect(c, cell, folders, out);
}

// A segmented choice of `labels`, the first chosen, each a checkable button named `name` and its index; the group's ids are the
// indexes.
QButtonGroup* segmented(const QString& name, const QStringList& labels, QWidget* parent, QHBoxLayout* row) {
    auto* group = new QButtonGroup(parent);
    for (int i = 0; i < labels.size(); ++i) {
        auto* b = new QPushButton(labels[i], parent);
        b->setObjectName(name + QString::number(i));
        b->setCheckable(true);
        b->setAutoDefault(false);
        group->addButton(b, i);
        row->addWidget(b);
    }
    group->button(0)->setChecked(true);
    return group;
}

QHBoxLayout* row(int spacing) {
    auto* layout = new QHBoxLayout;
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(spacing);
    return layout;
}

QWidget* holding(QHBoxLayout* layout, QWidget* parent) {
    layout->addStretch(1);
    auto* w = new QWidget(parent);
    w->setLayout(layout);
    return w;
}

ValueBar* valueBar(const char* name, double least, double most, double start, const QString& suffix, QWidget* parent) {
    auto* bar = new ValueBar(parent);
    bar->setObjectName(QString::fromLatin1(name));
    bar->setRange(least, most);
    bar->setSuffix(suffix);
    bar->setValue(start);
    return bar;
}

// "1 layer" or "4 layers": no translation is loaded to make %n singular.
QString counted(int n, const QString& one, const QString& many) {
    return n == 1 ? one : many.arg(QLocale().toString(n));
}

}

std::vector<BulkLayer> bulkLayersOf(const DocumentState& s, const std::vector<animation_ops::FrameCell>& frames) {
    std::vector<BulkLayer> out;
    for (const animation_ops::FrameCell& c : animation_ops::ordinaryFrames(s.animation, frames))
        for (const LayerNode* n : animation_ops::ownOutline(s, c.track, c.frame).nodes)
            collect(*n, c, {}, out);
    return out;
}

BulkChangeDialog::BulkChangeDialog(std::vector<BulkLayer> layers, const QColor& mainColor, QWidget* parent)
    : QDialog(parent), m_layers(std::move(layers)), m_mainColor(mainColor), m_fill(mainColor) {
    setObjectName(QStringLiteral("bulkChangeDialog"));
    setWindowTitle(tr("Bulk Change"));
    auto* layout = new QVBoxLayout(this);
    Theme::padDialog(layout);

    m_form = new QGridLayout;
    Theme::spaceFields(m_form);
    m_form->setColumnMinimumWidth(1, kFieldColumn);
    m_kind = new QComboBox(this);
    m_kind->setObjectName(QStringLiteral("bulkChangeKind"));
    // A to Z.
    m_kind->addItem(tr("Delete Layers"), int(BulkChangeKind::DeleteLayers));
    m_kind->addItem(tr("Duplicate Layers"), int(BulkChangeKind::DuplicateLayers));
    m_kind->addItem(tr("Fill Layers"), int(BulkChangeKind::FillLayers));
    m_kind->addItem(tr("Layer Opacity"), int(BulkChangeKind::LayerOpacity));
    m_kind->addItem(tr("Layer Visibility"), int(BulkChangeKind::LayerVisibility));
    m_kind->addItem(tr("Transform Layers"), int(BulkChangeKind::TransformLayers));
    m_form->addWidget(components::mutedLabel(tr("Change"), this), 0, 0);
    m_form->addWidget(m_kind, 0, 1);

    m_opacity = valueBar("bulkOpacity", 0, BulkChange::kFullOpacity, BulkChange::kFullOpacity, QStringLiteral("%"), this);
    addRow(BulkChangeKind::LayerOpacity, tr("Opacity"), m_opacity);

    auto* visibility = row(Theme::kSpace1);  // one segmented choice, closer than separate controls
    m_visibility = segmented(QStringLiteral("bulkVisibility"), {tr("Visible"), tr("Hidden")}, this, visibility);
    addRow(BulkChangeKind::LayerVisibility, tr("Set to"), holding(visibility, this));

    m_fillButton = new QToolButton(this);
    m_fillButton->setObjectName(QStringLiteral("bulkFillColor"));
    m_fillButton->setFixedSize(kSwatchWidth, Theme::comfortable::kControlSm);
    m_fillButton->setIconSize(m_fillButton->size());
    m_fillButton->setToolTip(components::tipHtml(tr("Fill Color")));
    connect(m_fillButton, &QToolButton::clicked, this, [this] {
        const QColor picked = QColorDialog::getColor(m_fill, this, tr("Fill Color"));
        if (!picked.isValid())
            return;
        m_fill = picked;
        showFill();
    });
    m_fillName = components::mutedLabel({}, this);
    auto* fill = row(Theme::comfortable::kLabelGap);  // the colour's name is the swatch's label
    fill->addWidget(m_fillButton);
    fill->addWidget(m_fillName);
    showFill();
    addRow(BulkChangeKind::FillLayers, tr("Color"), holding(fill, this));
    addRow(BulkChangeKind::FillLayers, {},
           components::mutedLabel(tr("Fills the whole layer, or only the selection when there is one"), this));

    // Past the largest canvas a layer moved shows nothing of itself.
    m_moveX = valueBar("bulkMoveX", -kMaxCanvasSide, kMaxCanvasSide, 0, tr(" px"), this);
    m_moveY = valueBar("bulkMoveY", -kMaxCanvasSide, kMaxCanvasSide, 0, tr(" px"), this);
    m_scale = valueBar("bulkScale", kLeastScale, kMostScale, BulkChange::kWholeScale, QStringLiteral("%"), this);
    m_rotate = valueBar("bulkRotate", -kHalfTurn, kHalfTurn, 0, QStringLiteral("°"), this);
    addRow(BulkChangeKind::TransformLayers, tr("Move X"), m_moveX);
    addRow(BulkChangeKind::TransformLayers, tr("Move Y"), m_moveY);
    addRow(BulkChangeKind::TransformLayers, tr("Scale"), m_scale);
    addRow(BulkChangeKind::TransformLayers, tr("Rotate"), m_rotate);
    auto* flip = row(Theme::kSpace1);
    m_flip = segmented(QStringLiteral("bulkFlip"), {tr("None"), tr("Horizontal"), tr("Vertical")}, this, flip);
    addRow(BulkChangeKind::TransformLayers, tr("Flip"), holding(flip, this));
    addRow(BulkChangeKind::TransformLayers, {},
           components::mutedLabel(tr("Around the centre of the canvas, the same in every frame"), this));

    auto* placing = row(Theme::kSpace1);
    m_placing = segmented(QStringLiteral("bulkPlace"), {tr("Above each"), tr("At the top")}, this, placing);
    addRow(BulkChangeKind::DuplicateLayers, tr("Place"), holding(placing, this));

    m_target = new QComboBox(this);
    m_target->setObjectName(QStringLiteral("bulkTarget"));
    m_target->addItem(tr("All layers in the selected frames"), int(BulkTarget::AllLayers));
    m_target->addItem(tr("Layers named"), int(BulkTarget::LayersNamed));
    m_target->addItem(tr("Layers in folders named"), int(BulkTarget::LayersInFoldersNamed));
    m_pattern = new QLineEdit(this);
    m_pattern->setObjectName(QStringLiteral("bulkPattern"));
    m_patternLabel = components::mutedLabel({}, this);
    m_patternHint = components::mutedLabel(tr("A name or a regular expression, such as ^Video or Sketch|Lines"), this);
    const int targetRow = m_form->rowCount();
    m_form->addWidget(components::mutedLabel(tr("Target"), this), targetRow, 0);
    m_form->addWidget(m_target, targetRow, 1);
    m_form->addWidget(m_patternLabel, targetRow + 1, 0);
    m_form->addWidget(m_pattern, targetRow + 1, 1);
    m_form->addWidget(m_patternHint, targetRow + 2, 1);
    layout->addLayout(m_form);

    m_count = components::mutedLabel({}, this);
    m_count->setObjectName(QStringLiteral("bulkCount"));
    layout->addWidget(m_count);

    auto* buttons = new QDialogButtonBox(this);
    m_apply = buttons->addButton(tr("Apply"), QDialogButtonBox::AcceptRole);
    m_apply->setObjectName(QStringLiteral("bulkApply"));
    m_apply->setEnabled(false);  // the changes are still to come
    m_apply->setToolTip(components::tipHtml(tr("Coming soon")));
    buttons->addButton(QDialogButtonBox::Cancel);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);

    connect(m_kind, &QComboBox::currentIndexChanged, this, &BulkChangeDialog::update);
    connect(m_target, &QComboBox::currentIndexChanged, this, &BulkChangeDialog::update);
    connect(m_pattern, &QLineEdit::textChanged, this, &BulkChangeDialog::update);
    m_kind->setCurrentIndex(m_kind->findData(int(BulkChangeKind::LayerOpacity)));
    update();
}

void BulkChangeDialog::addRow(BulkChangeKind kind, const QString& label, QWidget* field) {
    const int at = m_form->rowCount();
    QLabel* name = label.isEmpty() ? nullptr : components::mutedLabel(label, this);
    if (name)
        m_form->addWidget(name, at, 0);
    m_form->addWidget(field, at, 1);
    m_rows.push_back({kind, name, field});
}

void BulkChangeDialog::showFill() {
    QPixmap swatch(m_fillButton->iconSize());
    swatch.fill(m_fill);  // the user's colour, not themed; only its edge is
    QPainter p(&swatch);
    p.setPen(QPen(Theme::color(Theme::Token::BorderStrong), Theme::kBorder));
    p.drawRect(QRectF(swatch.rect()).adjusted(Theme::kBorder / 2.0, Theme::kBorder / 2.0, -Theme::kBorder / 2.0, -Theme::kBorder / 2.0));
    p.end();
    m_fillButton->setIcon(swatch);
    m_fillName->setText(m_fill == m_mainColor ? tr("Main color") : m_fill.name(QColor::HexRgb).toUpper());
}

BulkChange BulkChangeDialog::change() const {
    BulkChange c;
    c.kind = BulkChangeKind(m_kind->currentData().toInt());
    c.target = BulkTarget(m_target->currentData().toInt());
    c.pattern = c.target == BulkTarget::AllLayers ? QString() : m_pattern->text();
    c.fill = m_fill;
    c.opacity = int(std::lround(m_opacity->value()));
    c.visible = m_visibility->checkedId() == 0;
    c.duplicateAtTop = m_placing->checkedId() == 1;
    c.move = QPoint(int(std::lround(m_moveX->value())), int(std::lround(m_moveY->value())));
    c.scale = m_scale->value();
    c.rotate = m_rotate->value();
    c.flip = BulkFlip(m_flip->checkedId());
    return c;
}

void BulkChangeDialog::setKind(BulkChangeKind kind) {
    m_kind->setCurrentIndex(m_kind->findData(int(kind)));
}

void BulkChangeDialog::setTarget(BulkTarget target, const QString& pattern) {
    m_target->setCurrentIndex(m_target->findData(int(target)));
    m_pattern->setText(pattern);
}

std::optional<BulkChangeDialog::Matches> BulkChangeDialog::matches() const {
    const BulkChange c = change();
    const QRegularExpression pattern(c.pattern);
    if (c.target != BulkTarget::AllLayers && !pattern.isValid())
        return std::nullopt;
    const auto matched = [&](const BulkLayer& l) {
        switch (c.target) {
        case BulkTarget::AllLayers: return true;
        case BulkTarget::LayersNamed: return pattern.match(l.name).hasMatch();
        case BulkTarget::LayersInFoldersNamed:
            return std::ranges::any_of(l.folders, [&](const QString& f) { return pattern.match(f).hasMatch(); });
        }
        return false;
    };
    std::map<std::pair<int, int>, std::pair<int, int>> frames;  // (track, frame) → its layers matched, all its layers
    for (const BulkLayer& l : m_layers) {
        auto& [hits, all] = frames[{l.track, l.frame}];
        hits += matched(l) ? 1 : 0;
        ++all;
    }
    Matches m;
    for (const auto& [frame, counts] : frames) {
        int changed = counts.first;
        // Delete Layers leaves each frame its bottom layer.
        if (c.kind == BulkChangeKind::DeleteLayers && changed > 0 && changed == counts.second) {
            --changed;
            m.keepsBottomLayers = true;
        }
        m.layers += changed;
        m.frames += changed > 0 ? 1 : 0;
    }
    return m;
}

QString BulkChangeDialog::countText() const {
    return m_count->text().section(QLatin1Char('\n'), 0, 0);
}

void BulkChangeDialog::update() {
    const BulkChange c = change();
    for (const Row& r : m_rows) {
        const bool shown = r.kind == c.kind;
        r.field->setVisible(shown);
        if (r.label)
            r.label->setVisible(shown);
    }
    const bool named = c.target != BulkTarget::AllLayers;
    for (QWidget* w : {static_cast<QWidget*>(m_patternLabel), static_cast<QWidget*>(m_pattern), static_cast<QWidget*>(m_patternHint)})
        w->setVisible(named);
    m_patternLabel->setText(c.target == BulkTarget::LayersInFoldersNamed ? tr("Folder") : tr("Name"));
    QString count;
    if (const auto m = matches()) {
        QString verb = tr("Changes %1 in %2");
        switch (c.kind) {
        case BulkChangeKind::DeleteLayers:
            verb = m->keepsBottomLayers ? tr("Deletes %1 in %2, keeping each frame’s bottom layer") : tr("Deletes %1 in %2");
            break;
        case BulkChangeKind::DuplicateLayers: verb = tr("Duplicates %1 in %2"); break;
        case BulkChangeKind::FillLayers: verb = tr("Fills %1 in %2"); break;
        case BulkChangeKind::TransformLayers: verb = tr("Transforms %1 in %2"); break;
        case BulkChangeKind::LayerOpacity:
        case BulkChangeKind::LayerVisibility: break;
        }
        count = verb.arg(counted(m->layers, tr("1 layer"), tr("%1 layers")), counted(m->frames, tr("1 frame"), tr("%1 frames")));
    } else {
        count = tr("The pattern isn't a regular expression: %1").arg(QRegularExpression(c.pattern).errorString());
    }
    m_count->setText(count + QLatin1Char('\n') + tr("Undo takes it back in one step. On long animations, undoing can take a while."));
    const bool deleting = c.kind == BulkChangeKind::DeleteLayers;
    m_apply->setText(deleting ? tr("Delete") : c.kind == BulkChangeKind::DuplicateLayers ? tr("Duplicate") : tr("Apply"));
    // Red only for Delete.
    const bool red = m_apply->property("role").toString() == QLatin1String("destructive");
    if (deleting && !red) {
        components::destructiveButton(m_apply);
    } else if (!deleting && red) {
        m_apply->setProperty("role", QVariant());
        m_apply->style()->unpolish(m_apply);
        m_apply->style()->polish(m_apply);
    }
}

}
