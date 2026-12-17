#include "ui/OptionsDialog.h"
#include "ui/UiSize.h"

#include "core/input/TabletStats.h"
#include "core/paint/StrokeMemory.h"
#include "core/util/ProjectLinks.h"

#include "platform/Platform.h"
#include "ui/KeysPage.h"
#include "ui/ResourcesPage.h"
#include "ui/Components.h"
#include "ui/TabletDiagnosticsDialog.h"
#include "ui/TabletInput.h"
#include "ui/Theme.h"

#include <QGuiApplication>
#include <QButtonGroup>
#include <QDoubleSpinBox>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDevice>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QTableWidget>
#include <QTextDocument>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <cmath>

namespace doodlebold {

namespace {

// The UI size list's Automatic entry: its item data, a size no listed entry has.
constexpr int kAutomaticUiSizeItem = 0;

// Big enough that a page's buttons show without scrolling (component metrics).
constexpr Theme::Px kOpeningWidth{960};   // component metric, described above
constexpr Theme::Px kOpeningHeight{640};  // component metric, described above
constexpr Theme::Px kLeastWidth{640};     // component metric: the least room for a page
constexpr Theme::Px kLeastHeight{420};    // component metric, as the width
constexpr int kMemoryInUseMs = 1000;  // how often "In use now" is read again while the dialog is open
constexpr double kMemoryStepGB = 0.5;
constexpr Theme::Px kPageRowHeight{34};  // component metric: a page list row, px (the style sheet's padding alone keeps it short)

QString gb(double value) {
    return QString::number(value, 'f', 1);
}

QVBoxLayout* addSection(QVBoxLayout* page, const QString& title) {
    QVBoxLayout* body = nullptr;
    page->addWidget(components::sectionCard(title, body));
    return body;
}

QLabel* help(const QString& text) {
    auto* label = components::mutedLabel(text);
    label->setContentsMargins(Theme::kSpace5, 0, 0, Theme::kSpaceHair);  // under its check box's text
    return label;
}

QCheckBox* option(const QString& text, const char* name, bool checked) {
    auto* box = new QCheckBox(text);
    box->setObjectName(QString::fromLatin1(name));
    box->setChecked(checked);
    return box;
}

QVBoxLayout* newPage() {
    auto* layout = new QVBoxLayout;
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(Theme::kCardGap);
    return layout;
}

// The user's own plugin folder: the one beside the program is often read-only, and this is where a downloaded plugin goes.
QString userPluginFolder() {
    return io::pluginFolders().constFirst();
}

QString tr(const char* text) {
    return QCoreApplication::translate("OptionsDialog", text);
}

// Options > Plugins' columns, in the order the table shows them.
enum PluginColumn {
    EnabledColumn,
    NameColumn,
    DescColumn,
    TypeColumn,
    LinkColumn,
    PluginColumnCount
};

// A tip holding a plugin's own text or a file's place, as plain text: a tip that looks like markup is otherwise shown as markup.
QString plainTip(const QString& text) {
    return Qt::convertFromPlainText(text, Qt::WhiteSpaceNormal);
}

// A cell of the plugin's own text: plain text on one line (a row has room for one), cut at the column's edge, the whole of it in
// the tip.
QTableWidgetItem* textCell(const QString& text, const QString& tip) {
    auto* item = new QTableWidgetItem(text.simplified());
    item->setFlags(Qt::ItemIsEnabled);
    if (!tip.isEmpty())
        item->setToolTip(plainTip(tip));
    return item;
}

// The plugin's name, or its file name until it has loaded and said what it is.
QTableWidgetItem* nameCell(const io::FoundPlugin& plugin) {
    // A name can be as long as the helper takes (4 KiB), and the Name column fits its longest: past this many characters it is cut,
    // so the description and link keep room (at 64, one name took most of the table's width and pushed them out of sight).
    constexpr qsizetype kNameShownMost = 32;
    const QString full = plugin.summary && !plugin.summary->name.isEmpty() ? plugin.summary->name : QFileInfo(plugin.path).fileName();
    const QString shown = full.size() > kNameShownMost ? full.left(kNameShownMost - 1) + QChar(0x2026) : full;
    QString tip = full + QLatin1Char('\n') + QDir::toNativeSeparators(plugin.path);
    if (!plugin.summary && plugin.choice == io::PluginChoice::Allowed)
        tip += QLatin1Char('\n') + tr("On, but it didn't load at this start.");
    return textCell(shown, tip);
}

// What the plugin adds, by type, with the formats themselves in the tip.
QTableWidgetItem* typeCell(const io::PluginSummary& summary) {
    if (summary.formats.isEmpty() && summary.filters.isEmpty())
        return textCell(tr("None"), tr("Adds no format or filter: each one it has was skipped (see the notes at start)."));
    QStringList types, added = summary.formats;
    if (!summary.formats.isEmpty())
        types << tr("File format");
    if (!summary.filters.isEmpty())
        types << tr("Filter");
    for (const QString& filter : summary.filters)
        added << tr("Effects › %1").arg(filter);
    return textCell(types.join(QStringLiteral(", ")), added.join(QLatin1Char('\n')));
}

// A plugin's source address: a link only when it is https, with no user name before the host (github.com@elsewhere.example would
// read as GitHub). It is written out in full as it is opened, the host in its plain-letter form, so a look-alike host shows as
// what it is. Anything else leaves the cell blank and is never opened.
QLabel* linkCell(const QString& source) {
    const QUrl url(source, QUrl::StrictMode);
    if (!url.isValid() || url.scheme() != QLatin1String("https") || url.host().isEmpty() || !url.userInfo().isEmpty())
        return nullptr;
    const QString shown = QString::fromLatin1(url.toEncoded());
    auto* label = new QLabel(QStringLiteral("<a href=\"%1\">%1</a>").arg(shown.toHtmlEscaped()));
    label->setObjectName(QStringLiteral("pluginSourceLink"));
    label->setTextFormat(Qt::RichText);
    label->setTextInteractionFlags(Qt::LinksAccessibleByMouse | Qt::LinksAccessibleByKeyboard);
    label->setContentsMargins(Theme::kSpace1, 0, Theme::kSpace1, 0);  // as the style sheet pads the table's other cells
    label->setToolTip(plainTip(shown));
    QObject::connect(label, &QLabel::linkActivated, label, [url] { links::open(url); });
    return label;
}

// One plugin's row: its switch, on while the user allows it, and what it said of itself the last time it loaded.
void addPluginRow(QTableWidget* table, int row, const io::FoundPlugin& plugin) {
    auto* enabled = new QTableWidgetItem;
    enabled->setFlags(Qt::ItemIsEnabled | Qt::ItemIsUserCheckable);
    enabled->setCheckState(plugin.choice == io::PluginChoice::Allowed ? Qt::Checked : Qt::Unchecked);
    enabled->setToolTip(plainTip(QDir::toNativeSeparators(plugin.path)));
    table->setItem(row, EnabledColumn, enabled);
    table->setItem(row, NameColumn, nameCell(plugin));
    if (!plugin.summary)
        return;
    const io::PluginSummary& summary = *plugin.summary;
    table->setItem(row, DescColumn, textCell(summary.description, summary.description));
    table->setItem(row, TypeColumn, typeCell(summary));
    if (QLabel* link = linkCell(summary.sourceUrl))
        table->setCellWidget(row, LinkColumn, link);
}

// A change kept at once that takes effect only at the next start. Not waited for: it has already been saved.
void tellToRestart(QWidget* parent, const QString& title, const QString& text, const char* name) {
    auto* box = new QMessageBox(QMessageBox::Information, title, text, QMessageBox::Ok, parent);
    box->setObjectName(QLatin1String(name));
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->open();
}

// Turning a plugin off is kept at once, but a plugin that has loaded can't be taken out of the running program, so the user is told
// it stays until the next start.
void tellPluginWaitsForARestart(QWidget* parent) {
    tellToRestart(parent, tr("Plugins"),
                  tr("Restart Doodlebold for this to take effect: a plugin that has loaded stays until Doodlebold starts again."),
                  "pluginRestartNotice");
}

// Every plugin found at start, one a row. A switch's change is kept at once, by the file's contents (io::savePluginChoice).
QTableWidget* pluginTable(const std::vector<io::FoundPlugin>& found) {
    auto* table = new QTableWidget(int(found.size()), PluginColumnCount);
    table->setObjectName(QStringLiteral("pluginTable"));
    table->setHorizontalHeaderLabels({tr("Enabled"), tr("Name"), tr("Desc"), tr("Type"), tr("Link")});
    table->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);  // over the cells' text, which starts at the left
    for (int column = 0; column < PluginColumnCount; ++column)
        table->horizontalHeaderItem(column)->setFont(Theme::font(Theme::TextRole::Overline));  // as the Keys list's group headings
    table->verticalHeader()->hide();
    table->setSelectionMode(QAbstractItemView::NoSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setWordWrap(false);  // a long description is cut at the column's edge, whole in its tip
    table->setShowGrid(false);
    for (int column : {EnabledColumn, NameColumn, TypeColumn})
        table->horizontalHeader()->setSectionResizeMode(column, QHeaderView::ResizeToContents);
    for (int column : {DescColumn, LinkColumn})
        table->horizontalHeader()->setSectionResizeMode(column, QHeaderView::Stretch);
    for (int row = 0; row < int(found.size()); ++row)
        addPluginRow(table, row, found[std::size_t(row)]);
    QObject::connect(table, &QTableWidget::itemChanged, table, [found](QTableWidgetItem* item) {
        if (item->column() != EnabledColumn)
            return;
        const io::FoundPlugin& plugin = found[std::size_t(item->row())];
        const bool on = item->checkState() == Qt::Checked;
        io::savePluginChoice(plugin.hash, plugin.path, on ? io::PluginChoice::Allowed : io::PluginChoice::Refused);
        if (!on)
            tellPluginWaitsForARestart(item->tableWidget()->window());
    });
    return table;
}

// The page's cards at its top, unless one stretches to fill the page (a list). A stretch under them rather than the layout aligned
// to the top: Qt caps an aligned layout at its size hint, so a card with wrapped text in a page narrower than the text's own width
// was given less than its wrapped height.
QWidget* pageOf(QVBoxLayout* layout) {
    bool fills = false;
    for (int i = 0; i < layout->count(); ++i)
        fills = fills || layout->stretch(i) > 0;
    if (!fills)
        layout->addStretch(1);
    auto* page = new QWidget;
    page->setObjectName(QStringLiteral("optionsPage"));
    page->setLayout(layout);
    auto* scroll = new QScrollArea;
    scroll->setObjectName(QStringLiteral("optionsPageScroll"));
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setWidget(page);
    return scroll;
}

}

OptionsDialog::OptionsDialog(const AppOptions::Values& initial, QWidget* parent) : QDialog(parent) {
    setObjectName(QStringLiteral("optionsDialog"));
    setWindowTitle(tr("Options"));

    m_pages = new QListWidget;
    m_pages->setObjectName(QStringLiteral("optionsPages"));
    m_stack = new QStackedWidget;
    const AppOptions::Values v = AppOptions::clamped(initial);

    addPage(tr("Pen Tablet"), penTabletPage());
    addPage(tr("Performance"), environmentPage());
    addPage(tr("View"), preferencePage());
    addPage(tr("Drawing"), drawingPage());
    addPage(tr("Keys"), buildKeysPage(v));
    addPage(tr("Timelapse"), timelapsePage());
    addPage(tr("Recovery"), recoveryPage());

    m_tabletInput->button(int(v.tabletInput))->setChecked(true);
    m_minimumPressure->setValue(v.minimumPressure);
    m_fullPressure->setValue(v.fullPressure);
    m_frostedMenus->setChecked(v.frostedMenus);
    m_zoomedOutGiven = v.zoomedOut;
    m_zoomedOutShown = v.zoomedOut == AppOptions::ZoomedOut::Fast ? 1 : 0;
    m_zoomedOut->setCurrentIndex(m_zoomedOutShown);
    m_undoSteps->setValue(v.undoSteps);
    m_undoPlace->setCurrentIndex(int(v.undoPlace));
    m_undoDiskGB->setValue(v.undoDiskGB);
    showUndoDiskLimit();
    m_brushOutline->setChecked(v.brushOutline);
    m_strokeTiming->setChecked(v.strokeTiming);
    m_memoryGBGiven = v.customMemoryGB;
    m_memoryGBCustom =
        v.customMemoryGB > 0.0 ? v.customMemoryGB : std::floor(AppOptions::automaticMemoryGB() / kMemoryStepGB) * kMemoryStepGB;
    m_memory->setCurrentIndex(v.customMemory ? 1 : 0);
    showMemoryAmount();
    m_keepBrushesInMemory->setChecked(v.keepBrushesInMemory);
    m_frameFolder->setText(QDir::toNativeSeparators(v.frameFolder));
    m_fitOnReset->setChecked(v.fitOnResetPosition);
    m_swapWheel->setChecked(v.swapWheelZoom);
    m_wheelAtCentre->setChecked(v.wheelZoomAtCentre);
    m_checkForUpdates->setChecked(v.checkForUpdatesAtStart);
    m_uiSizeCustom->setValue(v.uiSize);
    const int listed = m_uiSize->findData(v.automaticUiSize ? kAutomaticUiSizeItem : v.uiSize);
    m_uiSize->setCurrentIndex(listed >= 0 ? listed : m_uiSize->count() - 1);
    showUiSize();
    m_recordNewCanvases->setChecked(v.recordNewCanvases);
    m_quickShapes->setChecked(v.quickShapes);
    m_quickShapeHold->setValue(v.quickShapeHoldMs / 1000.0);
    m_quickShapeHold->setEnabled(v.quickShapes);
    m_saveRecoveryCopies->setChecked(v.saveRecoveryCopies);
    m_recoveryMinutes->setValue(v.recoveryMinutes);
    m_recoveryCopiesKept->setValue(v.recoveryCopiesKept);
    m_recoveryFolder->setText(QDir::toNativeSeparators(v.recoveryFolder));
    enableRecoveryControls(v.saveRecoveryCopies);

    auto* splitter = new QSplitter;
    splitter->setObjectName(QStringLiteral("optionsSplitter"));
    splitter->setHandleWidth(12);
    splitter->addWidget(m_pages);
    splitter->addWidget(m_stack);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes({200, 760});
    splitter->setChildrenCollapsible(false);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    auto* layout = new QVBoxLayout(this);
    Theme::padDialog(layout, true);  // resizable: a page with a list wants room
    layout->addWidget(splitter, 1);
    layout->addWidget(buttons);
    setMinimumSize(kLeastWidth, kLeastHeight);
    resize(kOpeningWidth, kOpeningHeight);

    connect(m_pages, &QListWidget::currentRowChanged, m_stack, &QStackedWidget::setCurrentIndex);
    m_pages->setCurrentRow(0);
}

// The pages are listed alphabetically, in the language shown, wherever they're added: Resources and Plugins come later.
void OptionsDialog::addPage(const QString& name, QWidget* page) {
    int at = 0;
    while (at < m_pages->count() && QString::localeAwareCompare(m_pages->item(at)->text(), name) < 0)
        ++at;
    m_pages->insertItem(at, name);
    // The style sheet's padding alone does not make a list row taller.
    m_pages->item(at)->setSizeHint(QSize(0, kPageRowHeight));
    m_stack->insertWidget(at, page);
}

void OptionsDialog::addResourcesPage(BrushResourceLibrary* library, ToolBox* tools) {
    addPage(tr("Resources"), new ResourcesPage(library, tools));
}

// Each plugin found at start, with its switch for the next start: a plugin's code can't be taken out of a running program. One that
// has never loaded has said nothing of itself yet: it can't run before the user allows it.
void OptionsDialog::addPluginsPage(const std::vector<io::FoundPlugin>& found) {
    QVBoxLayout* page = newPage();
    QVBoxLayout* body = addSection(page, tr("Plugins Found"));
    body->addWidget(pluginTable(found), 1);
    if (found.empty())
        body->addWidget(components::mutedLabel(tr("No plugins were found. Doodlebold looks in:\n%1")
                                                   .arg(QDir::toNativeSeparators(io::pluginFolders().join(QLatin1Char('\n'))))));
    auto* footer = new QHBoxLayout;
    footer->addWidget(components::mutedLabel(tr("A plugin runs in a restricted process of its own, but it reads and writes the files "
                                                "you open and save with it: turn on only plugins you trust. A change takes effect "
                                                "when Doodlebold starts again. Hold Shift as it starts to start it without any "
                                                "plugin.")),
                      1);
    auto* openFolder = new QPushButton(tr("Open Plugins Folder"));
    openFolder->setObjectName(QStringLiteral("openPluginFolderButton"));
    openFolder->setToolTip(QDir::toNativeSeparators(userPluginFolder()));
    connect(openFolder, &QPushButton::clicked, this, [] {
        const QString folder = userPluginFolder();
        QDir().mkpath(folder);  // a new user has none yet, and a file manager can't open what isn't there
        links::open(QUrl::fromLocalFile(folder));
    });
    footer->addWidget(openFolder, 0, Qt::AlignTop);
    body->addLayout(footer);
    page->setStretch(0, 1);  // the list fills the page
    addPage(tr("Plugins"), pageOf(page));
}

QWidget* OptionsDialog::penTabletPage() {
    QVBoxLayout* page = newPage();
    buildDetectedTabletSection(page);
    QVBoxLayout* layout = addSection(page, tr("Pen Pressure"));
    auto* row = new QHBoxLayout;
    row->addWidget(new QLabel(tr("Ignore pressure below:")));
    m_minimumPressure = new QSpinBox;
    m_minimumPressure->setObjectName(QStringLiteral("minimumPressureSpin"));
    m_minimumPressure->setRange(0, 100);
    row->addWidget(m_minimumPressure);
    row->addWidget(new QLabel(tr("%")));
    row->addStretch(1);
    layout->addLayout(row);
    layout->addWidget(help(tr("A pen touch lighter than this counts as no pressure.")));
    row = new QHBoxLayout;
    row->addWidget(new QLabel(tr("Full pressure at:")));
    m_fullPressure = new QSpinBox;
    m_fullPressure->setObjectName(QStringLiteral("fullPressureSpin"));
    m_fullPressure->setRange(1, 100);
    row->addWidget(m_fullPressure);
    row->addWidget(new QLabel(tr("%")));
    row->addStretch(1);
    layout->addLayout(row);
    layout->addWidget(help(tr("Pressing this hard or harder gives a tool its full width and density.")));
    return pageOf(page);
}

// What the user is drawing with, at the top of Options › Pen Tablet (round 5, 2026-12-15, the approved mock 3): the tablet, the
// pen and what it can do, and the way its input comes in, with Tablet Diagnostics a click away.
void OptionsDialog::buildDetectedTabletSection(QVBoxLayout* page) {
    QVBoxLayout* layout = addSection(page, tr("Detected Tablet"));
    QGridLayout* rows =
        components::termList({{tr("Tablet"), {}}, {tr("Pen"), {}}, {tr("Connected through"), {}}}, components::Density::Comfortable);
    rows->setContentsMargins(0, 0, 0, 0);  // the section's own rows, not help under an option, so in line with the button below
    m_tabletRows = new QWidget;
    m_tabletRows->setObjectName(QStringLiteral("detectedTabletRows"));
    m_tabletRows->setLayout(rows);
    const auto value = [rows](int row, const char* name) {
        auto* label = qobject_cast<QLabel*>(rows->itemAtPosition(row, 1)->widget());
        label->setObjectName(QLatin1String(name));
        return label;
    };
    m_tabletName = value(0, "detectedTabletName");
    m_tabletPen = value(1, "detectedTabletPen");
    m_tabletConnection = value(2, "detectedTabletConnection");
    layout->addWidget(m_tabletRows);

    auto* row = new QHBoxLayout;
    m_tabletDiagnostics = new QPushButton(tr("Tablet Diagnostics…"));
    m_tabletDiagnostics->setObjectName(QStringLiteral("tabletDiagnosticsButton"));
    m_tabletDiagnostics->setEnabled(false);  // until followTablet() gives it the readings
    row->addWidget(m_tabletDiagnostics);
    row->addStretch(1);  // the button keeps its own width
    layout->addLayout(row);
    connect(m_tabletDiagnostics, &QPushButton::clicked, this, &OptionsDialog::openTabletDiagnostics);
    buildTabletInputRows(layout);
    showDetectedTablet();
}

// Wintab or Windows Ink, from the next start (round 5, item 9; the approved mock 3), Wintab first as the default. Built everywhere,
// so values() keeps the choice, and shown only on Windows, the one system it changes anything on.
void OptionsDialog::buildTabletInputRows(QVBoxLayout* layout) {
    m_tabletInputRow = new QWidget;
    m_tabletInputRow->setObjectName(QStringLiteral("tabletInputRow"));
    auto* row = new QHBoxLayout(m_tabletInputRow);
    row->setContentsMargins(0, 0, 0, 0);
    row->addWidget(new QLabel(tr("Tablet input:")));
    auto* choice = new QHBoxLayout;
    choice->setSpacing(Theme::kSpace1);  // one segmented choice, closer than separate controls, as Bulk Change's
    m_tabletInput = new QButtonGroup(this);
    struct Input {
        AppOptions::TabletInput input;
        QString text;
        QString name;
    };
    const Input inputs[] = {{AppOptions::TabletInput::Wintab, tr("Wintab"), QStringLiteral("tabletInputWintab")},
                            {AppOptions::TabletInput::WindowsInk, tr("Windows Ink"), QStringLiteral("tabletInputWindowsInk")}};
    for (const auto& [input, text, name] : inputs) {
        auto* button = new QPushButton(text);
        button->setObjectName(name);
        button->setCheckable(true);
        button->setAutoDefault(false);
        m_tabletInput->addButton(button, int(input));
        choice->addWidget(button);
    }
    row->addLayout(choice);
    row->addStretch(1);
    layout->addWidget(m_tabletInputRow);
    // In the section itself, not in the row's widget: a wrapped label nested there was given less height than its lines need.
    m_tabletInputHelp = help(tr("Wintab reads the pen through your tablet's driver, as most painting programs do. Windows Ink suits "
                                "built-in pens, touch screens and tablets that work better with it. Where Wintab can't start, "
                                "Doodlebold uses Windows Ink. Takes effect after Doodlebold restarts."));
    m_tabletInputHelp->setObjectName(QStringLiteral("tabletInputHelp"));
    layout->addWidget(m_tabletInputHelp);
    const bool onWindows = QGuiApplication::platformName() == QLatin1String("windows");
    m_tabletInputRow->setVisible(onWindows);
    m_tabletInputHelp->setVisible(onWindows);
}

void OptionsDialog::showDetectedTablet() {
    showTablet(TabletInput::detectTablet(QInputDevice::devices(), QGuiApplication::platformName(),
                                         m_tabletStats ? m_tabletStats->lastTablet() : InputDeviceInfo{}, platform::penTabletName));
}

void OptionsDialog::showTablet(const TabletInput::DetectedTablet& found) {
    m_tabletRows->setVisible(!found.tablet.isEmpty());  // with no tablet listed, only the button shows
    m_tabletName->setText(found.tablet);
    m_tabletPen->setText(found.pen);
    m_tabletConnection->setText(found.connection);
}

void OptionsDialog::followTablet(TabletStats* stats) {
    m_tabletStats = stats;
    m_tabletDiagnostics->setEnabled(true);
    connect(stats, &TabletStats::proximityChanged, this, &OptionsDialog::showDetectedTablet);
    showDetectedTablet();  // the pen that last came near, now that it's known
}

// Over Options, not the main window: Options is modal to the main window, which would leave a dialog of the main window's
// unable to take the pen or the mouse.
void OptionsDialog::openTabletDiagnostics() {
    auto* dlg = new TabletDiagnosticsDialog(m_tabletStats, this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->show();
}

// Options > Performance: feedback, "Lets remove the cores option, and add your settings instead". Nothing
// here changes how a stroke looks.
QWidget* OptionsDialog::environmentPage() {
    QVBoxLayout* page = newPage();
    QVBoxLayout* layout = addSection(page, tr("Display"));
    m_frostedMenus = option(tr("Frosted menus"), "frostedMenusCheck", true);
    layout->addWidget(m_frostedMenus);
    layout->addWidget(help(tr("Menus and popups blur what is behind them, where the desktop can. Turn it off if menus open "
                              "slowly. A menu that is open changes once it closes.")));
    auto* row = new QHBoxLayout;
    row->addWidget(new QLabel(tr("Display when zoomed out:")));
    m_zoomedOut = new QComboBox;
    m_zoomedOut->setObjectName(QStringLiteral("zoomedOutCombo"));
    m_zoomedOut->addItem(tr("Smooth"));
    m_zoomedOut->addItem(tr("Fast"));
    row->addWidget(m_zoomedOut);
    row->addStretch(1);
    layout->addLayout(row);
    layout->addWidget(help(tr("Fast shows a zoomed-out canvas without smoothing it: rougher, but quicker on weak graphics "
                              "with a large canvas. The picture itself is the same. Until you pick one, it is Fast for a large "
                              "canvas where the computer draws without a graphics card, and Smooth otherwise.")));
    m_brushOutline = option(tr("Brush outline under the pen"), "brushOutlineCheck", true);
    layout->addWidget(m_brushOutline);
    layout->addWidget(help(tr("Off, the painting tools show a small cross in place of the brush's outline.")));
    // Memory second, under Display (feedback: "In the performance tab in options, move the memory section below the first
    // section").
    buildMemorySection(page);

    layout = addSection(page, tr("Undo"));
    row = new QHBoxLayout;
    row->addWidget(new QLabel(tr("Undo history:")));
    m_undoSteps = new QSpinBox;
    m_undoSteps->setObjectName(QStringLiteral("undoStepsSpin"));
    m_undoSteps->setRange(AppOptions::kLeastUndoSteps, AppOptions::kMostUndoSteps);
    row->addWidget(m_undoSteps);
    row->addWidget(new QLabel(tr("steps")));
    row->addStretch(1);
    layout->addLayout(row);
    layout->addWidget(help(tr("Canvases made or opened from now on keep this many; an open canvas keeps the number it was opened "
                              "with.")));
    buildUndoPlaceRows(layout);
    buildFrameSection(page);  // next to the undo files' place, as its own folder is

    layout = addSection(page, tr("Stroke Timing"));
    m_strokeTiming = option(tr("Show stroke timing"), "strokeTimingCheck", false);
    layout->addWidget(m_strokeTiming);
    layout->addWidget(help(tr("A small readout in the corner of the canvas shows how long each stroke's pen events take to "
                              "paint, so you can see whether lag comes from the brush.")));
    return pageOf(page);
}

// Where undo steps keep their pixels, a note on what each choice trades, and the disk space they may take there: the disk row
// and its help shown only where steps go to disk.
void OptionsDialog::buildUndoPlaceRows(QVBoxLayout* layout) {
    auto* row = new QHBoxLayout;
    row->addWidget(new QLabel(tr("Keep undo steps in:")));
    m_undoPlace = new QComboBox;
    m_undoPlace->setObjectName(QStringLiteral("undoPlaceCombo"));
    // In the order of AppOptions::UndoPlace, each with what it trades, all shown so they can be compared.
    const QList<std::pair<QString, QString>> places = {
        {tr("Automatic"), tr("Best for most. Fast undo; older steps move to disk when memory fills.")},
        {tr("Memory only"), tr("Fastest undo, no disk use. Older steps are lost when memory fills.")},
        {tr("Disk only"), tr("Least memory, for huge canvases. Undo is slower.")},
    };
    for (const auto& place : places)
        m_undoPlace->addItem(place.first);
    row->addWidget(m_undoPlace);
    row->addStretch(1);
    layout->addLayout(row);
    layout->addLayout(components::termList(places, components::Density::Comfortable));

    m_undoDiskRow = new QWidget;
    m_undoDiskRow->setObjectName(QStringLiteral("undoDiskLimitRow"));
    row = new QHBoxLayout(m_undoDiskRow);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(layout->spacing());  // as the rows laid in the section itself, which take its spacing
    row->addWidget(new QLabel(tr("Disk space for undo:")));
    m_undoDiskGB = new QSpinBox;
    m_undoDiskGB->setObjectName(QStringLiteral("undoDiskLimitSpin"));
    m_undoDiskGB->setRange(AppOptions::kLeastUndoDiskGB, AppOptions::kMostUndoDiskGB);
    m_undoDiskGB->setSuffix(tr(" GB"));
    row->addWidget(m_undoDiskGB);
    auto* ofDisk = components::mutedLabel(tr("of disk"));
    ofDisk->setWordWrap(false);  // two words beside a stretch: wrapped, they could break onto two lines
    row->addWidget(ofDisk);
    row->addStretch(1);
    layout->addWidget(m_undoDiskRow);
    // In the section itself, not in the row's widget: a wrapped label nested there was given less height than its lines need.
    m_undoDiskHelp = help(tr("Shared by all open canvases. When it's full, the oldest steps are let go. A choice applies to every "
                             "canvas from its next step."));
    m_undoDiskHelp->setObjectName(QStringLiteral("undoDiskLimitHelp"));
    layout->addWidget(m_undoDiskHelp);
    connect(m_undoPlace, &QComboBox::currentIndexChanged, this, &OptionsDialog::showUndoDiskLimit);
}

void OptionsDialog::showUndoDiskLimit() {
    const bool toDisk = m_undoPlace->currentIndex() != int(AppOptions::UndoPlace::RamOnly);
    m_undoDiskRow->setVisible(toDisk);
    m_undoDiskRow->setEnabled(toDisk);
    m_undoDiskHelp->setVisible(toDisk);
}

// What painting may use, and whether a brush too large for it is kept to what fits (the decisions of 2026-11-08).
void OptionsDialog::buildMemorySection(QVBoxLayout* page) {
    QVBoxLayout* layout = addSection(page, tr("Memory"));
    m_memorySection = layout->parentWidget();
    auto* row = new QHBoxLayout;
    row->addWidget(new QLabel(tr("Memory Doodlebold may use:")));
    m_memory = new QComboBox;
    m_memory->setObjectName(QStringLiteral("memoryCombo"));
    m_memory->addItem(tr("Automatic"));
    m_memory->addItem(tr("Custom"));
    row->addWidget(m_memory);
    m_memoryGB = new QDoubleSpinBox;
    m_memoryGB->setObjectName(QStringLiteral("memorySpin"));
    m_memoryGB->setDecimals(1);
    m_memoryGB->setSingleStep(kMemoryStepGB);
    m_memoryGB->setRange(1.0, std::max(1.0, std::floor(AppOptions::machineMemoryGB() / kMemoryStepGB) * kMemoryStepGB));
    m_memoryGB->setSuffix(tr(" GB"));
    row->addWidget(m_memoryGB);
    row->addStretch(1);
    layout->addLayout(row);
    layout->addWidget(help(tr("Automatic leaves room for the system and other programs: on this computer that's %1 GB of %2 GB. "
                              "Custom sets your own amount, from 1 GB up to this computer's memory. Strokes are kept within it.")
                               .arg(gb(AppOptions::automaticMemoryGB()), gb(AppOptions::machineMemoryGB()))));
    m_memoryInUse = help(QString());
    m_memoryInUse->setObjectName(QStringLiteral("memoryInUseLabel"));
    layout->addWidget(m_memoryInUse);
    m_keepBrushesInMemory = option(tr("Keep brushes within this memory"), "keepBrushesInMemoryCheck", true);
    layout->addWidget(m_keepBrushesInMemory);
    layout->addWidget(help(tr("A brush too large for it is kept to the largest size that fits, so painting is never cut short. "
                              "Off, any size paints; a stroke that runs out still stops partway instead of closing the program, "
                              "with a note in the corner.")));
    connect(m_memory, &QComboBox::currentIndexChanged, this, [this] {
        if (!m_memoryGB->isEnabled()) {
            showMemoryAmount();
            return;
        }
        m_memoryGBCustom = m_memoryGB->value();  // leaving Custom: kept for coming back to it
        showMemoryAmount();
    });
    connect(m_memoryGB, &QDoubleSpinBox::valueChanged, this, &OptionsDialog::showMemoryInUse);
    auto* timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, &OptionsDialog::showMemoryInUse);
    timer->start(kMemoryInUseMs);
}

// The folder the files of animation frames go to past their memory, a share of the Memory section's (decided 2026-12-15; it
// had its own setting until then): the recovery folder's row, for these (decided 2026-12-13).
void OptionsDialog::buildFrameSection(QVBoxLayout* page) {
    QVBoxLayout* layout = addSection(page, tr("Animation Frames"));
    auto* row = new QHBoxLayout;
    row->addWidget(new QLabel(tr("Folder for frames:")));
    m_frameFolder = new QLineEdit;
    m_frameFolder->setObjectName(QStringLiteral("frameFolderEdit"));
    row->addWidget(m_frameFolder, 1);
    m_frameFolderBrowse = new QPushButton(tr("Browse…"));
    m_frameFolderBrowse->setObjectName(QStringLiteral("frameFolderBrowse"));
    row->addWidget(m_frameFolderBrowse);
    layout->addLayout(row);
    m_frameMemoryHelp = help(QString());  // its amount follows the Memory section's (showMemoryInUse)
    m_frameMemoryHelp->setObjectName(QStringLiteral("frameMemoryHelp"));
    layout->addWidget(m_frameMemoryHelp);
    connect(m_frameFolderBrowse, &QPushButton::clicked, this, [this] {
        const QString folder = QFileDialog::getExistingDirectory(this, tr("Folder for Frames"), m_frameFolder->text());
        if (!folder.isEmpty())
            m_frameFolder->setText(QDir::toNativeSeparators(folder));
    });
}

// Automatic shows its own amount, greyed; Custom the user's, or Automatic's rounded down to a step to start from.
void OptionsDialog::showMemoryAmount() {
    const bool custom = m_memory->currentIndex() == 1;
    m_memoryGB->setEnabled(custom);
    m_memoryGB->setValue(custom ? m_memoryGBCustom : AppOptions::automaticMemoryGB());
    showMemoryInUse();
}

void OptionsDialog::showMemoryInUse() {
    constexpr double kBytesPerGB = 1024.0 * 1024.0 * 1024.0;
    const double allowed = m_memory->currentIndex() == 1 ? m_memoryGB->value() : AppOptions::automaticMemoryGB();
    m_memoryInUse->setText(
        tr("In use now: %1 GB of %2 GB").arg(gb(static_cast<double>(stroke_memory::heldBytes()) / kBytesPerGB), gb(allowed)));
    m_frameMemoryHelp->setText(tr("Frames away from the one you're on are kept in memory, up to a quarter of the memory "
                                  "Doodlebold may use (%1 GB). Past that, they go to this folder while Doodlebold runs, and are "
                                  "deleted when it closes. Takes effect after Doodlebold restarts.")
                                   .arg(gb(allowed * AppOptions::kFrameMemoryShare)));
}

void OptionsDialog::showMemorySection() {
    for (int i = 0; i < m_pages->count(); ++i)
        if (m_pages->item(i)->text() == tr("Performance"))
            m_pages->setCurrentRow(i);
    // Once it's laid out, which it isn't until it shows.
    QTimer::singleShot(0, this, [this] {
        if (auto* scroll = qobject_cast<QScrollArea*>(m_stack->currentWidget()))
            scroll->ensureWidgetVisible(m_memorySection);
    });
}

void OptionsDialog::showKeysRow(const QString& id) {
    for (int i = 0; i < m_pages->count(); ++i)
        if (m_pages->item(i)->text() == tr("Keys"))
            m_pages->setCurrentRow(i);
    m_keys->listenAt(id);
}

void OptionsDialog::buildUiSizeRow(QVBoxLayout* layout) {
    auto* row = new QHBoxLayout;
    row->addWidget(new QLabel(tr("UI size:")));
    m_uiSize = new QComboBox;
    m_uiSize->setObjectName(QStringLiteral("uiSizeCombo"));
    m_automaticUiSize = ui_size::automatic(QGuiApplication::primaryScreen());
    m_uiSize->addItem(tr("Automatic (%1%)").arg(m_automaticUiSize), kAutomaticUiSizeItem);
    for (const int percent : AppOptions::kUiSizes)
        m_uiSize->addItem(QStringLiteral("%1%").arg(percent), percent);
    m_uiSize->addItem(tr("Custom"));
    row->addWidget(m_uiSize);
    m_uiSizeCustom = new QSpinBox;
    m_uiSizeCustom->setObjectName(QStringLiteral("uiSizeSpin"));
    m_uiSizeCustom->setRange(AppOptions::kLeastUiSize, AppOptions::kMostUiSize);
    m_uiSizeCustom->setSuffix(QStringLiteral("%"));
    row->addWidget(m_uiSizeCustom);
    row->addStretch(1);
    layout->addLayout(row);
    layout->addWidget(help(tr("Automatic picks the size from the screen at each start: the largest that fits the window on it. "
                              "Smaller sizes fit the panels on a small screen and leave the canvas more room; larger ones suit a "
                              "screen the desktop doesn't scale up enough. Custom takes any size from %1% to %2%. Takes effect "
                              "after Doodlebold restarts. The canvas's 100% stays the same size.")
                               .arg(AppOptions::kLeastUiSize)
                               .arg(AppOptions::kMostUiSize)));
    connect(m_uiSize, &QComboBox::currentIndexChanged, this, &OptionsDialog::showUiSize);
}

// The box shows only for Custom (feedback, 2026-12-12); it holds a listed size, and Automatic's, too, so Custom starts from the
// size picked before.
void OptionsDialog::showUiSize() {
    const QVariant listed = m_uiSize->currentData();
    m_uiSizeCustom->setVisible(!listed.isValid());
    if (listed.isValid())
        m_uiSizeCustom->setValue(listed.toInt() == kAutomaticUiSizeItem ? m_automaticUiSize : listed.toInt());
}

void OptionsDialog::tellUiSizeWaitsForARestart(QWidget* parent) {
    tellToRestart(parent, tr("UI Size"), tr("Restart Doodlebold for the new UI size to take effect."), "uiSizeRestartNotice");
}

QWidget* OptionsDialog::preferencePage() {
    QVBoxLayout* page = newPage();
    // Feedback: on a laptop's small screen the window ran off the bottom, and the brush settings with it.
    QVBoxLayout* layout = addSection(page, tr("Interface"));
    buildUiSizeRow(layout);
    layout = addSection(page, tr("View"));
    m_fitOnReset = option(tr("Fit the canvas to the window when resetting the view"), "fitOnResetCheck", false);
    m_swapWheel = option(tr("Reverse the mouse wheel's zoom direction"), "swapWheelCheck", false);
    m_wheelAtCentre = option(tr("Mouse wheel always zooms at the center of the view"), "wheelAtCentreCheck", false);
    layout->addWidget(m_fitOnReset);
    layout->addWidget(m_swapWheel);
    layout->addWidget(m_wheelAtCentre);
    layout = addSection(page, tr("Updates"));
    m_checkForUpdates = option(tr("Check for updates at start"), "checkForUpdatesCheck", true);
    layout->addWidget(m_checkForUpdates);
    layout->addWidget(help(tr("Once a day at most, Doodlebold asks GitHub for its latest release and tells you if it is newer. "
                              "Nothing is downloaded. Help > Check for Updates asks at any time.")));
    return pageOf(page);
}

QWidget* OptionsDialog::drawingPage() {
    QVBoxLayout* page = newPage();
    QVBoxLayout* layout = addSection(page, tr("Quick Shapes"));
    m_quickShapes = option(tr("Turn a stroke into a shape when the pen is held still"), "quickShapesCheck", true);
    layout->addWidget(m_quickShapes);
    auto* row = new QHBoxLayout;
    row->addWidget(new QLabel(tr("Hold for:")));
    m_quickShapeHold = new QDoubleSpinBox;
    m_quickShapeHold->setObjectName(QStringLiteral("quickShapeHoldSpin"));
    m_quickShapeHold->setDecimals(1);
    m_quickShapeHold->setRange(0.3, 3.0);
    m_quickShapeHold->setSingleStep(0.1);
    row->addWidget(m_quickShapeHold);
    row->addWidget(new QLabel(tr("seconds")));
    row->addStretch(1);
    layout->addLayout(row);
    layout->addWidget(help(tr("Draw a triangle, square, rectangle, circle, oval or polygon and keep the pen down at the end: it "
                              "becomes that shape in your brush, ready to resize and turn.")));
    connect(m_quickShapes, &QCheckBox::toggled, m_quickShapeHold, &QWidget::setEnabled);
    return pageOf(page);
}

// The keys held on the canvas moved here from the Drawing page.
QWidget* OptionsDialog::buildKeysPage(const AppOptions::Values& v) {
    QVBoxLayout* page = newPage();
    m_keys = new KeysPage(v);
    page->addWidget(m_keys, 1);  // the list fills the page
    return pageOf(page);
}

QWidget* OptionsDialog::timelapsePage() {
    QVBoxLayout* page = newPage();
    QVBoxLayout* layout = addSection(page, tr("Recording"));
    m_recordNewCanvases = option(tr("Record new canvases"), "recordNewCanvasesCheck", true);
    layout->addWidget(m_recordNewCanvases);
    layout->addWidget(help(tr("Every new canvas, and every picture opened without a recording, starts recording a timelapse of how it "
                              "is painted. The recording is kept in the .doodle file. Off: nothing records until you choose "
                              "File > Record Timelapse on a canvas. A canvas can pause or delete its recording from the REC mark at "
                              "the top of its window.")));
    return pageOf(page);
}

QWidget* OptionsDialog::recoveryPage() {
    QVBoxLayout* page = newPage();
    QVBoxLayout* layout = addSection(page, tr("Recovery Copies"));
    m_saveRecoveryCopies = option(tr("Save recovery copies"), "saveRecoveryCopiesCheck", true);
    layout->addWidget(m_saveRecoveryCopies);
    layout->addWidget(help(tr("Every few minutes, each canvas with unsaved changes is copied. If Doodlebold closes unexpectedly, "
                              "the next start offers to restore them. Saving or closing a canvas deletes its copies.")));
    auto* row = new QHBoxLayout;
    row->addWidget(new QLabel(tr("Save a copy every:")));
    m_recoveryMinutes = new QSpinBox;
    m_recoveryMinutes->setObjectName(QStringLiteral("recoveryMinutesSpin"));
    m_recoveryMinutes->setRange(AppOptions::kLeastRecoveryMinutes, AppOptions::kMostRecoveryMinutes);
    row->addWidget(m_recoveryMinutes);
    row->addWidget(new QLabel(tr("minutes")));
    row->addStretch(1);
    layout->addLayout(row);
    row = new QHBoxLayout;
    row->addWidget(new QLabel(tr("Keep:")));
    m_recoveryCopiesKept = new QSpinBox;
    m_recoveryCopiesKept->setObjectName(QStringLiteral("recoveryCopiesKeptSpin"));
    m_recoveryCopiesKept->setRange(AppOptions::kLeastRecoveryCopiesKept, AppOptions::kMostRecoveryCopiesKept);
    row->addWidget(m_recoveryCopiesKept);
    row->addWidget(new QLabel(tr("newest copies of each canvas")));
    row->addStretch(1);
    layout->addLayout(row);
    row = new QHBoxLayout;
    row->addWidget(new QLabel(tr("Folder:")));
    m_recoveryFolder = new QLineEdit;
    m_recoveryFolder->setObjectName(QStringLiteral("recoveryFolderEdit"));
    row->addWidget(m_recoveryFolder, 1);
    m_recoveryBrowse = new QPushButton(tr("Browse…"));
    m_recoveryBrowse->setObjectName(QStringLiteral("recoveryFolderBrowse"));
    row->addWidget(m_recoveryBrowse);
    layout->addLayout(row);
    layout->addWidget(help(tr("The copies are .doodle files, in a folder of their own for each time Doodlebold runs.")));
    connect(m_saveRecoveryCopies, &QCheckBox::toggled, this, &OptionsDialog::enableRecoveryControls);
    connect(m_recoveryBrowse, &QPushButton::clicked, this, [this] {
        const QString folder = QFileDialog::getExistingDirectory(this, tr("Recovery Folder"), m_recoveryFolder->text());
        if (!folder.isEmpty())
            m_recoveryFolder->setText(QDir::toNativeSeparators(folder));
    });
    return pageOf(page);
}

void OptionsDialog::enableRecoveryControls(bool on) {
    for (QWidget* control : std::initializer_list<QWidget*>{m_recoveryMinutes, m_recoveryCopiesKept, m_recoveryFolder, m_recoveryBrowse})
        control->setEnabled(on);
}

void OptionsDialog::showGraphicsChoice(bool fast) {
    if (m_zoomedOutGiven != AppOptions::ZoomedOut::ByGraphics)
        return;
    m_zoomedOutShown = fast ? 1 : 0;
    m_zoomedOut->setCurrentIndex(m_zoomedOutShown);
}

AppOptions::Values OptionsDialog::values() const {
    AppOptions::Values v;
    v.tabletInput = AppOptions::TabletInput(m_tabletInput->checkedId());
    v.minimumPressure = m_minimumPressure->value();
    v.fullPressure = m_fullPressure->value();
    v.frostedMenus = m_frostedMenus->isChecked();
    if (m_zoomedOutGiven == AppOptions::ZoomedOut::ByGraphics && m_zoomedOut->currentIndex() == m_zoomedOutShown)
        v.zoomedOut = AppOptions::ZoomedOut::ByGraphics;
    else
        v.zoomedOut = m_zoomedOut->currentIndex() == 1 ? AppOptions::ZoomedOut::Fast : AppOptions::ZoomedOut::Smooth;
    v.undoSteps = m_undoSteps->value();
    v.undoPlace = AppOptions::UndoPlace(m_undoPlace->currentIndex());
    v.undoDiskGB = m_undoDiskGB->value();
    v.brushOutline = m_brushOutline->isChecked();
    v.strokeTiming = m_strokeTiming->isChecked();
    v.customMemory = m_memory->currentIndex() == 1;
    v.customMemoryGB = v.customMemory ? m_memoryGB->value() : m_memoryGBGiven;
    v.keepBrushesInMemory = m_keepBrushesInMemory->isChecked();
    v.frameFolder = QDir::fromNativeSeparators(m_frameFolder->text().trimmed());  // left empty: the default, once clamped
    v.fitOnResetPosition = m_fitOnReset->isChecked();
    v.swapWheelZoom = m_swapWheel->isChecked();
    v.wheelZoomAtCentre = m_wheelAtCentre->isChecked();
    v.checkForUpdatesAtStart = m_checkForUpdates->isChecked();
    v.automaticUiSize = m_uiSize->currentData() == QVariant(kAutomaticUiSizeItem);
    v.uiSize = m_uiSizeCustom->value();
    v.recordNewCanvases = m_recordNewCanvases->isChecked();
    v.quickShapes = m_quickShapes->isChecked();
    v.quickShapeHoldMs = int(std::lround(m_quickShapeHold->value() * 1000.0));
    v.altPicksColour = m_keys->picks();
    v.ctrlMovesLayers = m_keys->moves();
    v.held = m_keys->heldKeys();
    v.saveRecoveryCopies = m_saveRecoveryCopies->isChecked();
    v.recoveryMinutes = m_recoveryMinutes->value();
    v.recoveryCopiesKept = m_recoveryCopiesKept->value();
    v.recoveryFolder = QDir::fromNativeSeparators(m_recoveryFolder->text().trimmed());  // left empty: the default, once clamped
    return v;
}

}
