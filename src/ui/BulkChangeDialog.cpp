#include "ui/BulkChangeDialog.h"

#include "core/animation/AnimationOps.h"
#include "core/io/FileLimits.h"
#include "ui/Components.h"
#include "ui/Theme.h"
#include "ui/ValueBar.h"

#include <QButtonGroup>
#include <QColorDialog>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QSpinBox>
#include <QStyle>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <set>
#include <utility>

namespace doodlebold {

namespace {

// px: the Fill colour's swatch on its button, as large as a medium icon.
constexpr Theme::Px kSwatchSide{16};  // component metric: Fill Layers' colour swatch
// px: the fields' column at its least, wide enough that the pattern's hint and the notes stay on one line each, so the dialog
// with Transform Layers' rows fits a 1280 × 720 screen at 150 % (698 px tall when they wrapped at the fields' own width).
constexpr Theme::Px kFieldColumn{420};  // component metric: Bulk Change's fields column

void collect(const LayerNode& n, int frame, QStringList folders, std::vector<BulkLayer>& out) {
    if (!n.isFolder()) {
        out.push_back({frame, n.props.name, folders});
        return;
    }
    folders << n.props.name;
    for (const LayerNode& c : n.children)
        collect(c, frame, folders, out);
}

QHBoxLayout* row(std::initializer_list<QWidget*> widgets, int spacing) {
    auto* layout = new QHBoxLayout;
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(spacing);
    for (QWidget* w : widgets)
        layout->addWidget(w);
    layout->addStretch(1);
    return layout;
}

// "1 layer" or "4 layers": no translation is loaded to make %n singular.
QString counted(int n, const QString& one, const QString& many) {
    return n == 1 ? one : many.arg(QLocale().toString(n));
}

QWidget* holding(QLayout* layout, QWidget* parent) {
    auto* w = new QWidget(parent);
    w->setLayout(layout);
    return w;
}

}

std::vector<BulkLayer> bulkLayersOf(const DocumentState& s, const std::vector<int>& frames) {
    std::vector<BulkLayer> out;
    for (const int f : frames)
        for (const LayerNode* n : animation_ops::ownLayers(s, f).nodes)
            collect(*n, f, {}, out);
    return out;
}

BulkChangeDialog::BulkChangeDialog(std::vector<BulkLayer> layers, int frameCount, const QColor& mainColor, bool hasSelection,
                                   QWidget* parent)
    : QDialog(parent), m_layers(std::move(layers)), m_frameCount(frameCount), m_fill(mainColor) {
    setObjectName(QStringLiteral("bulkChangeDialog"));
    setWindowTitle(tr("Bulk Change"));
    auto* layout = new QVBoxLayout(this);
    Theme::padDialog(layout);
    layout->addWidget(components::mutedLabel(tr("One change to many layers of the %n selected frames, the same in every frame.", nullptr,
                                                frameCount),
                                             this));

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
    m_form->addWidget(new QLabel(tr("Change"), this), 0, 0);
    m_form->addWidget(m_kind, 0, 1);

    m_opacity = new ValueBar(this);
    m_opacity->setObjectName(QStringLiteral("bulkOpacity"));
    m_opacity->setRange(0, BulkChange::kStartOpacity);
    m_opacity->setSuffix(QStringLiteral("%"));
    m_opacity->setValue(BulkChange::kStartOpacity);
    addRow(BulkChangeKind::LayerOpacity, tr("Opacity"), m_opacity);

    m_visible = new QRadioButton(tr("Visible"), this);
    m_visible->setObjectName(QStringLiteral("bulkVisible"));
    auto* hidden = new QRadioButton(tr("Hidden"), this);
    hidden->setObjectName(QStringLiteral("bulkHidden"));
    m_visible->setChecked(true);
    auto* visibility = new QButtonGroup(this);
    visibility->addButton(m_visible);
    visibility->addButton(hidden);
    addRow(BulkChangeKind::LayerVisibility, tr("Set to"),
           holding(row({m_visible, hidden}, Theme::comfortable::kControlGap), this));

    m_fillButton = new QPushButton(this);
    m_fillButton->setObjectName(QStringLiteral("bulkFillColor"));
    m_fillButton->setAutoDefault(false);
    connect(m_fillButton, &QPushButton::clicked, this, [this] {
        const QColor picked = QColorDialog::getColor(m_fill, this, tr("Fill Color"));
        if (!picked.isValid())
            return;
        m_fill = picked;
        showFill();
    });
    showFill();
    addRow(BulkChangeKind::FillLayers, tr("Color"), m_fillButton);
    addRow(BulkChangeKind::FillLayers, {},
           components::mutedLabel(hasSelection ? tr("Fills only the selection.") : tr("Fills the whole layer."), this));

    const auto spin = [this](const char* name, int least, int most, const QString& suffix) {
        auto* s = new QSpinBox(this);
        s->setObjectName(QString::fromLatin1(name));
        s->setRange(least, most);
        s->setSuffix(suffix);
        return s;
    };
    const auto decimal = [this](const char* name, double least, double most, double start, const QString& suffix) {
        auto* s = new QDoubleSpinBox(this);
        s->setObjectName(QString::fromLatin1(name));
        s->setRange(least, most);
        s->setDecimals(1);
        s->setValue(start);
        s->setSuffix(suffix);
        return s;
    };
    // Past the largest canvas a layer moved shows nothing of itself.
    m_moveX = spin("bulkMoveX", -kMaxCanvasSide, kMaxCanvasSide, tr(" px"));
    m_moveY = spin("bulkMoveY", -kMaxCanvasSide, kMaxCanvasSide, tr(" px"));
    m_scale = decimal("bulkScale", kLeastScale, kMostScale, BulkChange::kWholeScale, QStringLiteral(" %"));
    m_rotate = decimal("bulkRotate", -kHalfTurn, kHalfTurn, 0.0, QStringLiteral("°"));
    m_flip = new QComboBox(this);
    m_flip->setObjectName(QStringLiteral("bulkFlip"));
    m_flip->addItem(tr("None"), int(BulkFlip::None));
    m_flip->addItem(tr("Horizontal"), int(BulkFlip::Horizontal));
    m_flip->addItem(tr("Vertical"), int(BulkFlip::Vertical));
    // Two to a row, each with its own label, so the dialog fits a small screen at a large UI size (1366 × 768 at 150 %).
    const auto pair = [this](const QString& second, QWidget* a, QWidget* b) {
        auto* label = new QLabel(second, this);
        auto* layout = row({a, label, b}, Theme::comfortable::kControlGap);
        layout->setSpacing(Theme::comfortable::kLabelGap);
        return holding(layout, this);
    };
    addRow(BulkChangeKind::TransformLayers, tr("Move X"), pair(tr("Y"), m_moveX, m_moveY));
    addRow(BulkChangeKind::TransformLayers, tr("Scale"), pair(tr("Rotate"), m_scale, m_rotate));
    addRow(BulkChangeKind::TransformLayers, tr("Flip"), m_flip);
    addRow(BulkChangeKind::TransformLayers, {}, components::mutedLabel(tr("Around the canvas's centre."), this));

    auto* aboveEach = new QRadioButton(tr("Above each"), this);
    aboveEach->setObjectName(QStringLiteral("bulkAboveEach"));
    m_atTop = new QRadioButton(tr("At the top"), this);
    m_atTop->setObjectName(QStringLiteral("bulkAtTop"));
    aboveEach->setChecked(true);
    auto* placing = new QButtonGroup(this);
    placing->addButton(aboveEach);
    placing->addButton(m_atTop);
    addRow(BulkChangeKind::DuplicateLayers, tr("Place"), holding(row({aboveEach, m_atTop}, Theme::comfortable::kControlGap), this));

    addRow(BulkChangeKind::DeleteLayers, {}, components::mutedLabel(tr("Each frame keeps at least one layer."), this));

    m_target = new QComboBox(this);
    m_target->setObjectName(QStringLiteral("bulkTarget"));
    m_target->addItem(tr("All layers in the selected frames"), int(BulkTarget::AllLayers));
    m_target->addItem(tr("Layers named"), int(BulkTarget::LayersNamed));
    m_target->addItem(tr("Layers in folders named"), int(BulkTarget::LayersInFoldersNamed));
    m_pattern = new QLineEdit(this);
    m_pattern->setObjectName(QStringLiteral("bulkPattern"));
    m_patternHint = components::mutedLabel(tr("Any part of a name. Regular expressions work: ^Video, Sketch|Lines."), this);
    const int targetRow = m_form->rowCount();
    m_form->addWidget(new QLabel(tr("Target"), this), targetRow, 0);
    m_form->addWidget(m_target, targetRow, 1);
    m_form->addWidget(m_pattern, targetRow + 1, 1);
    m_form->addWidget(m_patternHint, targetRow + 2, 1);
    layout->addLayout(m_form);

    m_count = new QLabel(this);
    m_count->setObjectName(QStringLiteral("bulkCount"));
    m_count->setWordWrap(true);
    layout->addWidget(m_count);
    layout->addWidget(components::mutedLabel(tr("Undo takes it back in one step. On long animations, undoing can take a while."), this));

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
    QLabel* name = label.isEmpty() ? nullptr : new QLabel(label, this);
    if (name)
        m_form->addWidget(name, at, 0);
    m_form->addWidget(field, at, 1);
    m_rows.push_back({kind, name, field});
}

void BulkChangeDialog::showFill() {
    QPixmap swatch(kSwatchSide, kSwatchSide);
    swatch.fill(m_fill);  // the user's colour, not themed
    m_fillButton->setIcon(swatch);
    m_fillButton->setText(m_fill.name(QColor::HexRgb).toUpper());
}

BulkChange BulkChangeDialog::change() const {
    BulkChange c;
    c.kind = BulkChangeKind(m_kind->currentData().toInt());
    c.target = BulkTarget(m_target->currentData().toInt());
    c.pattern = c.target == BulkTarget::AllLayers ? QString() : m_pattern->text();
    c.fill = m_fill;
    c.opacity = int(std::lround(m_opacity->value()));
    c.visible = m_visible->isChecked();
    c.duplicateAtTop = m_atTop->isChecked();
    c.move = QPoint(m_moveX->value(), m_moveY->value());
    c.scale = m_scale->value();
    c.rotate = m_rotate->value();
    c.flip = BulkFlip(m_flip->currentData().toInt());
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
    Matches m;
    std::set<int> frames;
    for (const BulkLayer& l : m_layers)
        if (matched(l)) {
            ++m.layers;
            frames.insert(l.frame);
        }
    m.frames = static_cast<int>(frames.size());
    return m;
}

QString BulkChangeDialog::countText() const {
    return m_count->text();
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
    m_pattern->setVisible(named);
    m_patternHint->setVisible(named);
    if (const auto m = matches())
        m_count->setText(tr("Matches %1 in %2.").arg(counted(m->layers, tr("1 layer"), tr("%1 layers")),
                                                       counted(m->frames, tr("1 frame"), tr("%1 frames"))));
    else
        m_count->setText(tr("The pattern isn't a regular expression: %1.").arg(QRegularExpression(c.pattern).errorString()));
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
