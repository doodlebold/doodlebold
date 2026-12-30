#include "ui/panels/FixedToolPanels.h"

#include "ui/ButtonTips.h"
#include "ui/Components.h"
#include "ui/Theme.h"
#include "ui/ValueBar.h"
#include "ui/panels/ControlTips.h"

#include <QAction>
#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QHBoxLayout>
#include <QDoubleSpinBox>
#include <QFontDatabase>
#include <QGridLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QRadioButton>
#include <QScrollBar>
#include <QEvent>
#include <QSpinBox>
#include <QStylePainter>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <initializer_list>
#include <cmath>
#include <functional>

namespace doodlebold {

namespace {

using Theme::Metric;
using transform::Interpolation;

// Each font in the Text tool's list shown in itself, larger than the panel's text: the user's fonts, not themed, at the UI size.
constexpr Theme::Px kFontPreview{15};  // component metric, described above

QFont previewFont(const QString& family) {
    QFont f(family);
    f.setPixelSize(kFontPreview);
    return f;
}

// The font list's rows in view get their own fonts, as they come into view. Giving every row its font at once loaded and shaped
// every family the system has as the window was laid out (237 here: about 0.57 s at every window's start, the test and tooling
// research). The list holds every family's name from the start; only the fonts wait.
void giveRowsInViewTheirFonts(QListWidget* list) {
    const QRect view = list->viewport()->rect();
    if (!list->viewport()->isVisible() || view.isEmpty() || list->count() == 0)
        return;
    const QModelIndex first = list->indexAt(view.topLeft());
    const QModelIndex last = list->indexAt(view.bottomLeft());
    const int from = first.isValid() ? first.row() : 0;
    const int to = last.isValid() ? last.row() : list->count() - 1;  // the list ends above the view's bottom
    for (int row = from; row <= to; ++row)
        if (QListWidgetItem* item = list->item(row); !item->isHidden() && item->data(Qt::FontRole).isNull())
            item->setFont(previewFont(item->text()));
}

// Shows only the fonts whose names hold `text`, ignoring case, and every font for no text. Says whether any is shown.
bool showFontsMatching(QListWidget* list, const QString& text) {
    const QString wanted = text.trimmed();
    bool any = false;
    for (int row = 0; row < list->count(); ++row) {
        QListWidgetItem* item = list->item(row);
        const bool shown = item->text().contains(wanted, Qt::CaseInsensitive);
        item->setHidden(!shown);
        any = any || shown;
    }
    return any;
}

// Every row as tall as the first in its own font. Qt sizes uniform rows by the last row, which grew them all once the last family
// got its font, scrolled to or found by a search (19 to 24 px here): asked for as "every row stays the first row's height". The last
// row is given the first's size, which it keeps whatever font it gets. Once the list is shown, so the style sheet's row padding counts.
void keepRowsAsTallAsTheFirst(QListWidget* list) {
    if (list->count() == 0)
        return;
    if (QListWidgetItem* last = list->item(list->count() - 1); !last->sizeHint().isValid())
        last->setSizeHint(list->sizeHintForIndex(list->model()->index(0, 0)));
}

// Calls giveRowsInViewTheirFonts as the list's view is shown or resized, and keepRowsAsTallAsTheFirst as it shows.
class FontsAsRowsShow : public QObject {
public:
    explicit FontsAsRowsShow(QListWidget* list) : QObject(list), m_list(list) { list->viewport()->installEventFilter(this); }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (event->type() == QEvent::Show)
            keepRowsAsTallAsTheFirst(m_list);
        if (event->type() == QEvent::Show || event->type() == QEvent::Resize)
            giveRowsInViewTheirFonts(m_list);
        return QObject::eventFilter(watched, event);
    }

private:
    QListWidget* m_list;
};

int gap() {
    return Theme::metric(Metric::Gap);
}

QVBoxLayout* pageLayout(QWidget* page) {
    auto* l = new QVBoxLayout(page);
    l->setContentsMargins(0, 0, 0, 0);
    l->setSpacing(Theme::kPanelRowGap);
    return l;
}

// Before the next section's heading: the rows' gap and this make the sections'.
void addSectionBreak(QVBoxLayout* root) {
    root->addSpacing(Theme::kPanelSectionGap - Theme::kPanelRowGap);
}

// Each control comes with what it does, as its tip.
QRadioButton* radio(QButtonGroup* group, QVBoxLayout* into, const QString& text, const QString& name, int id, const QString& tip) {
    auto* r = new QRadioButton(text, into->parentWidget());
    r->setObjectName(name);
    control_tips::set({r}, text, tip);
    group->addButton(r, id);
    into->addWidget(r);
    return r;
}

struct BarRow {
    QWidget* row;
    ValueBar* bar;
};

BarRow barRow(QWidget* parent, const QString& label, const char* key, int max, const QString& tip, const QString& suffix = {}) {
    auto* row = new QWidget(parent);
    auto* l = new QHBoxLayout(row);
    l->setContentsMargins(0, 0, 0, 0);
    l->setSpacing(Theme::kPanelColumnGap);
    auto* text = new QLabel(label, row);
    auto* bar = new ValueBar(row);
    bar->setObjectName(QString::fromLatin1(key) + QStringLiteral("Bar"));
    bar->setRange(0, max);
    bar->setSuffix(suffix);
    bar->setWheelSteps(false);  // the tool settings change only by clicking or typing; the wheel scrolls the panel
    control_tips::set({bar, text}, label, tip);
    l->addWidget(text);
    l->addWidget(bar, 1);
    return {row, bar};
}

// Gives the rows' labels one width, so their bars start in line.
void alignLabels(std::initializer_list<QWidget*> rows) {
    int widest = 0;
    for (QWidget* row : rows)
        widest = std::max(widest, row->layout()->itemAt(0)->widget()->sizeHint().width());
    for (QWidget* row : rows)
        row->layout()->itemAt(0)->widget()->setFixedWidth(widest);
}

QString smoothEdgeTip() {
    return QCoreApplication::translate("FixedToolPanels", "Softens the selection's edge by a pixel, so what you paint or fill "
                                                          "inside it has no jagged rim.");
}

constexpr std::array<Interpolation, 5> kQualities = {Interpolation::Nearest, Interpolation::Bilinear, Interpolation::Bicubic,
                                                     Interpolation::Lanczos2, Interpolation::Lanczos3};

// A quality list whose closed box ends its entry with "…" where the column is too narrow for it, as QComboBox's own painting would
// but for the elision: the full names ("Lanczos 3 · Sharper, highest quality") are wider than the 275 px tool column leaves the
// list, and clipped they ended mid-word. The open list shows them whole.
class QualityCombo : public QComboBox {
public:
    using QComboBox::QComboBox;

protected:
    void paintEvent(QPaintEvent*) override {
        QStylePainter painter(this);
        QStyleOptionComboBox option;
        initStyleOption(&option);
        painter.drawComplexControl(QStyle::CC_ComboBox, option);
        const QRect text = style()->subControlRect(QStyle::CC_ComboBox, &option, QStyle::SC_ComboBoxEditField, this);
        option.currentText = fontMetrics().elidedText(option.currentText, Qt::ElideRight, text.width());
        painter.drawControl(QStyle::CE_ComboBoxLabel, option);
    }
};

QComboBox* qualityCombo(QWidget* parent, const char* name) {
    // How many characters a quality list asks room for, whatever its entries: it takes the column's width, never widens it. 8, as
    // the brush form list's, keeps a name's start readable in the narrowest column.
    constexpr int kQualityShownChars = 8;
    auto* c = new QualityCombo(parent);
    c->setObjectName(QString::fromLatin1(name));
    c->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    c->setMinimumContentsLength(kQualityShownChars);
    for (Interpolation q : kQualities) {
        // The method, then how it looks and how fast it is.
        const char* text = q == Interpolation::Nearest    ? QT_TR_NOOP("Nearest Neighbor · Blocky, fastest")
                           : q == Interpolation::Bilinear ? QT_TR_NOOP("Bilinear · Smooth, low quality")
                           : q == Interpolation::Bicubic  ? QT_TR_NOOP("Bicubic · Smooth, mid quality")
                           : q == Interpolation::Lanczos2 ? QT_TR_NOOP("Lanczos 2 · Sharp, high quality")
                                                          : QT_TR_NOOP("Lanczos 3 · Sharper, highest quality");
        c->addItem(QCoreApplication::translate("FixedToolPanels", text), int(q));
    }
    return c;
}

}

FixedToolPanels::FixedToolPanels(ToolBox* tools, QWidget* parent) : QStackedWidget(parent), m_tools(tools) {
    setObjectName(QStringLiteral("fixedToolPanels"));
    m_pages[std::size_t(FixedTool::Marquee)] = buildMarquee();
    m_pages[std::size_t(FixedTool::Lasso)] = buildLasso();
    m_pages[std::size_t(FixedTool::MagicWand)] = buildWand();
    for (FixedTool t : {FixedTool::Move, FixedTool::Zoom, FixedTool::Rotate, FixedTool::Hand, FixedTool::Eyedropper})
        m_pages[std::size_t(t)] = buildHint(t);
    m_pages[std::size_t(FixedTool::Text)] = buildText();
    for (QWidget* page : m_pages)
        addWidget(page);

    connect(tools, &ToolBox::fixedOptionsChanged, this, &FixedToolPanels::sync);
    connect(tools, &ToolBox::activeToolChanged, this, &FixedToolPanels::showPageFor);
    sync();
    showPageFor();
}

void FixedToolPanels::showPageFor() {
    if (const auto fixed = m_tools->fixedTool())
        setCurrentWidget(m_pages[std::size_t(*fixed)]);
}

void FixedToolPanels::edit(const std::function<void(FixedToolOptions&)>& change) {
    if (m_syncing)
        return;
    FixedToolOptions o = m_tools->fixedOptions();
    change(o);
    m_tools->setFixedOptions(o);
}

void FixedToolPanels::showTransform(std::optional<TransformMode> mode) {
    m_transformMode = mode;
    m_ok->setEnabled(mode.has_value());
    m_cancel->setEnabled(mode.has_value());
    checkTransformMode();
}

// No mode is checked until a transform is open: an exclusive group keeps one checked, so it lets go while all are unchecked.
// Warp's Grid shows while Warp is checked, and Perspective, which a warp's grid takes the place of, is greyed out.
void FixedToolPanels::checkTransformMode() {
    m_modes->setExclusive(false);
    for (QAbstractButton* b : m_modes->buttons())
        b->setChecked(m_transformMode && m_modes->id(b) == int(*m_transformMode));
    m_modes->setExclusive(true);
    const bool warp = m_transformMode == TransformMode::Warp;
    m_warpGridRow->setVisible(warp);
    m_perspectiveRow->setEnabled(!warp);
}

QWidget* FixedToolPanels::buildMarquee() {
    auto* page = new QWidget(this);
    page->setObjectName(QStringLiteral("marqueePage"));
    QVBoxLayout* root = pageLayout(page);

    m_cutAndMove = new QCheckBox(tr("Drag to Move the Selection"), page);
    m_cutAndMove->setObjectName(QStringLiteral("cutAndMoveCheck"));
    control_tips::set({m_cutAndMove}, m_cutAndMove->text(),
                      tr("Dragging inside the selection moves what's selected. Off, Ctrl+Shift+drag moves it."));
    root->addWidget(m_cutAndMove);
    m_moveOutlineOnly = new QCheckBox(tr("Move the Outline Only"), page);
    m_moveOutlineOnly->setObjectName(QStringLiteral("moveOutlineOnlyCheck"));
    control_tips::set({m_moveOutlineOnly}, m_moveOutlineOnly->text(),
                      tr("Dragging inside the selection moves its outline; the pixels stay where they are."));
    root->addWidget(m_moveOutlineOnly);

    m_modes = new QButtonGroup(page);
    const std::array<TransformMode, 5> modes = {TransformMode::Freeform, TransformMode::Resize, TransformMode::Deform,
                                                TransformMode::Rotate, TransformMode::Warp};
    for (TransformMode m : modes) {
        radio(m_modes, root, transformModeName(m), QStringLiteral("mode_%1").arg(transformModeKey(m)), int(m),
              m == TransformMode::Freeform ? tr("Transforms the selection by moving the box's corners freely.")
              : m == TransformMode::Resize ? tr("Resizes the selection from the box's handles; Shift keeps its proportions.")
              : m == TransformMode::Deform ? tr("Moves the box's corners one at a time; the edge handles skew it.")
              : m == TransformMode::Rotate ? tr("Turns the selection: drag outside the box; Shift snaps to 15°.")
                                           : tr("Bends the selection smoothly through a grid, to wrap it round a cylinder or along a "
                                                "curve: drag a point, or inside a cell to move its four corners."));
    }
    const BarRow warpGrid =
        barRow(page, tr("Grid"), "warpGrid", transform::Warp::kMostCells,
               tr("How many cells the warp's grid has along each side, from 1 to 10. Changing it starts the grid afresh."));
    m_warpGridBar = warpGrid.bar;
    m_warpGridBar->setRange(transform::Warp::kFewestCells, transform::Warp::kMostCells);
    m_warpGridRow = warpGrid.row;
    root->addWidget(warpGrid.row);
    auto* okRow = new QHBoxLayout;
    okRow->setSpacing(gap());
    m_ok = new QPushButton(tr("OK"), page);
    m_ok->setObjectName(QStringLiteral("transformOk"));
    button_tips::setKeyTip(m_ok, tr("Apply the transform"), QKeySequence(Qt::Key_Return));
    m_cancel = new QPushButton(tr("Cancel"), page);
    m_cancel->setObjectName(QStringLiteral("transformCancel"));
    button_tips::setKeyTip(m_cancel, tr("Drop the transform"), QKeySequence(Qt::Key_Escape));
    okRow->addWidget(m_ok);
    okRow->addWidget(m_cancel);
    root->addLayout(okRow);

    const BarRow perspective =
        barRow(page, tr("Perspective"), "perspective", 100,
               tr("When the corners are moved freely, how far the picture bends as if seen at an angle, from 0 (flat) to "
                  "100 %."));
    m_perspectiveBar = perspective.bar;
    m_perspectiveRow = perspective.row;
    root->addWidget(perspective.row);
    alignLabels({warpGrid.row, perspective.row});
    showTransform(std::nullopt);

    // Flip and turn: exact, no resampling.
    const struct {
        const char* name;
        const char* text;
        const char* tip;
    } kActions[] = {{"reverseHorizontal", QT_TR_NOOP("Flip Horizontal"),
                     QT_TR_NOOP("Mirrors the selection, or the layer, left to right. Exact: nothing is blurred.")},
                    {"reverseVertical", QT_TR_NOOP("Flip Vertical"),
                     QT_TR_NOOP("Mirrors the selection, or the layer, top to bottom. Exact: nothing is blurred.")},
                    {"rotate90ccw", QT_TR_NOOP("Rotate 90° CCW"),
                     QT_TR_NOOP("Turns the selection, or the layer, a quarter turn anticlockwise. Exact: nothing is blurred.")},
                    {"rotate90cw", QT_TR_NOOP("Rotate 90° CW"),
                     QT_TR_NOOP("Turns the selection, or the layer, a quarter turn clockwise. Exact: nothing is blurred.")}};
    QPushButton* buttons[4];
    for (int i = 0; i < 4; ++i) {
        buttons[i] = new QPushButton(tr(kActions[i].text), page);
        buttons[i]->setObjectName(QString::fromLatin1(kActions[i].name));
        control_tips::set({buttons[i]}, tr(kActions[i].text), tr(kActions[i].tip));
        root->addWidget(buttons[i]);
    }
    connect(buttons[0], &QPushButton::clicked, this, [this] { emit reverseRequested(true); });
    connect(buttons[1], &QPushButton::clicked, this, [this] { emit reverseRequested(false); });
    connect(buttons[2], &QPushButton::clicked, this, [this] { emit rotate90Requested(false); });
    connect(buttons[3], &QPushButton::clicked, this, [this] { emit rotate90Requested(true); });

    addSectionBreak(root);
    root->addWidget(components::sectionHeading(tr("Quality"), page));
    auto* grid = new QHBoxLayout;
    grid->setSpacing(Theme::kPanelColumnGap);
    auto* labels = new QVBoxLayout;
    auto* combos = new QVBoxLayout;
    labels->setSpacing(Theme::kPanelRowGap);
    combos->setSpacing(Theme::kPanelRowGap);
    const char* kNames[3] = {"draggingCombo", "previewCombo", "finalCombo"};
    const QString kTitles[3] = {tr("Dragging"), tr("Preview"), tr("Final")};
    const QString kTips[3] = {tr("How the picture is redrawn while you drag a handle. Nearest Neighbor is the quickest; Lanczos 3 "
                                 "keeps the finest detail."),
                              tr("How the picture is redrawn between drags, while the transform waits for OK."),
                              tr("How the picture is redrawn when the transform is applied. Nearest Neighbor keeps hard pixel "
                                 "edges; the others smooth them.")};
    for (int i = 0; i < 3; ++i) {
        m_resample[i] = qualityCombo(page, kNames[i]);
        auto* l = new QLabel(kTitles[i], page);
        l->setBuddy(m_resample[i]);
        control_tips::set({m_resample[i], l}, kTitles[i], kTips[i]);
        labels->addWidget(l);
        combos->addWidget(m_resample[i]);
    }
    grid->addLayout(labels);
    grid->addLayout(combos, 1);
    root->addLayout(grid);
    root->addStretch(1);

    connect(m_cutAndMove, &QCheckBox::toggled, this, [this](bool on) { edit([on](FixedToolOptions& o) { o.marquee.cutAndMove = on; }); });
    connect(m_moveOutlineOnly, &QCheckBox::toggled, this,
            [this](bool on) { edit([on](FixedToolOptions& o) { o.marquee.moveOutlineOnly = on; }); });
    connect(m_modes, &QButtonGroup::idClicked, this, [this](int id) {
        const TransformMode mode = TransformMode(id);
        edit([mode](FixedToolOptions& o) { o.marquee.transformMode = mode; });
        emit transformRequested(mode);
        checkTransformMode();  // a refused request (nothing to transform) leaves the click's check behind
    });
    connect(m_ok, &QPushButton::clicked, this, &FixedToolPanels::transformApplied);
    connect(m_cancel, &QPushButton::clicked, this, &FixedToolPanels::transformCancelled);
    connect(m_perspectiveBar, &ValueBar::valueChanged, this,
            [this](double d) { edit([v = int(std::lround(d))](FixedToolOptions& o) { o.marquee.perspective = v; }); });
    connect(m_warpGridBar, &ValueBar::valueChanged, this,
            [this](double d) { edit([v = int(std::lround(d))](FixedToolOptions& o) { o.marquee.warpCells = v; }); });
    for (int i = 0; i < 3; ++i)
        connect(m_resample[i], &QComboBox::activated, this, [this, i](int index) {
            const Interpolation q = Interpolation(m_resample[i]->itemData(index).toInt());
            edit([i, q](FixedToolOptions& o) { (i == 0 ? o.marquee.dragging : i == 1 ? o.marquee.preview : o.marquee.final) = q; });
        });
    return page;
}

QWidget* FixedToolPanels::buildLasso() {
    auto* page = new QWidget(this);
    page->setObjectName(QStringLiteral("lassoPage"));
    QVBoxLayout* root = pageLayout(page);
    m_lassoModes = new QButtonGroup(page);
    radio(m_lassoModes, root, tr("Freeform"), QStringLiteral("lasso_freeform"), int(LassoMode::Freeform),
          tr("Drag to draw the outline freehand."));
    radio(m_lassoModes, root, tr("Polygonal"), QStringLiteral("lasso_polygonal"), int(LassoMode::Polygonal),
          tr("Click from corner to corner to draw the outline in straight edges."));
    radio(m_lassoModes, root, tr("Mixed"), QStringLiteral("lasso_polygonalFreeform"), int(LassoMode::PolygonalFreeform),
          tr("Drag for freehand parts of the outline and click for straight edges."));
    m_lassoAa = new QCheckBox(tr("Smooth Edge"), page);
    m_lassoAa->setObjectName(QStringLiteral("lassoAntialiasCheck"));
    control_tips::set({m_lassoAa}, m_lassoAa->text(), smoothEdgeTip());
    root->addWidget(m_lassoAa);
    // The Rectangle's option, shared: ticked on either page, it's ticked on both.
    m_lassoOutlineOnly = new QCheckBox(tr("Move the Outline Only"), page);
    m_lassoOutlineOnly->setObjectName(QStringLiteral("lassoMoveOutlineOnlyCheck"));
    control_tips::set({m_lassoOutlineOnly}, m_lassoOutlineOnly->text(),
                      tr("Dragging inside the selection moves its outline; the pixels stay where they are."));
    root->addWidget(m_lassoOutlineOnly);
    root->addStretch(1);

    connect(m_lassoModes, &QButtonGroup::idClicked, this,
            [this](int id) { edit([id](FixedToolOptions& o) { o.lasso.mode = LassoMode(id); }); });
    connect(m_lassoAa, &QCheckBox::toggled, this, [this](bool on) { edit([on](FixedToolOptions& o) { o.lasso.antialias = on; }); });
    connect(m_lassoOutlineOnly, &QCheckBox::toggled, this,
            [this](bool on) { edit([on](FixedToolOptions& o) { o.marquee.moveOutlineOnly = on; }); });
    return page;
}

QWidget* FixedToolPanels::buildWand() {
    auto* page = new QWidget(this);
    page->setObjectName(QStringLiteral("wandPage"));
    QVBoxLayout* root = pageLayout(page);

    root->addWidget(components::sectionHeading(tr("Select"), page));
    m_wandModes = new QButtonGroup(page);
    radio(m_wandModes, root, tr("Transparent Area"), QStringLiteral("wand_enclosed"), int(selection::WandMode::EnclosedTransparent),
          tr("Selects the see-through area around the click, up to the lines that close it in."));
    radio(m_wandModes, root, tr("Connected Similar Colors"), QStringLiteral("wand_similar"), int(selection::WandMode::SimilarColour),
          tr("Selects the connected area around the click whose colour is close to the clicked pixel's."));
    radio(m_wandModes, root, tr("All Similar Colors"), QStringLiteral("wand_allSimilar"), int(selection::WandMode::AllSimilar),
          tr("Selects every pixel close to the clicked colour, joined or not."));

    const BarRow transparency = barRow(page, tr("Transparency Limit"), "transparency", 255,
                                       tr("How solid a pixel may be and still count as see-through, from 0 (fully clear only) to 255."));
    m_transparencyRow = transparency.row;
    m_transparencyBar = transparency.bar;
    root->addWidget(m_transparencyRow);
    const BarRow threshold =
        barRow(page, tr("Color Tolerance"), "threshold", 255,
               tr("How far a colour may differ from the clicked one and still be selected, from 0 (the same colour only) "
                  "to 255."));
    m_thresholdRow = threshold.row;
    m_thresholdBar = threshold.bar;
    root->addWidget(m_thresholdRow);
    const BarRow gapRow = barRow(page, tr("Close Gaps"), "gap", 100,
                                 tr("Gaps in the lines up to about this wide count as closed, so the selection doesn't leak out. "
                                    "From 0 to 100 px; 0 closes none."),
                                 tr(" px"));
    m_gapRow = gapRow.row;
    m_gapBar = gapRow.bar;
    root->addWidget(m_gapRow);
    alignLabels({m_transparencyRow, m_thresholdRow, m_gapRow});

    addSectionBreak(root);
    root->addWidget(components::sectionHeading(tr("Source"), page));
    m_wandSource = new QButtonGroup(page);
    radio(m_wandSource, root, tr("Current Layer"), QStringLiteral("source_current"), int(WandSource::CurrentLayer),
          tr("Finds the area in the current layer only."));
    radio(m_wandSource, root, tr("All Visible Layers"), QStringLiteral("source_merged"), int(WandSource::MergedImage),
          tr("Finds the area in all visible layers as they look together."));
    m_wandAa = new QCheckBox(tr("Smooth Edge"), page);
    m_wandAa->setObjectName(QStringLiteral("wandAntialiasCheck"));
    control_tips::set({m_wandAa}, m_wandAa->text(), smoothEdgeTip());
    root->addWidget(m_wandAa);
    root->addStretch(1);

    connect(m_wandModes, &QButtonGroup::idClicked, this,
            [this](int id) { edit([id](FixedToolOptions& o) { o.wand.mode = selection::WandMode(id); }); });
    connect(m_transparencyBar, &ValueBar::valueChanged, this,
            [this](double d) { edit([v = int(std::lround(d))](FixedToolOptions& o) { o.wand.transparencyRange = v; }); });
    connect(m_thresholdBar, &ValueBar::valueChanged, this,
            [this](double d) { edit([v = int(std::lround(d))](FixedToolOptions& o) { o.wand.colourThreshold = v; }); });
    connect(m_gapBar, &ValueBar::valueChanged, this,
            [this](double d) { edit([v = int(std::lround(d))](FixedToolOptions& o) { o.wand.gapTolerance = v; }); });
    connect(m_wandSource, &QButtonGroup::idClicked, this,
            [this](int id) { edit([id](FixedToolOptions& o) { o.wand.source = WandSource(id); }); });
    connect(m_wandAa, &QCheckBox::toggled, this, [this](bool on) { edit([on](FixedToolOptions& o) { o.wand.antialias = on; }); });
    return page;
}

QWidget* FixedToolPanels::buildHint(FixedTool tool) {
    auto* page = new QWidget(this);
    page->setObjectName(QStringLiteral("hintPage_%1").arg(fixedToolKey(tool)));
    QVBoxLayout* root = pageLayout(page);
    QString text;
    switch (tool) {
    case FixedTool::Move: text = tr("Drag to move the layer, or the selected part of it. Arrow keys nudge."); break;
    case FixedTool::Zoom: text = tr("Drag right or up to zoom in, left or down to zoom out."); break;
    case FixedTool::Rotate: text = tr("Drag around the centre of the view to rotate it."); break;
    case FixedTool::Hand: text = tr("Drag to pan the view."); break;
    case FixedTool::Eyedropper: text = tr("Click or drag to pick a colour from the canvas."); break;
    default: break;
    }
    auto* l = new QLabel(text, page);
    l->setWordWrap(true);
    l->setProperty("role", "hint");
    root->addWidget(components::sectionHeading(fixedToolName(tool), page));
    root->addWidget(l);
    root->addStretch(1);
    return page;
}

QWidget* FixedToolPanels::buildText() {
    auto* page = new QWidget(this);
    page->setObjectName(QStringLiteral("textToolPanel"));
    auto* grid = new QGridLayout;
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(Theme::kPanelColumnGap);
    grid->setVerticalSpacing(Theme::kPanelRowGap);
    int row = 0;
    m_textVertical = new QCheckBox(tr("Vertical"), page);
    m_textVertical->setObjectName(QStringLiteral("textVertical"));
    control_tips::set({m_textVertical}, m_textVertical->text(), tr("Sets the text in columns, top to bottom, instead of rows."));
    grid->addWidget(new QLabel(tr("Layout"), page), row, 0);
    grid->addWidget(m_textVertical, row++, 1, 1, 2);
    m_textColor = new QWidget(page);
    m_textColor->setObjectName(QStringLiteral("textColor"));
    constexpr Theme::Px kChipWidth{32};  // px: a colour chip (component metric)
    m_textColor->setFixedSize(kChipWidth, Theme::compact::kControlSm);
    m_textColor->setAutoFillBackground(true);
    auto* colorLabel = new QLabel(tr("Color"), page);
    control_tips::set({m_textColor, colorLabel}, tr("Color"), tr("The text's colour, the main colour: choose it in the Color panel."));
    grid->addWidget(colorLabel, row, 0);
    grid->addWidget(m_textColor, row++, 1, Qt::AlignLeft);
    m_textSize = new QDoubleSpinBox(page);
    m_textSize->setObjectName(QStringLiteral("textSize"));
    m_textSize->setRange(1.0, 1000.0);
    m_textSize->setDecimals(0);
    m_textSize->setSuffix(tr(" px"));
    m_textSize->setKeyboardTracking(false);
    auto* sizeLabel = new QLabel(tr("Size"), page);
    control_tips::set({m_textSize, sizeLabel}, tr("Size"), tr("The letters' height in pixels, from 1 to 1000."));
    grid->addWidget(sizeLabel, row, 0);
    grid->addWidget(m_textSize, row++, 1, 1, 2);
    m_textBold = new QCheckBox(tr("Bold"), page);
    m_textBold->setObjectName(QStringLiteral("textBold"));
    m_textItalic = new QCheckBox(tr("Italic"), page);
    m_textItalic->setObjectName(QStringLiteral("textItalic"));
    control_tips::set({m_textBold}, m_textBold->text(), tr("Sets the text in the font's bold."));
    control_tips::set({m_textItalic}, m_textItalic->text(), tr("Sets the text in the font's italic, slanted."));
    grid->addWidget(new QLabel(tr("Styles"), page), row, 0);
    grid->addWidget(m_textBold, row, 1);
    grid->addWidget(m_textItalic, row++, 2);
    m_textFit = new QCheckBox(tr("Snap Text to Pixels"), page);
    m_textFit->setObjectName(QStringLiteral("textFitToPixelGrid"));
    control_tips::set({m_textFit}, m_textFit->text(), tr("Lines the letters up with whole pixels, so small text stays crisp."));
    grid->addWidget(m_textFit, row++, 0, 1, 3);
    grid->setColumnStretch(2, 1);

    m_fonts = new QListWidget(page);
    m_fonts->setObjectName(QStringLiteral("textFonts"));
    constexpr Theme::Px kFontsLeastHeight{220};  // px: about ten font names (component metric)
    m_fonts->setMinimumHeight(kFontsLeastHeight);
    control_tips::set({m_fonts}, tr("Font"), tr("The text's font: click one to use it."));
    for (const QString& family : QFontDatabase::families())
        if (!QFontDatabase::isPrivateFamily(family))
            new QListWidgetItem(family, m_fonts);
    // Every row as tall as the first, which has its font at once (keepRowsAsTallAsTheFirst): the rows given theirs as they show don't
    // move the list.
    m_fonts->setUniformItemSizes(true);
    if (m_fonts->count() > 0)
        m_fonts->item(0)->setFont(previewFont(m_fonts->item(0)->text()));
    new FontsAsRowsShow(m_fonts);
    connect(m_fonts->verticalScrollBar(), &QScrollBar::valueChanged, this, [this] { giveRowsInViewTheirFonts(m_fonts); });

    // The field to search the fonts, as the Keys page's search.
    auto* fontSearch = new QLineEdit(page);
    fontSearch->setObjectName(QStringLiteral("textFontSearch"));
    fontSearch->setPlaceholderText(tr("Search fonts"));
    fontSearch->setClearButtonEnabled(true);
    control_tips::set({fontSearch}, tr("Search fonts"),
                      tr("Shows only the fonts whose names contain what you type. Clear it to see every font again."));
    // The clear button takes its tip from Qt's clear action, which the button sets again each time the field fills or empties.
    if (auto* clear = fontSearch->findChild<QAction*>(QStringLiteral("_q_qlineeditclearaction")))
        clear->setToolTip(control_tips::html(tr("Clear"), tr("Empties the search, so every font shows again.")));
    // In the list, where its first row's text would stand (the style sheet's row padding), while no font's name matches.
    QLabel* noFontMatches = components::mutedLabel(tr("No fonts match"), m_fonts->viewport());
    noFontMatches->setObjectName(QStringLiteral("textFontsNoMatch"));
    noFontMatches->hide();
    auto* inFonts = new QVBoxLayout(m_fonts->viewport());
    inFonts->setContentsMargins(Theme::kSpace1, Theme::kSpaceHair, Theme::kSpace1, Theme::kSpaceHair);
    inFonts->addWidget(noFontMatches, 0, Qt::AlignTop);
    connect(fontSearch, &QLineEdit::textChanged, this, [this, noFontMatches](const QString& text) {
        noFontMatches->setVisible(!showFontsMatching(m_fonts, text));
        m_fonts->doItemsLayout();  // now, not at the next turn of the event loop, so the rows in view are known
        giveRowsInViewTheirFonts(m_fonts);
    });

    auto* fonts = new QVBoxLayout;
    fonts->setSpacing(Theme::kPanelRowGap);
    fonts->addWidget(fontSearch);
    fonts->addWidget(m_fonts, 1);
    auto* column = new QVBoxLayout(page);
    column->setContentsMargins(0, 0, 0, 0);
    column->addLayout(grid);
    column->addLayout(fonts, 1);

    connect(m_textVertical, &QCheckBox::toggled, this, [this](bool on) { edit([on](FixedToolOptions& o) { o.text.vertical = on; }); });
    connect(m_textFit, &QCheckBox::toggled, this, [this](bool on) { edit([on](FixedToolOptions& o) { o.text.fitToPixelGrid = on; }); });
    connect(m_textBold, &QCheckBox::toggled, this, [this](bool on) { edit([on](FixedToolOptions& o) { o.text.bold = on; }); });
    connect(m_textItalic, &QCheckBox::toggled, this, [this](bool on) { edit([on](FixedToolOptions& o) { o.text.italic = on; }); });
    connect(m_textSize, &QDoubleSpinBox::valueChanged, this,
            [this](double px) { edit([px](FixedToolOptions& o) { o.text.sizePx = px; }); });
    connect(m_fonts, &QListWidget::currentTextChanged, this, [this](const QString& family) {
        if (!family.isEmpty())
            edit([family](FixedToolOptions& o) { o.text.font = family; });
    });
    connect(m_tools, &ToolBox::colorChanged, this, &FixedToolPanels::showTextColor);
    showTextColor();
    return page;
}

void FixedToolPanels::showTextColor() {
    QPalette p = m_textColor->palette();
    p.setColor(QPalette::Window, m_tools->color());
    m_textColor->setPalette(p);
}

void FixedToolPanels::sync() {
    if (m_syncing)
        return;
    m_syncing = true;
    const FixedToolOptions& o = m_tools->fixedOptions();
    m_cutAndMove->setChecked(o.marquee.cutAndMove);
    m_moveOutlineOnly->setChecked(o.marquee.moveOutlineOnly);
    m_perspectiveBar->setValue(o.marquee.perspective);
    m_warpGridBar->setValue(o.marquee.warpCells);
    const Interpolation qualities[3] = {o.marquee.dragging, o.marquee.preview, o.marquee.final};
    for (int i = 0; i < 3; ++i)
        m_resample[i]->setCurrentIndex(m_resample[i]->findData(int(qualities[i])));

    if (QAbstractButton* b = m_lassoModes->button(int(o.lasso.mode)))
        b->setChecked(true);
    m_lassoAa->setChecked(o.lasso.antialias);
    m_lassoOutlineOnly->setChecked(o.marquee.moveOutlineOnly);

    if (QAbstractButton* b = m_wandModes->button(int(o.wand.mode)))
        b->setChecked(true);
    const bool enclosed = o.wand.mode == selection::WandMode::EnclosedTransparent;
    m_transparencyRow->setVisible(enclosed);  // Range of Transparency belongs to the transparent-area search,
    m_thresholdRow->setVisible(!enclosed);    // the colour threshold to the two similar-colour searches
    m_transparencyBar->setValue(o.wand.transparencyRange);
    m_thresholdBar->setValue(o.wand.colourThreshold);
    m_gapBar->setValue(o.wand.gapTolerance);
    m_gapRow->setEnabled(o.wand.mode != selection::WandMode::AllSimilar);  // joined or not, no gap matters
    if (QAbstractButton* b = m_wandSource->button(int(o.wand.source)))
        b->setChecked(true);
    m_wandAa->setChecked(o.wand.antialias);

    m_textVertical->setChecked(o.text.vertical);
    m_textFit->setChecked(o.text.fitToPixelGrid);
    m_textBold->setChecked(o.text.bold);
    m_textItalic->setChecked(o.text.italic);
    m_textSize->setValue(o.text.sizePx);
    const auto found = m_fonts->findItems(o.text.font, Qt::MatchExactly);
    m_fonts->setCurrentItem(found.isEmpty() ? m_fonts->item(0) : found.front());
    m_syncing = false;
}

}
