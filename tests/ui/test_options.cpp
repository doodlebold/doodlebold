#include "RealWheel.h"
#include "ScreenshotSupport.h"

#include "core/document/Document.h"
#include "core/animation/FrameStore.h"
#include "core/document/UndoDisk.h"
#include "core/options/AppOptions.h"
#include "core/paint/StrokeMemory.h"
#include "core/tools/ToolBox.h"
#include "core/tools/ToolBoxStore.h"
#include "core/util/CpuCores.h"
#include "core/util/ProjectLinks.h"
#include "ui/CanvasView.h"
#include "ui/DocumentTabs.h"
#include "ui/MainWindow.h"
#include "ui/GlassPopups.h"
#include "ui/OptionsDialog.h"
#include "ui/Toast.h"
#include "ui/UiSize.h"
#include "ui/panels/LayerPanel.h"

#include <QAction>
#include <QCheckBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QComboBox>
#include <QGuiApplication>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QRadioButton>
#include "core/util/AppIdentity.h"
#include <QSettings>
#include <QSpinBox>
#include <QStackedWidget>
#include <QHeaderView>
#include <QStandardPaths>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTimer>
#include <QWheelEvent>

#include <algorithm>

#include <gtest/gtest.h>

#include <memory>

using namespace doodlebold;

namespace {

// Options > Plugins' columns, as the page lays them out.
constexpr int kEnabledColumn = 0;
constexpr int kNameColumn = 1;
constexpr int kDescColumn = 2;
constexpr int kTypeColumn = 3;
constexpr int kLinkColumn = 4;

template <typename T> T* find(QObject* parent, const char* name) {
    T* w = parent->findChild<T*>(QString::fromLatin1(name));
    EXPECT_NE(w, nullptr) << name;
    return w;
}

AppOptions::Values everythingChanged() {
    AppOptions::Values v;
    v.minimumPressure = 17;
    v.fullPressure = 64;
    v.frostedMenus = false;
    v.zoomedOut = AppOptions::ZoomedOut::Fast;
    v.undoSteps = 250;
    v.brushOutline = false;
    v.strokeTiming = true;
    v.fitOnResetPosition = true;
    v.swapWheelZoom = true;
    v.wheelZoomAtCentre = true;
    v.recordNewCanvases = false;
    v.quickShapes = false;
    v.quickShapeHoldMs = 1700;
    v.altPicksColour = false;
    v.ctrlMovesLayers = false;
    v.checkForUpdatesAtStart = false;
    v.automaticUiSize = false;
    v.uiSize = 80;
    v.tabletInput = AppOptions::TabletInput::Wintab;
    return v;
}

class OptionsTest : public testing::Test {
protected:
    void SetUp() override {
        QStandardPaths::setTestModeEnabled(true);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir.path());
        test::applyTheme();
        QFile::remove(ToolBoxStore::defaultPath());
        window = std::make_unique<MainWindow>();
        window->newDocument();  // before show(): the offscreen platform cannot paint a canvas added to a visible window
        window->show();
        QCoreApplication::processEvents();
    }
    void TearDown() override {
        links::setOpener({});
        QFile::remove(ToolBoxStore::defaultPath());
        stroke_memory::setPolicy({});
    }

    OptionsDialog* openOptions() {
        window->command(QStringLiteral("other.options"))->trigger();
        return window->findChild<OptionsDialog*>();
    }
    CanvasView* canvas() const { return window->tabs()->currentCanvas(); }

    QTemporaryDir settingsDir;
    std::unique_ptr<MainWindow> window;
};

}

TEST_F(OptionsTest, DialogHasPagesAndButtonsForWhatDoodleboldHonours) {
    OptionsDialog dlg(AppOptions::Values{});
    EXPECT_EQ(dlg.windowTitle(), QStringLiteral("Options"));
    auto* pages = find<QListWidget>(&dlg, "optionsPages");
    ASSERT_TRUE(pages);
    QStringList names;
    for (int i = 0; i < pages->count(); ++i)
        names << pages->item(i)->text();
    EXPECT_EQ(names, (QStringList{"Drawing", "Keys", "Pen Tablet", "Performance", "Recovery", "Timelapse", "View"})) << "alphabetical";
    dlg.addResourcesPage(nullptr);
    EXPECT_EQ(pages->item(5)->text(), QStringLiteral("Resources")) << "in its alphabetical place";
    EXPECT_EQ(pages->count(), 8);
    EXPECT_EQ(pages->currentRow(), 0);

    auto* buttons = dlg.findChild<QDialogButtonBox*>();
    ASSERT_TRUE(buttons);
    EXPECT_TRUE(buttons->button(QDialogButtonBox::Ok));
    EXPECT_TRUE(buttons->button(QDialogButtonBox::Cancel));

    for (const QRadioButton* r : dlg.findChildren<QRadioButton*>())
        EXPECT_FALSE(r->text().contains(QLatin1String("API"))) << r->text().toStdString();
    EXPECT_EQ(find<QSpinBox>(&dlg, "minimumPressureSpin")->value(), 0);
}

// Round 5 (2026-12-15): scrolling Options changed a setting that passed under the pointer. The wheel turned over the Performance
// page's settings scrolls the page and leaves them as they were.
TEST_F(OptionsTest, TheWheelOverASettingScrollsThePageAndLeavesTheSetting) {
    if (!test::kCanTurnTheWheel)
        GTEST_SKIP() << "Qt before 6.8 has no way in for a wheel from the window system";
    OptionsDialog* dlg = openOptions();
    ASSERT_TRUE(dlg);
    dlg->resize(dlg->minimumSize());  // the page taller than its room, so it scrolls
    auto* pages = find<QListWidget>(dlg, "optionsPages");
    pages->setCurrentItem(pages->findItems(QStringLiteral("Performance"), Qt::MatchExactly).constFirst());
    QCoreApplication::processEvents();
    auto* scroll = qobject_cast<QScrollArea*>(dlg->findChild<QStackedWidget*>()->currentWidget());
    ASSERT_TRUE(scroll);
    for (QWidget* setting : std::initializer_list<QWidget*>{find<QSpinBox>(dlg, "undoStepsSpin"), find<QComboBox>(dlg, "memoryCombo")}) {
        scroll->verticalScrollBar()->setValue(setting->mapTo(scroll->widget(), QPoint()).y() - setting->height());
        QCoreApplication::processEvents();
        const AppOptions::Values before = dlg->values();
        const int was = scroll->verticalScrollBar()->value();
        test::turnWheel(setting);
        EXPECT_EQ(dlg->values(), before) << setting->objectName().toStdString();
        EXPECT_GT(scroll->verticalScrollBar()->value(), was) << setting->objectName().toStdString();
        EXPECT_FALSE(setting->hasFocus()) << setting->objectName().toStdString();
    }
    dlg->reject();
}

// It had opened at its smallest, about 830 by 400, and couldn't be resized.
TEST_F(OptionsTest, TheDialogOpensRoomyAndResizes) {
    OptionsDialog dlg(AppOptions::Values{});
    dlg.show();
    EXPECT_GE(dlg.width(), test::px(900));
    EXPECT_GE(dlg.height(), test::px(600));
    EXPECT_NE(dlg.minimumSize(), dlg.maximumSize());
    dlg.resize(test::px(1100), test::px(760));
    EXPECT_EQ(dlg.size(), QSize(test::px(1100), test::px(760)));
}

TEST_F(OptionsTest, RecordNewCanvasesIsOffByDefaultAndLivesInTheTimelapsePage) {
    OptionsDialog dlg(AppOptions::Values{});
    auto* box = find<QCheckBox>(&dlg, "recordNewCanvasesCheck");
    ASSERT_TRUE(box);
    EXPECT_EQ(box->text(), QStringLiteral("Record new canvases"));
    EXPECT_FALSE(box->isChecked());
    EXPECT_FALSE(dlg.values().recordNewCanvases);
    box->setChecked(true);
    EXPECT_TRUE(dlg.values().recordNewCanvases);
}

TEST_F(OptionsTest, CheckForUpdatesAtStartIsOnByDefaultAndLivesInTheViewPage) {
    OptionsDialog dlg(AppOptions::Values{});
    auto* box = find<QCheckBox>(&dlg, "checkForUpdatesCheck");
    ASSERT_TRUE(box);
    EXPECT_EQ(box->text(), QStringLiteral("Check for updates at start"));
    EXPECT_TRUE(box->isChecked());
    auto* pages = find<QListWidget>(&dlg, "optionsPages");
    ASSERT_TRUE(pages);
    pages->setCurrentItem(pages->findItems(QStringLiteral("View"), Qt::MatchExactly).value(0));
    auto* stack = dlg.findChild<QStackedWidget*>();
    ASSERT_TRUE(stack);
    EXPECT_TRUE(stack->currentWidget()->isAncestorOf(box));
    box->setChecked(false);
    EXPECT_FALSE(dlg.values().checkForUpdatesAtStart);
}

// Feedback: on a laptop's small screen the window ran off the bottom, the brush settings with it; then "allow sizes down to 25 %
// and up to 300 %, plus Custom". Automatic, first, picks the size from the screen at each start until a size is chosen.
TEST_F(OptionsTest, TheUiSizeIsOnTheViewPageAndKeptForTheNextStart) {
    OptionsDialog* dlg = openOptions();
    ASSERT_TRUE(dlg);
    auto* combo = find<QComboBox>(dlg, "uiSizeCombo");
    auto* spin = find<QSpinBox>(dlg, "uiSizeSpin");
    ASSERT_TRUE(combo && spin);
    const int automatic = ui_size::automatic(QGuiApplication::primaryScreen());
    QStringList shown;
    for (int i = 0; i < combo->count(); ++i)
        shown << combo->itemText(i);
    EXPECT_EQ(shown, (QStringList{QStringLiteral("Automatic (%1%)").arg(automatic), "50%", "75%", "90%", "100%", "125%", "150%", "200%",
                                  "300%", "Custom"}));
    EXPECT_EQ(combo->currentIndex(), 0) << "Automatic until a size is chosen";
    EXPECT_TRUE(dlg->values().automaticUiSize);
    EXPECT_TRUE(spin->isHidden()) << "shown only with Custom";
    EXPECT_EQ(spin->value(), automatic);
    EXPECT_EQ(spin->minimum(), 50) << "no smaller than the smallest listed size";
    EXPECT_EQ(spin->maximum(), 300);
    auto* pages = find<QListWidget>(dlg, "optionsPages");
    pages->setCurrentItem(pages->findItems(QStringLiteral("View"), Qt::MatchExactly).value(0));
    EXPECT_TRUE(dlg->findChild<QStackedWidget*>()->currentWidget()->isAncestorOf(combo));
    QStringList texts;
    for (const QLabel* l : dlg->findChildren<QLabel*>())
        texts << l->text();
    EXPECT_TRUE(texts.join(QLatin1Char('\n')).contains(QLatin1String("Takes effect after Doodlebold restarts.")));

    combo->setCurrentIndex(combo->findText(QStringLiteral("75%")));
    EXPECT_EQ(spin->value(), 75);
    EXPECT_EQ(dlg->values().uiSize, 75);
    EXPECT_TRUE(spin->isHidden());
    combo->setCurrentIndex(combo->findText(QStringLiteral("Custom")));
    EXPECT_FALSE(spin->isHidden());
    EXPECT_EQ(spin->value(), 75) << "Custom starts from the size picked before";
    spin->setValue(10);
    EXPECT_EQ(spin->value(), 50) << "nothing below the smallest listed size";
    spin->setValue(63);
    EXPECT_EQ(dlg->values().uiSize, 63);
    dlg->accept();
    QCoreApplication::processEvents();
    EXPECT_EQ(window->options()->values().uiSize, 63);
    EXPECT_FALSE(window->options()->values().automaticUiSize);
    EXPECT_EQ(AppOptions::savedFixedUiSize(), 63) << "where the next start reads it";

    dlg = openOptions();
    ASSERT_TRUE(dlg);
    EXPECT_EQ(find<QComboBox>(dlg, "uiSizeCombo")->currentText(), QStringLiteral("Custom")) << "a size not listed is Custom";
    EXPECT_FALSE(find<QSpinBox>(dlg, "uiSizeSpin")->isHidden());
    EXPECT_EQ(find<QSpinBox>(dlg, "uiSizeSpin")->value(), 63);
    find<QComboBox>(dlg, "uiSizeCombo")->setCurrentIndex(0);
    dlg->accept();
    QCoreApplication::processEvents();
    EXPECT_EQ(AppOptions::savedFixedUiSize(), std::nullopt) << "back to Automatic: the next start picks the size again";
}

// The new size waits for the next start, so OK says so; OK with the size as it was, or back to the size this run is drawn at, says
// nothing.
TEST_F(OptionsTest, OkSaysARestartIsNeededOnlyWhenTheUiSizeChanged) {
    const auto notices = [this] { return window->findChildren<QMessageBox*>(QStringLiteral("uiSizeRestartNotice")).size(); };
    OptionsDialog* dlg = openOptions();
    ASSERT_TRUE(dlg);
    find<QCheckBox>(dlg, "swapWheelCheck")->setChecked(true);
    dlg->accept();
    QCoreApplication::processEvents();
    EXPECT_EQ(notices(), 0) << "the size didn't change";

    dlg = openOptions();
    ASSERT_TRUE(dlg);
    auto* combo = find<QComboBox>(dlg, "uiSizeCombo");
    combo->setCurrentIndex(combo->findText(QStringLiteral("150%")));
    combo->setCurrentIndex(combo->findText(QStringLiteral("100%")));
    dlg->accept();
    QCoreApplication::processEvents();
    EXPECT_EQ(notices(), 0) << "changed and changed back";

    // 200 % is neither the saved size nor one the tests run at.
    dlg = openOptions();
    ASSERT_TRUE(dlg);
    combo = find<QComboBox>(dlg, "uiSizeCombo");
    combo->setCurrentIndex(combo->findText(QStringLiteral("200%")));
    dlg->accept();
    QCoreApplication::processEvents();
    ASSERT_EQ(notices(), 1);
    auto* box = window->findChild<QMessageBox*>(QStringLiteral("uiSizeRestartNotice"));
    EXPECT_EQ(box->text(), QStringLiteral("Restart Doodlebold for the new UI size to take effect."));
    EXPECT_TRUE(box->isVisible());
    box->accept();
    QCoreApplication::processEvents();

    dlg = openOptions();
    ASSERT_TRUE(dlg);
    combo = find<QComboBox>(dlg, "uiSizeCombo");
    combo->setCurrentIndex(combo->findText(QStringLiteral("%1%").arg(Theme::uiSize())));
    dlg->accept();
    QCoreApplication::processEvents();
    EXPECT_EQ(notices(), 0) << "back to the size this run is drawn at: nothing waits for a restart";
}

TEST_F(OptionsTest, TheTimelapsePageHoldsOnlyRecordNewCanvases) {
    OptionsDialog dlg(AppOptions::Values{});
    auto* pages = find<QListWidget>(&dlg, "optionsPages");
    ASSERT_TRUE(pages);
    const QList<QListWidgetItem*> timelapse = pages->findItems(QStringLiteral("Timelapse"), Qt::MatchExactly);
    ASSERT_EQ(timelapse.size(), 1);
    EXPECT_EQ(pages->row(timelapse[0]), pages->count() - 2) << "before View";
    pages->setCurrentItem(timelapse[0]);
    auto* stack = dlg.findChild<QStackedWidget*>();
    ASSERT_TRUE(stack);
    QWidget* page = stack->currentWidget();
    ASSERT_TRUE(page);
    const QList<QCheckBox*> boxes = page->findChildren<QCheckBox*>();
    ASSERT_EQ(boxes.size(), 1);
    EXPECT_EQ(boxes[0]->objectName(), QStringLiteral("recordNewCanvasesCheck"));
    EXPECT_TRUE(page->findChildren<QSpinBox*>().isEmpty());
    EXPECT_TRUE(page->findChildren<QComboBox*>().isEmpty());
    QStringList texts;
    for (const QLabel* l : page->findChildren<QLabel*>())
        texts << l->text();
    const QString all = texts.join(QLatin1Char('\n'));
    EXPECT_TRUE(all.contains(QStringLiteral("Every new canvas, and every picture opened without a recording")));
    EXPECT_FALSE(all.contains(QStringLiteral("Export Timelapse starts with")));
    EXPECT_FALSE(all.contains(QStringLiteral("Frame rate")));
    for (const char* name : {"timelapseLengthCombo", "timelapseSecondsSpin", "timelapseFpsSpin", "timelapseHoldSpin"})
        EXPECT_EQ(dlg.findChild<QWidget*>(QString::fromLatin1(name)), nullptr) << name;
    dlg.resize(test::px(960), test::px(640));
    EXPECT_TRUE(test::saveScreenshot(dlg.grab(), QStringLiteral("options_timelapse")));
}

// Each plugin found at start has a switch, which keeps the user's say at once, by the file's contents, for the next start.
TEST_F(OptionsTest, ThePluginsPageSwitchesEachPluginFoundForTheNextStart) {
    const io::FoundPlugin allowed{QStringLiteral("/plugins/libone.so"), QStringLiteral("aa11"), io::PluginChoice::Allowed};
    const io::FoundPlugin unasked{QStringLiteral("/plugins/libtwo.so"), QStringLiteral("bb22"), io::PluginChoice::Unasked};
    OptionsDialog dlg(AppOptions::Values{});
    dlg.addPluginsPage({allowed, unasked});
    auto* pages = find<QListWidget>(&dlg, "optionsPages");
    ASSERT_TRUE(pages);
    EXPECT_EQ(pages->item(4)->text(), QStringLiteral("Plugins")) << "in its alphabetical place, after Performance";
    auto* table = find<QTableWidget>(&dlg, "pluginTable");
    ASSERT_TRUE(table);
    ASSERT_EQ(table->rowCount(), 2);
    EXPECT_EQ(table->item(0, kNameColumn)->text(), QStringLiteral("libone.so"));
    EXPECT_EQ(table->item(0, kEnabledColumn)->checkState(), Qt::Checked);
    EXPECT_EQ(table->item(1, kEnabledColumn)->checkState(), Qt::Unchecked);
    table->item(0, kEnabledColumn)->setCheckState(Qt::Unchecked);
    table->item(1, kEnabledColumn)->setCheckState(Qt::Checked);
    EXPECT_EQ(io::savedPluginChoice(QStringLiteral("aa11")), io::PluginChoice::Refused);
    EXPECT_EQ(io::savedPluginChoice(QStringLiteral("bb22")), io::PluginChoice::Allowed);
}

// A plugin that has loaded stays in the running program, so turning one off tells the user to restart; turning one on asks nothing.
TEST_F(OptionsTest, TurningAPluginOffSaysItTakesEffectAfterARestart) {
    const io::FoundPlugin allowed{QStringLiteral("/plugins/libone.so"), QStringLiteral("mm33"), io::PluginChoice::Allowed};
    const io::FoundPlugin refused{QStringLiteral("/plugins/libtwo.so"), QStringLiteral("nn44"), io::PluginChoice::Refused};
    OptionsDialog dlg(AppOptions::Values{});
    dlg.addPluginsPage({allowed, refused});
    auto* table = find<QTableWidget>(&dlg, "pluginTable");
    ASSERT_TRUE(table);
    EXPECT_EQ(dlg.findChild<QMessageBox*>(QStringLiteral("pluginRestartNotice")), nullptr) << "nothing said before a change";

    table->item(1, kEnabledColumn)->setCheckState(Qt::Checked);
    EXPECT_EQ(dlg.findChild<QMessageBox*>(QStringLiteral("pluginRestartNotice")), nullptr) << "turning one on asks nothing";

    table->item(0, kEnabledColumn)->setCheckState(Qt::Unchecked);
    auto* notice = dlg.findChild<QMessageBox*>(QStringLiteral("pluginRestartNotice"));
    ASSERT_TRUE(notice);
    EXPECT_TRUE(notice->isVisible());
    EXPECT_TRUE(notice->text().contains(QStringLiteral("Restart Doodlebold")));
    EXPECT_EQ(io::savedPluginChoice(allowed.hash), io::PluginChoice::Refused) << "kept at once, whatever the notice";
    EXPECT_TRUE(test::saveScreenshot(notice->grab(), QStringLiteral("options_plugin_restart")));
    notice->accept();
    for (const QString& hash : {allowed.hash, refused.hash})
        io::savePluginChoice(hash, QString(), io::PluginChoice::Unasked);
}

// One table, a plugin a row, with what it said of itself the last time it loaded; one never loaded shows its file name. A plugin's
// texts are plain text, and only an https address is a link, written out in full.
TEST_F(OptionsTest, ThePluginsPageListsPluginsInATableInTheirOwnWords) {
    io::FoundPlugin described{QStringLiteral("/plugins/libone.so"), QStringLiteral("ee55"), io::PluginChoice::Refused};
    described.summary = io::PluginSummary{QStringLiteral("One & Only"),
                                          QStringLiteral("Reads <b>one</b> format."),
                                          QStringLiteral("https://example.com/one?a=1&b=2"),
                                          {QStringLiteral("One picture (.one)")}};
    io::FoundPlugin plain{QStringLiteral("/plugins/libtwo.so"), QStringLiteral("ff66"), io::PluginChoice::Allowed};
    plain.summary = io::PluginSummary{QStringLiteral("Two"), QString(), QStringLiteral("javascript:alert(1)"), {}};
    const io::FoundPlugin never{QStringLiteral("/plugins/libthree.so"), QStringLiteral("gg77"), io::PluginChoice::Unasked};
    io::FoundPlugin example{QStringLiteral("/plugins/libfarbfeld.so"), QStringLiteral("jj00"), io::PluginChoice::Allowed};
    example.summary = io::PluginSummary{
        QStringLiteral("Farbfeld"),
        QStringLiteral("Opens and saves farbfeld pictures: one flattened image at 16 bits a channel. The example plugin."),
        QStringLiteral("https://github.com/doodlebold/doodlebold/tree/main/plugins/examples/farbfeld"),
        {QStringLiteral("Farbfeld image (.ff)")}};  // the example's own words, so the picture shows texts of a real length
    OptionsDialog dlg(AppOptions::Values{});
    dlg.addPluginsPage({described, plain, never, example});

    auto* table = find<QTableWidget>(&dlg, "pluginTable");
    ASSERT_TRUE(table);
    QStringList headers;
    for (int column = 0; column < table->columnCount(); ++column)
        headers << table->horizontalHeaderItem(column)->text();
    EXPECT_EQ(headers, QStringList({"Enabled", "Name", "Desc", "Type", "Link"}));
    ASSERT_EQ(table->rowCount(), 4) << "one row a plugin";
    EXPECT_EQ(table->item(0, kNameColumn)->text(), QStringLiteral("One & Only"));
    EXPECT_EQ(table->item(0, kEnabledColumn)->checkState(), Qt::Unchecked) << "off, and still described";
    EXPECT_EQ(table->item(0, kDescColumn)->text(), QStringLiteral("Reads <b>one</b> format.")) << "an item's text is plain text";
    EXPECT_EQ(table->item(0, kTypeColumn)->text(), QStringLiteral("File format"));
    EXPECT_TRUE(table->item(0, kTypeColumn)->toolTip().contains(QStringLiteral("One picture (.one)")));
    EXPECT_EQ(table->item(1, kTypeColumn)->text(), QStringLiteral("None")) << "every format it has was skipped";
    EXPECT_EQ(table->item(2, kNameColumn)->text(), QStringLiteral("libthree.so")) << "never loaded: its file name";
    EXPECT_EQ(table->item(2, kDescColumn), nullptr);

    const QList<QLabel*> links = dlg.findChildren<QLabel*>(QStringLiteral("pluginSourceLink"));
    ASSERT_EQ(links.size(), 2) << "only the https addresses";
    EXPECT_EQ(table->cellWidget(0, kLinkColumn), links[0]);
    EXPECT_EQ(table->cellWidget(1, kLinkColumn), nullptr) << "javascript: leaves the cell blank";
    EXPECT_EQ(table->item(1, kLinkColumn), nullptr);
    EXPECT_TRUE(links[0]->text().contains(QStringLiteral(">https://example.com/one?a=1&amp;b=2</a>"))) << "written out in full";
    QList<QUrl> opened;
    links::setOpener([&](const QUrl& url) {
        opened << url;
        return true;
    });
    emit links[0]->linkActivated(QStringLiteral("https://elsewhere.example/"));
    ASSERT_EQ(opened.size(), 1);
    EXPECT_EQ(opened[0], QUrl(QStringLiteral("https://example.com/one?a=1&b=2"))) << "the plugin's address, whatever the label says";

    table->item(0, kEnabledColumn)->setCheckState(Qt::Checked);
    EXPECT_EQ(io::savedPluginChoice(QStringLiteral("ee55")), io::PluginChoice::Allowed);
    for (const char* hash : {"ee55", "ff66", "gg77", "jj00"})
        io::savePluginChoice(QString::fromLatin1(hash), QString(), io::PluginChoice::Unasked);
    dlg.resize(test::px(960), test::px(640));
    auto* pages = find<QListWidget>(&dlg, "optionsPages");
    ASSERT_TRUE(pages);
    pages->setCurrentRow(4);
    EXPECT_TRUE(test::saveScreenshot(dlg.grab(), QStringLiteral("options_plugins")));
}

// A plugin's Type says what it adds, a format, filters or both, with each one in the tip.
TEST_F(OptionsTest, ThePluginsTypeNamesItsFormatsAndFilters) {
    io::FoundPlugin both{QStringLiteral("/plugins/libboth.so"), QStringLiteral("kk11"), io::PluginChoice::Allowed};
    both.summary = io::PluginSummary{
        QStringLiteral("Both"), QString(), QString(), {QStringLiteral("One picture (.one)")}, {QStringLiteral("Sepia Tone")}};
    io::FoundPlugin filters{QStringLiteral("/plugins/libfilters.so"), QStringLiteral("ll22"), io::PluginChoice::Allowed};
    filters.summary =
        io::PluginSummary{QStringLiteral("Filters"), QString(), QString(), {}, {QStringLiteral("Blur"), QStringLiteral("Glow")}};
    OptionsDialog dlg(AppOptions::Values{});
    dlg.addPluginsPage({both, filters});
    auto* table = find<QTableWidget>(&dlg, "pluginTable");
    ASSERT_TRUE(table);
    EXPECT_EQ(table->item(0, kTypeColumn)->text(), QStringLiteral("File format, Filter"));
    EXPECT_TRUE(table->item(0, kTypeColumn)->toolTip().contains(QStringLiteral("Effects › Sepia Tone")));
    EXPECT_EQ(table->item(1, kTypeColumn)->text(), QStringLiteral("Filter"));
    EXPECT_TRUE(table->item(1, kTypeColumn)->toolTip().contains(QStringLiteral("Effects › Glow")));
}

// A plugin's texts can be as long as the helper takes (4 KiB): the name is cut, and nothing widens the page. An address with a
// user name before the host can't pass for another site, nor a host in other letters.
TEST_F(OptionsTest, ThePluginsPageKeepsAPluginsLongOrTrickyTextsInBounds) {
    io::FoundPlugin plugin{QStringLiteral("/plugins/liblong.so"), QStringLiteral("hh88"), io::PluginChoice::Allowed};
    plugin.summary = io::PluginSummary{
        QString(4096, QLatin1Char('N')), QString(4096, QLatin1Char('d')), QStringLiteral("https://github.com@evil.example/"), {}};
    io::FoundPlugin lines{QStringLiteral("/plugins/liblines.so"), QStringLiteral("kk11"), io::PluginChoice::Allowed};
    lines.summary = io::PluginSummary{QStringLiteral("Two\nlines"), QStringLiteral("One\nTwo"), QString(), {}};
    io::FoundPlugin lookalike{QStringLiteral("/plugins/libother.so"), QStringLiteral("ii99"), io::PluginChoice::Allowed};
    lookalike.summary = io::PluginSummary{QStringLiteral("Other"), QString(), QStringLiteral("https://gіthub.com/x"), {}};
    OptionsDialog dlg(AppOptions::Values{});
    dlg.addPluginsPage({plugin, lookalike, lines});
    auto* table = find<QTableWidget>(&dlg, "pluginTable");
    ASSERT_TRUE(table);
    EXPECT_EQ(table->item(0, kNameColumn)->text().size(), 32);
    EXPECT_TRUE(table->item(0, kNameColumn)->toolTip().contains(QString(4096, QLatin1Char('N')))) << "the whole name in the tip";
    EXPECT_TRUE(table->item(0, kDescColumn)->toolTip().contains(QString(4096, QLatin1Char('d')))) << "the whole description too";
    dlg.resize(test::px(960), test::px(640));
    auto* pages = find<QListWidget>(&dlg, "optionsPages");
    ASSERT_TRUE(pages);
    pages->setCurrentRow(4);
    QScrollArea* scroll = nullptr;
    for (QScrollArea* area : dlg.findChildren<QScrollArea*>(QStringLiteral("optionsPageScroll")))
        if (area->isVisibleTo(&dlg))
            scroll = area;
    ASSERT_TRUE(scroll);
    EXPECT_LE(scroll->widget()->minimumSizeHint().width(), test::px(960));
    dlg.grab();  // lays the table out at the dialog's size
    QHeaderView* header = table->horizontalHeader();
    EXPECT_LE(header->length(), table->viewport()->width()) << "the long texts are cut in their cells, with no scrolling sideways";
    for (int column : {kDescColumn, kLinkColumn})
        EXPECT_GT(header->sectionSize(column), header->minimumSectionSize()) << "still stretching past their least, column " << column;
    EXPECT_EQ(table->item(2, kNameColumn)->text(), QStringLiteral("Two lines")) << "one line to a row";
    EXPECT_EQ(table->item(2, kDescColumn)->text(), QStringLiteral("One Two"));
    EXPECT_EQ(table->cellWidget(0, kLinkColumn), nullptr) << "a user name before the host: not a link";
    auto* link = qobject_cast<QLabel*>(table->cellWidget(1, kLinkColumn));
    ASSERT_TRUE(link);
    EXPECT_TRUE(link->text().contains(QStringLiteral(">https://xn--"))) << "the host in plain letters: " << qPrintable(link->text());
    EXPECT_FALSE(link->text().contains(QStringLiteral("gіthub")));
    for (const char* hash : {"hh88", "ii99", "kk11"})
        io::savePluginChoice(QString::fromLatin1(hash), QString(), io::PluginChoice::Unasked);
}

// The button opens the user's own plugin folder, made first when a new user has none yet, without a real file manager here.
TEST_F(OptionsTest, ThePluginsPageOpensTheUsersPluginFolderMakingItWhenMissing) {
    const QString folder = io::pluginFolders().constFirst();
    QDir().rmdir(folder);
    ASSERT_FALSE(QDir(folder).exists());
    QList<QUrl> opened;
    bool existedWhenOpened = false;
    links::setOpener([&](const QUrl& url) {
        opened << url;
        existedWhenOpened = QDir(folder).exists();
        return true;
    });
    OptionsDialog dlg(AppOptions::Values{});
    dlg.addPluginsPage({});
    auto* button = find<QPushButton>(&dlg, "openPluginFolderButton");
    ASSERT_TRUE(button);
    EXPECT_EQ(button->text(), QStringLiteral("Open Plugins Folder"));
    EXPECT_EQ(button->toolTip(), QDir::toNativeSeparators(folder));
    EXPECT_FALSE(QDir(folder).exists()) << "only a click makes it";
    button->click();
    EXPECT_TRUE(existedWhenOpened);
    ASSERT_EQ(opened.size(), 1);
    EXPECT_EQ(opened[0], QUrl::fromLocalFile(folder));
    QDir().rmdir(folder);
}

// Starting without plugins is how one that keeps Doodlebold from starting is turned off, so Options still lists them, and nothing
// that start asks or does could load one.
TEST_F(OptionsTest, AStartWithoutPluginsListsThemAndAsksAboutNone) {
    const io::FoundPlugin allowed{QStringLiteral("/plugins/libone.so"), QStringLiteral("cc33"), io::PluginChoice::Allowed};
    const io::FoundPlugin unasked{QStringLiteral("/plugins/libtwo.so"), QStringLiteral("dd44"), io::PluginChoice::Unasked};
    io::PluginLoadReport plugins;
    plugins.found = {allowed, unasked};
    window->setPlugins(std::move(plugins), true);
    bool asked = false;
    QTimer::singleShot(0, [&asked] {
        if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
            asked = true;
            box->reject();
        }
    });
    window->showStartDialogs({});
    QCoreApplication::processEvents();
    EXPECT_FALSE(asked);
    EXPECT_EQ(io::savedPluginChoice(unasked.hash), io::PluginChoice::Unasked);
    OptionsDialog* dlg = openOptions();
    ASSERT_TRUE(dlg);
    auto* table = find<QTableWidget>(dlg, "pluginTable");
    ASSERT_TRUE(table);
    ASSERT_EQ(table->rowCount(), 2);
    EXPECT_EQ(table->item(0, kEnabledColumn)->checkState(), Qt::Checked);
    EXPECT_EQ(table->item(1, kEnabledColumn)->checkState(), Qt::Unchecked);
}

TEST_F(OptionsTest, OnlyRecordNewCanvasesIsSavedOfTheTimelapseOptions) {
    AppOptions::Values v;
    v.recordNewCanvases = true;
    AppOptions options;
    options.setValues(v);
    QSettings saved = AppOptions::settings();
    for (const char* key : {"options/timelapseLength", "options/timelapseSeconds", "options/timelapseFps", "options/timelapseHoldSeconds"})
        EXPECT_FALSE(saved.contains(QString::fromLatin1(key))) << key;
    EXPECT_TRUE(saved.contains(QStringLiteral("options/recordNewCanvases")));
    EXPECT_TRUE(AppOptions().values().recordNewCanvases) << "Record new canvases is kept";
}

TEST_F(OptionsTest, DialogTextsOfTheKeptOptionsAreTheExpectedOnes) {
    OptionsDialog dlg(AppOptions::Values{});
    QStringList texts;
    for (const QLabel* l : dlg.findChildren<QLabel*>())
        texts << l->text();
    for (const QCheckBox* c : dlg.findChildren<QCheckBox*>())
        texts << c->text();
    for (const QRadioButton* r : dlg.findChildren<QRadioButton*>())
        texts << r->text();
    const QString all = texts.join(QLatin1Char('\n'));
    for (const char* text :
         {"Pen Pressure", "Ignore pressure below:", "Reverse the mouse wheel's zoom direction",
          "Mouse wheel always zooms at the center of the view", "Fit the canvas to the window when resetting the view", "Frosted menus",
          "Display when zoomed out:", "Undo history:", "Brush outline under the pen", "Show stroke timing"})
        EXPECT_TRUE(all.contains(QString::fromLatin1(text))) << text;
    for (const char* typo : {"Methoc", "Doudge", "cloclwise", "potision"})
        EXPECT_FALSE(all.contains(QString::fromLatin1(typo))) << typo;
}

TEST_F(OptionsTest, ValuesFollowTheControls) {
    OptionsDialog dlg(everythingChanged());
    const AppOptions::Values v = dlg.values();
    EXPECT_EQ(v, AppOptions::clamped(everythingChanged()));
    EXPECT_EQ(v.minimumPressure, 17);
    EXPECT_EQ(v.fullPressure, 64);
    EXPECT_FALSE(v.frostedMenus);
    EXPECT_EQ(v.zoomedOut, AppOptions::ZoomedOut::Fast);
    EXPECT_EQ(v.undoSteps, 250);
    EXPECT_FALSE(v.brushOutline);
    EXPECT_TRUE(v.strokeTiming);
    EXPECT_TRUE(v.fitOnResetPosition);
    EXPECT_TRUE(v.swapWheelZoom);
    EXPECT_TRUE(v.wheelZoomAtCentre);
    EXPECT_FALSE(v.recordNewCanvases);
    EXPECT_FALSE(v.quickShapes);
    EXPECT_EQ(v.quickShapeHoldMs, 1700);
    EXPECT_FALSE(v.altPicksColour);
    EXPECT_FALSE(v.ctrlMovesLayers);
    EXPECT_FALSE(v.checkForUpdatesAtStart);
    EXPECT_FALSE(v.automaticUiSize);
    EXPECT_EQ(v.uiSize, 80);

    find<QComboBox>(&dlg, "zoomedOutCombo")->setCurrentIndex(0);
    EXPECT_EQ(dlg.values().zoomedOut, AppOptions::ZoomedOut::Smooth);
    find<QSpinBox>(&dlg, "undoStepsSpin")->setValue(5);
    EXPECT_EQ(dlg.values().undoSteps, AppOptions::kLeastUndoSteps);

    find<QSpinBox>(&dlg, "minimumPressureSpin")->setValue(100);
    EXPECT_EQ(dlg.values().minimumPressure, 100);
    EXPECT_EQ(find<QSpinBox>(&dlg, "minimumPressureSpin")->maximum(), 100);
}

TEST_F(OptionsTest, OkAppliesAndSavesAndCancelDoesNot) {
    OptionsDialog* dlg = openOptions();
    ASSERT_TRUE(dlg);
    find<QSpinBox>(dlg, "minimumPressureSpin")->setValue(40);
    dlg->reject();
    QCoreApplication::processEvents();
    EXPECT_EQ(window->options()->values().minimumPressure, 0);
    EXPECT_EQ(window->tools()->options().minimumPressure, 0.0);

    dlg = openOptions();
    ASSERT_TRUE(dlg);
    EXPECT_EQ(find<QSpinBox>(dlg, "minimumPressureSpin")->value(), 0);
    find<QSpinBox>(dlg, "minimumPressureSpin")->setValue(40);
    find<QCheckBox>(dlg, "swapWheelCheck")->setChecked(true);
    dlg->accept();
    QCoreApplication::processEvents();
    EXPECT_EQ(window->options()->values().minimumPressure, 40);
    EXPECT_TRUE(window->options()->values().swapWheelZoom);
    EXPECT_DOUBLE_EQ(window->tools()->options().minimumPressure, 0.40);

    const AppOptions reread;
    EXPECT_EQ(reread.values().minimumPressure, 40);
    EXPECT_TRUE(reread.values().swapWheelZoom);
    window.reset();
    window = std::make_unique<MainWindow>();
    EXPECT_EQ(window->options()->values().minimumPressure, 40);
    EXPECT_DOUBLE_EQ(window->tools()->options().minimumPressure, 0.40);
}

TEST_F(OptionsTest, OptionsAreKeptInQSettingsAndClamped) {
    AppOptions options;
    EXPECT_EQ(options.values(), AppOptions::clamped(AppOptions::Values{}));
    EXPECT_EQ(options.values().minimumPressure, 0);
    EXPECT_TRUE(options.values().frostedMenus);
    EXPECT_EQ(options.values().zoomedOut, AppOptions::ZoomedOut::ByGraphics) << "until the user picks";
    EXPECT_EQ(options.values().undoSteps, 25);
    EXPECT_TRUE(options.values().brushOutline);
    EXPECT_FALSE(options.values().strokeTiming);
    EXPECT_FALSE(options.values().fitOnResetPosition);
    EXPECT_FALSE(options.values().swapWheelZoom);
    EXPECT_FALSE(options.values().wheelZoomAtCentre);
    EXPECT_FALSE(options.values().recordNewCanvases) << "timelapse recording is off unless the user turns it on";
    EXPECT_TRUE(options.values().checkForUpdatesAtStart);

    int emitted = 0;
    QObject::connect(&options, &AppOptions::changed, [&] { ++emitted; });
    AppOptions::Values v = everythingChanged();
    v.minimumPressure = 250;
    v.undoSteps = 99999;
    options.setValues(v);
    EXPECT_EQ(emitted, 1);
    EXPECT_EQ(options.values().minimumPressure, 100);
    EXPECT_EQ(options.values().undoSteps, AppOptions::kMostUndoSteps);
    options.setValues(options.values());
    EXPECT_EQ(emitted, 1);

    const AppOptions reread;
    EXPECT_EQ(reread.values(), options.values());
    EXPECT_TRUE(app_identity::settings().contains(QStringLiteral("options/minimumPressure")));
}

// The owner's request: where undo steps keep their pixels, Automatic unless chosen, and a limit to the disk space their files
// take, shown only where steps go to disk.
TEST_F(OptionsTest, UndoStepsAreKeptAutomaticallyWithADiskLimitShownOnlyWhereTheyGoToDisk) {
    EXPECT_EQ(AppOptions::Values{}.undoPlace, AppOptions::UndoPlace::Automatic);
    EXPECT_EQ(AppOptions::Values{}.undoDiskGB, AppOptions::kDefaultUndoDiskGB);
    OptionsDialog* dlg = openOptions();
    ASSERT_TRUE(dlg);
    auto* pages = find<QListWidget>(dlg, "optionsPages");
    pages->setCurrentItem(pages->findItems(QStringLiteral("Performance"), Qt::MatchExactly).value(0));
    auto* place = find<QComboBox>(dlg, "undoPlaceCombo");
    auto* limit = find<QSpinBox>(dlg, "undoDiskLimitSpin");
    ASSERT_EQ(place->count(), 3);
    EXPECT_EQ(place->itemText(0), QStringLiteral("Automatic"));
    EXPECT_EQ(place->itemText(1), QStringLiteral("Memory only"));
    EXPECT_EQ(place->itemText(2), QStringLiteral("Disk only"));
    EXPECT_EQ(place->currentIndex(), 0);
    EXPECT_EQ(limit->value(), AppOptions::kDefaultUndoDiskGB);
    EXPECT_EQ(limit->minimum(), AppOptions::kLeastUndoDiskGB);
    EXPECT_EQ(limit->maximum(), AppOptions::kMostUndoDiskGB);
    EXPECT_TRUE(limit->isVisibleTo(dlg) && limit->isEnabled());
    place->setCurrentIndex(1);
    EXPECT_FALSE(limit->isVisibleTo(dlg));
    EXPECT_FALSE(limit->isEnabled());
    place->setCurrentIndex(2);
    EXPECT_TRUE(limit->isVisibleTo(dlg) && limit->isEnabled());
    limit->setValue(50);
    EXPECT_EQ(dlg->values().undoPlace, AppOptions::UndoPlace::DiskOnly);
    EXPECT_EQ(dlg->values().undoDiskGB, 50);
    dlg->accept();
    QCoreApplication::processEvents();
    EXPECT_EQ(Document::undoPlace(), AppOptions::UndoPlace::DiskOnly) << "every canvas, from its next step";
    ASSERT_TRUE(window->undoDisk());
    EXPECT_EQ(Document::undoDisk().get(), window->undoDisk());
    EXPECT_TRUE(window->undoDisk()->isOpen());
    EXPECT_TRUE(window->undoDisk()->runFolder().startsWith(AppOptions::undoFolder()));

    const AppOptions reread;
    EXPECT_EQ(reread.values().undoPlace, AppOptions::UndoPlace::DiskOnly);
    EXPECT_EQ(reread.values().undoDiskGB, 50);
    AppOptions::Values v = reread.values();
    v.undoPlace = AppOptions::UndoPlace::RamOnly;
    v.undoDiskGB = 99999;
    window->options()->setValues(v);
    EXPECT_EQ(window->options()->values().undoDiskGB, AppOptions::kMostUndoDiskGB);
    EXPECT_EQ(Document::undoPlace(), AppOptions::UndoPlace::RamOnly);
    v.undoDiskGB = 0;
    window->options()->setValues(v);
    EXPECT_EQ(AppOptions().values().undoDiskGB, AppOptions::kLeastUndoDiskGB);
    EXPECT_EQ(AppOptions().values().undoPlace, AppOptions::UndoPlace::RamOnly);
    dlg = openOptions();
    ASSERT_TRUE(dlg);
    EXPECT_EQ(find<QComboBox>(dlg, "undoPlaceCombo")->currentIndex(), 1);
    EXPECT_FALSE(find<QSpinBox>(dlg, "undoDiskLimitSpin")->isVisibleTo(dlg)) << "Memory only writes nothing";
    dlg->reject();
    window->options()->setValues(AppOptions::Values{});
}

// The owner's request: the disk limit's help goes with the disk row, hidden where nothing goes to disk, also in a dialog opened
// with Memory only already chosen.
TEST_F(OptionsTest, UndoDiskHelpShowsOnlyWhereStepsGoToDisk) {
    OptionsDialog* dlg = openOptions();
    ASSERT_TRUE(dlg);
    auto* pages = find<QListWidget>(dlg, "optionsPages");
    pages->setCurrentItem(pages->findItems(QStringLiteral("Performance"), Qt::MatchExactly).value(0));
    auto* place = find<QComboBox>(dlg, "undoPlaceCombo");
    auto* diskHelp = find<QLabel>(dlg, "undoDiskLimitHelp");
    EXPECT_TRUE(diskHelp->isVisibleTo(dlg)) << "Automatic";
    dlg->grab();  // lays the page out at the dialog's size
    QWidget* undoCard = place->parentWidget();
    for (QWidget* w = undoCard; w; w = w->parentWidget())
        if (auto* scroll = qobject_cast<QScrollArea*>(w)) {
            scroll->ensureWidgetVisible(undoCard);
            break;
        }
    QCoreApplication::processEvents();
    EXPECT_TRUE(test::saveScreenshot(dlg->grab(), QStringLiteral("options_performance_undo")));
    place->setCurrentIndex(int(AppOptions::UndoPlace::RamOnly));
    EXPECT_FALSE(diskHelp->isVisibleTo(dlg)) << "Memory only";
    place->setCurrentIndex(int(AppOptions::UndoPlace::DiskOnly));
    EXPECT_TRUE(diskHelp->isVisibleTo(dlg)) << "Disk only";
    dlg->reject();
    QCoreApplication::processEvents();  // the closed dialog goes, so the next one found is the new one

    AppOptions::Values v = window->options()->values();
    v.undoPlace = AppOptions::UndoPlace::RamOnly;
    window->options()->setValues(v);
    dlg = openOptions();
    ASSERT_TRUE(dlg);
    EXPECT_FALSE(find<QLabel>(dlg, "undoDiskLimitHelp")->isVisibleTo(dlg)) << "opened with Memory only";
    dlg->reject();
    window->options()->setValues(AppOptions::Values{});
}

// A run that crashed leaves its undo folder: the next start deletes it, beside offering the recovery copies, and leaves alone a
// run still going (another copy of Doodlebold) and the recovery copies' own folder.
TEST_F(OptionsTest, AStartDeletesTheUndoFilesACrashedRunLeft) {
    const QString crashed = AppOptions::undoFolder() + QStringLiteral("/run-1-2-3");
    ASSERT_TRUE(QDir().mkpath(crashed));
    QFile(crashed + QStringLiteral("/step-1.undo")).open(QIODevice::WriteOnly);
    const QString ownRun = window->undoDisk()->runFolder();
    window->showStartDialogs(QString());
    QCoreApplication::processEvents();
    EXPECT_FALSE(QDir(crashed).exists());
    EXPECT_TRUE(QDir(ownRun).exists());
}

// The start deletes the undo runs a crash left, so the recovery copies are never kept in the undo folder.
TEST_F(OptionsTest, TheUndoFolderAsRecoveryFolderGivesTheDefaultBack) {
    OptionsDialog* dlg = openOptions();
    ASSERT_TRUE(dlg);
    find<QLineEdit>(dlg, "recoveryFolderEdit")->setText(QDir::toNativeSeparators(AppOptions::undoFolder()));
    dlg->accept();
    QCoreApplication::processEvents();
    EXPECT_EQ(window->options()->values().recoveryFolder, AppOptions::defaultRecoveryFolder());
    EXPECT_EQ(AppOptions().values().recoveryFolder, AppOptions::defaultRecoveryFolder());
}

TEST_F(OptionsTest, MinimumPressureReachesTheBrushOptions) {
    AppOptions::Values v = window->options()->values();
    v.minimumPressure = 30;
    window->options()->setValues(v);
    EXPECT_DOUBLE_EQ(window->tools()->options().minimumPressure, 0.30);
    v.minimumPressure = 0;
    window->options()->setValues(v);
    EXPECT_DOUBLE_EQ(window->tools()->options().minimumPressure, 0.0);
}

TEST_F(OptionsTest, WheelZoomFollowsTheViewOptions) {
    CanvasView* c = canvas();
    c->setZoom(1.0, c->viewCentre());
    const QPointF away = c->viewCentre() + QPointF(200, 120);
    const auto wheel = [&](int delta) {
        QWheelEvent e(away, c->mapToGlobal(away), QPoint(), QPoint(0, delta), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(c, &e);
    };

    wheel(120);
    EXPECT_GT(c->zoom(), 1.0);
    EXPECT_NE(window->tabs()->currentDocument()->view().pan, QPointF());
    c->setZoom(1.0, c->viewCentre());
    c->resetPosition(false);

    AppOptions::Values v = window->options()->values();
    v.swapWheelZoom = true;
    window->options()->setValues(v);
    wheel(120);
    EXPECT_LT(c->zoom(), 1.0);

    c->resetPosition(false);
    v.swapWheelZoom = false;
    v.wheelZoomAtCentre = true;
    window->options()->setValues(v);
    wheel(120);
    EXPECT_GT(c->zoom(), 1.0);
    EXPECT_LT(std::abs(window->tabs()->currentDocument()->view().pan.x()), 1e-6);
    EXPECT_LT(std::abs(window->tabs()->currentDocument()->view().pan.y()), 1e-6);

    window->newDocument();
    CanvasView* second = canvas();
    ASSERT_NE(second, c);
    second->setZoom(1.0, second->viewCentre());
    QWheelEvent e(away, second->mapToGlobal(away), QPoint(), QPoint(0, 120), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QCoreApplication::sendEvent(second, &e);
    EXPECT_LT(std::abs(window->tabs()->currentDocument()->view().pan.x()), 1e-6);
}

TEST_F(OptionsTest, ResetPositionOfViewFitsTheWindowOnlyWhenAsked) {
    CanvasView* c = canvas();
    c->setZoom(3.0, c->viewCentre());
    window->command(QStringLiteral("view.resetPosition"))->trigger();
    EXPECT_DOUBLE_EQ(c->zoom(), 1.0);

    AppOptions::Values v = window->options()->values();
    v.fitOnResetPosition = true;
    window->options()->setValues(v);
    c->setZoom(3.0, c->viewCentre());
    c->setRotation(45.0);
    window->command(QStringLiteral("view.resetPosition"))->trigger();
    EXPECT_LT(c->zoom(), 1.0);
    EXPECT_DOUBLE_EQ(c->rotation(), 0.0);
}

TEST_F(OptionsTest, TheEightSpecialBlendModesAreAlwaysInTheModeComboOnce) {
    auto* combo = window->findChild<QComboBox*>(QStringLiteral("blendModeCombo"));
    ASSERT_TRUE(combo);
    EXPECT_GE(combo->findData(static_cast<int>(BlendMode::Deepen)), 0);
    for (const BlendMode mode : {BlendMode::LinearBurn, BlendMode::LinearDodge, BlendMode::LinearLight, BlendMode::ColorBurn,
                                 BlendMode::ColorDodge, BlendMode::VividLight, BlendMode::HardMixShape, BlendMode::DifferenceShape}) {
        int listed = 0;
        for (int i = 0; i < combo->count(); ++i)
            listed += combo->itemData(i).toInt() == static_cast<int>(mode) ? 1 : 0;
        EXPECT_EQ(listed, 1) << int(mode);
    }
}

TEST_F(OptionsTest, TheOptionsDialogHasNoSettingForTheSpecialBlendModes) {
    OptionsDialog dlg(AppOptions::Values{}, window.get());
    EXPECT_EQ(dlg.findChild<QCheckBox*>(QStringLiteral("specialBlendModesCheck")), nullptr);
}

// The words: "Lets remove the cores option, and add your settings instead". Parallel work uses every core.
TEST_F(OptionsTest, TheCoresOptionIsGoneWithItsSavedValue) {
    {
        QSettings s = AppOptions::settings();
        s.setValue(QStringLiteral("options/limitCpuCores"), true);
        s.setValue(QStringLiteral("options/cpuCores"), 1);
    }
    const AppOptions options;
    const QSettings saved = AppOptions::settings();
    EXPECT_FALSE(saved.contains(QStringLiteral("options/limitCpuCores")));
    EXPECT_FALSE(saved.contains(QStringLiteral("options/cpuCores")));
    EXPECT_EQ(cpu_cores::used(), cpu_cores::available());
    OptionsDialog dlg(AppOptions::Values{});
    for (const char* name : {"allCoresRadio", "fewerCoresRadio", "coresSpin"})
        EXPECT_EQ(dlg.findChild<QWidget*>(QString::fromLatin1(name)), nullptr) << name;
    for (const QLabel* l : dlg.findChildren<QLabel*>())
        EXPECT_FALSE(l->text().contains(QLatin1String("cores"), Qt::CaseInsensitive)) << l->text().toStdString();
}

TEST_F(OptionsTest, ThePerformancePageHoldsTheNewSettingsAndTheyReachTheCanvasAtOnce) {
    OptionsDialog* dlg = openOptions();
    ASSERT_TRUE(dlg);
    auto* pages = find<QListWidget>(dlg, "optionsPages");
    pages->setCurrentItem(pages->findItems(QStringLiteral("Performance"), Qt::MatchExactly).value(0));
    EXPECT_EQ(pages->currentItem()->text(), QStringLiteral("Performance"));
    QWidget* page = dlg->findChild<QStackedWidget*>()->currentWidget();
    for (const char* name : {"frostedMenusCheck", "zoomedOutCombo", "undoStepsSpin", "brushOutlineCheck", "strokeTimingCheck"})
        EXPECT_NE(page->findChild<QWidget*>(QString::fromLatin1(name)), nullptr) << name;
    EXPECT_EQ(find<QComboBox>(dlg, "zoomedOutCombo")->itemText(0), QStringLiteral("Smooth"));
    EXPECT_EQ(find<QComboBox>(dlg, "zoomedOutCombo")->itemText(1), QStringLiteral("Fast"));
    // The sections top to bottom: Display, then Memory, then Undo, Animation Frames and Stroke Timing.
    QStringList titles;
    for (QLabel* title : page->findChildren<QLabel*>())
        if (title->property("role").toString() == QLatin1String("sectionTitle"))
            titles << title->text();
    std::ranges::sort(titles, [page](const QString& a, const QString& b) {
        const auto top = [page](const QString& t) {
            for (QLabel* l : page->findChildren<QLabel*>())
                if (l->text() == t)
                    return l->mapTo(page, QPoint(0, 0)).y();
            return 0;
        };
        return top(a) < top(b);
    });
    EXPECT_EQ(titles, (QStringList{"Display", "Memory", "Undo", "Animation Frames", "Stroke Timing"}));
    dlg->resize(960, 640);
    EXPECT_TRUE(test::saveScreenshot(dlg->grab(), QStringLiteral("options_performance")));

    ASSERT_TRUE(canvas());
    const bool graphicsChoseFast = CanvasView::startsFast(CanvasView::softwareGraphics().value_or(false), canvas()->document()->size());
    EXPECT_EQ(canvas()->fastZoomedOut(), graphicsChoseFast) << "by the graphics";
    EXPECT_TRUE(canvas()->brushOutline());
    EXPECT_FALSE(canvas()->strokeTiming());
    find<QCheckBox>(dlg, "frostedMenusCheck")->setChecked(false);
    find<QComboBox>(dlg, "zoomedOutCombo")->setCurrentIndex(1);
    find<QSpinBox>(dlg, "undoStepsSpin")->setValue(30);
    find<QCheckBox>(dlg, "brushOutlineCheck")->setChecked(false);
    find<QCheckBox>(dlg, "strokeTimingCheck")->setChecked(true);
    dlg->accept();
    QCoreApplication::processEvents();
    EXPECT_TRUE(canvas()->fastZoomedOut());
    EXPECT_FALSE(canvas()->brushOutline());
    EXPECT_TRUE(canvas()->strokeTiming());
    EXPECT_FALSE(GlassPopups::frosted());
    EXPECT_EQ(Document::undoSteps(), 30);
    window->newDocument();
    EXPECT_EQ(window->tabs()->currentCanvas()->document()->undoStack()->undoLimit(), 30) << "a new canvas keeps 30 steps";

    const AppOptions reread;
    EXPECT_FALSE(reread.values().frostedMenus);
    // Where the graphics chose Fast already, it is left to them (ZoomedOutIsLeftToTheGraphicsUntilTheUserPicks).
    EXPECT_EQ(reread.values().zoomedOut, graphicsChoseFast ? AppOptions::ZoomedOut::ByGraphics : AppOptions::ZoomedOut::Fast);
    EXPECT_EQ(reread.values().undoSteps, 30);
    EXPECT_FALSE(reread.values().brushOutline);
    EXPECT_TRUE(reread.values().strokeTiming);
    window->options()->setValues(AppOptions::Values{});
    EXPECT_TRUE(GlassPopups::frosted());
    EXPECT_EQ(Document::undoSteps(), Document::kUndoLimit);
}

// The decision: with software graphics only, a large canvas starts Fast zoomed out and a smaller one Smooth; a
// graphics card always starts Smooth; a pick of the user's stays.
TEST_F(OptionsTest, ZoomedOutIsLeftToTheGraphicsUntilTheUserPicks) {
    for (const char* renderer : {"llvmpipe (LLVM 22.1.8, 256 bits)", "softpipe", "zink Vulkan 1.3(llvmpipe (LLVM 17.0.6, 256 bits))",
                                 "Google SwiftShader", "Apple Software Renderer", "Microsoft Basic Render Driver", "GDI Generic"})
        EXPECT_TRUE(CanvasView::isSoftwareRenderer(QString::fromLatin1(renderer))) << renderer;
    for (const char* renderer : {"NVIDIA GeForce RTX 4070/PCIe/SSE2", "AMD Radeon RX 7600 (radeonsi, navi33, LLVM 17.0.6, DRM 3.57)",
                                 "Mesa Intel(R) UHD Graphics 620 (KBL GT2)", "Apple M2"})
        EXPECT_FALSE(CanvasView::isSoftwareRenderer(QString::fromLatin1(renderer))) << renderer;

    // By the canvas's pixels, so a long thin canvas counts as its area does.
    const qint64 from = CanvasView::kSoftwareFastFromPixels;
    EXPECT_FALSE(CanvasView::startsFast(true, QSize(3000, 3000)));
    EXPECT_TRUE(CanvasView::startsFast(true, QSize(16384, 16384)));
    EXPECT_TRUE(CanvasView::startsFast(true, QSize(int(from / 1000), 1000)));
    EXPECT_FALSE(CanvasView::startsFast(true, QSize(int(from / 1000) - 1, 1000)));
    EXPECT_FALSE(CanvasView::startsFast(false, QSize(16384, 16384))) << "a graphics card";

    ASSERT_TRUE(canvas());
    if (!CanvasView::softwareGraphics())
        GTEST_SKIP() << "no OpenGL on this platform";
    const bool chose = CanvasView::startsFast(*CanvasView::softwareGraphics(), canvas()->document()->size());
    EXPECT_EQ(window->options()->values().zoomedOut, AppOptions::ZoomedOut::ByGraphics);
    EXPECT_EQ(canvas()->fastZoomedOut(), chose);

    // Shown as what the graphics chose for this canvas, and left to them unless changed.
    OptionsDialog* dlg = openOptions();
    ASSERT_TRUE(dlg);
    EXPECT_EQ(find<QComboBox>(dlg, "zoomedOutCombo")->currentIndex(), chose ? 1 : 0);
    find<QSpinBox>(dlg, "undoStepsSpin")->setValue(40);
    dlg->accept();
    QCoreApplication::processEvents();
    EXPECT_EQ(window->options()->values().zoomedOut, AppOptions::ZoomedOut::ByGraphics);
    EXPECT_FALSE(AppOptions::settings().contains(QStringLiteral("options/fastZoomedOut"))) << "nothing saved for it";

    // Picking the other one keeps it, on any graphics.
    dlg = openOptions();
    ASSERT_TRUE(dlg);
    find<QComboBox>(dlg, "zoomedOutCombo")->setCurrentIndex(chose ? 0 : 1);
    dlg->accept();
    QCoreApplication::processEvents();
    const AppOptions::ZoomedOut picked = chose ? AppOptions::ZoomedOut::Smooth : AppOptions::ZoomedOut::Fast;
    EXPECT_EQ(window->options()->values().zoomedOut, picked);
    EXPECT_EQ(canvas()->fastZoomedOut(), !chose);
    EXPECT_EQ(AppOptions().values().zoomedOut, picked);
    // And picking the graphics' own choice afterwards is a pick too.
    dlg = openOptions();
    ASSERT_TRUE(dlg);
    find<QComboBox>(dlg, "zoomedOutCombo")->setCurrentIndex(chose ? 1 : 0);
    dlg->accept();
    QCoreApplication::processEvents();
    EXPECT_EQ(AppOptions().values().zoomedOut, chose ? AppOptions::ZoomedOut::Fast : AppOptions::ZoomedOut::Smooth);
    window->options()->setValues(AppOptions::Values{});
    EXPECT_EQ(AppOptions().values().zoomedOut, AppOptions::ZoomedOut::ByGraphics);
    EXPECT_EQ(canvas()->fastZoomedOut(), chose) << "back to the graphics' choice";
}

TEST_F(OptionsTest, QuickShapesAndHeldKeysAreOnByDefaultAndStayAsSet) {
    AppOptions options;
    EXPECT_TRUE(options.values().quickShapes);
    EXPECT_EQ(options.values().quickShapeHoldMs, 1000);
    EXPECT_TRUE(options.values().altPicksColour);
    EXPECT_TRUE(options.values().ctrlMovesLayers);

    AppOptions::Values v = options.values();
    v.quickShapes = false;
    v.quickShapeHoldMs = 100000;
    v.altPicksColour = false;
    options.setValues(v);
    AppOptions again;
    EXPECT_FALSE(again.values().quickShapes);
    EXPECT_EQ(again.values().quickShapeHoldMs, 3000) << "the longest hold";
    EXPECT_FALSE(again.values().altPicksColour);
    EXPECT_TRUE(again.values().ctrlMovesLayers);
}

TEST_F(OptionsTest, TheHoldTimeIsOffWithQuickShapesAndTheOptionsReachTheCanvas) {
    OptionsDialog dlg(AppOptions::Values{}, window.get());
    auto* quick = dlg.findChild<QCheckBox*>(QStringLiteral("quickShapesCheck"));
    auto* hold = dlg.findChild<QDoubleSpinBox*>(QStringLiteral("quickShapeHoldSpin"));
    ASSERT_TRUE(quick && hold);
    EXPECT_DOUBLE_EQ(hold->value(), 1.0);
    EXPECT_TRUE(hold->isEnabled());
    quick->setChecked(false);
    EXPECT_FALSE(hold->isEnabled());
    EXPECT_FALSE(dlg.values().quickShapes);

    AppOptions::Values v = window->options()->values();
    v.ctrlMovesLayers = false;
    window->options()->setValues(v);
    CanvasView* canvas = window->tabs()->currentCanvas();
    // Against the cursor shown just before, not a fixed shape, which was unsteady on the Linux runner.
    const Qt::CursorShape before = canvas->cursor().shape();
    QKeyEvent ctrl(QEvent::KeyPress, Qt::Key_Control, Qt::NoModifier);
    QCoreApplication::sendEvent(canvas, &ctrl);
    EXPECT_EQ(canvas->cursor().shape(), before) << "Ctrl is off";
    QKeyEvent up(QEvent::KeyRelease, Qt::Key_Control, Qt::ControlModifier);
    QCoreApplication::sendEvent(canvas, &up);
}

// The frames keep whole a quarter of the memory Doodlebold may use, Automatic's or the Memory setting's, not the computer's
// (decided 2026-12-15), and follow a change of it at once; their folder sits with the undo files' and is kept for the next
// start (decided 2026-12-13).
TEST_F(OptionsTest, TheAnimationFramesKeepAQuarterOfTheMemoryAndTheirFolderIsKept) {
    const auto framesShare = [] { return std::int64_t(double(stroke_memory::allowedBytes()) * AppOptions::kFrameMemoryShare); };
    const auto shownGB = [](double gb) { return QStringLiteral("(%1 GB)").arg(gb * AppOptions::kFrameMemoryShare, 0, 'f', 1); };
    EXPECT_EQ(stroke_memory::policy().customBytes, 0) << "Automatic";
    const std::int64_t automatic = window->frameStore()->budget();
    EXPECT_EQ(automatic, framesShare());
    EXPECT_LT(automatic, std::int64_t(double(stroke_memory::machineBytes()) * AppOptions::kFrameMemoryShare)) << "not the computer's";
    EXPECT_EQ(window->options()->values().frameFolder, AppOptions::defaultFrameFolder());
    EXPECT_EQ(AppOptions::defaultFrameFolder(), QFileInfo(AppOptions::undoFolder()).path() + QStringLiteral("/frames"));
    EXPECT_EQ(AppOptions::frameStoreRoot(window->options()->values()), AppOptions::defaultFrameFolder());
    QTemporaryDir chosen;
    OptionsDialog* dlg = openOptions();
    ASSERT_TRUE(dlg);
    auto* pages = find<QListWidget>(dlg, "optionsPages");
    pages->setCurrentItem(pages->findItems(QStringLiteral("Performance"), Qt::MatchExactly).value(0));
    dlg->resize(960, 640);
    QCoreApplication::processEvents();
    if (auto* scroll = qobject_cast<QScrollArea*>(dlg->findChild<QStackedWidget*>()->currentWidget()))
        scroll->ensureWidgetVisible(find<QLabel>(dlg, "frameMemoryHelp"));
    EXPECT_TRUE(test::saveScreenshot(dlg->grab(), QStringLiteral("options_animation_frames")));
    EXPECT_EQ(dlg->findChild<QComboBox*>(QStringLiteral("frameMemoryCombo")), nullptr) << "no setting of their own";
    EXPECT_EQ(dlg->findChild<QDoubleSpinBox*>(QStringLiteral("frameMemorySpin")), nullptr);
    auto* help = find<QLabel>(dlg, "frameMemoryHelp");
    EXPECT_TRUE(help->text().contains(shownGB(AppOptions::automaticMemoryGB()))) << help->text().toStdString();
    find<QComboBox>(dlg, "memoryCombo")->setCurrentIndex(1);
    find<QDoubleSpinBox>(dlg, "memorySpin")->setValue(2.0);
    EXPECT_TRUE(help->text().contains(shownGB(2.0))) << "follows the Memory setting above it";
    find<QLineEdit>(dlg, "frameFolderEdit")->setText(QDir::toNativeSeparators(chosen.path()));
    dlg->accept();
    QCoreApplication::processEvents();
    constexpr std::int64_t kTwoGB = std::int64_t(2) << 30;
    EXPECT_EQ(stroke_memory::policy().customBytes, kTwoGB);
    EXPECT_EQ(window->frameStore()->budget(), framesShare()) << "the custom amount's quarter, at once";
    EXPECT_LE(window->frameStore()->budget(), std::int64_t(double(kTwoGB) * AppOptions::kFrameMemoryShare));
    const AppOptions::Values saved = AppOptions().values();
    EXPECT_EQ(saved.frameFolder, chosen.path());
    EXPECT_EQ(AppOptions::frameStoreRoot(saved), chosen.path() + QStringLiteral("/doodlebold-frames"));

    AppOptions::Values v = window->options()->values();
    v.customMemory = false;
    window->options()->setValues(v);
    EXPECT_EQ(window->frameStore()->budget(), automatic) << "back to Automatic's quarter";
}

// Settings saved while the frames had a memory setting of their own still load, and that setting is ignored.
TEST_F(OptionsTest, AnOldMemoryForFramesSettingIsIgnored) {
    // GB: the least the old setting took, and not a quarter of any memory cap tests run under (tools/heavy's 8 GB gives 2).
    constexpr double kOldFrameMemoryGB = 1.0;
    {
        QSettings s = AppOptions::settings();
        s.setValue(QStringLiteral("options/customFrameMemory"), true);
        s.setValue(QStringLiteral("options/customFrameMemoryGB"), kOldFrameMemoryGB);
    }
    const auto second = std::make_unique<MainWindow>();
    EXPECT_EQ(second->frameStore()->budget(), std::int64_t(double(stroke_memory::allowedBytes()) * AppOptions::kFrameMemoryShare));
    EXPECT_NE(second->frameStore()->budget(), std::int64_t(kOldFrameMemoryGB * double(std::int64_t(1) << 30)));
    EXPECT_EQ(second->options()->values(), window->options()->values());
}

// The start deletes the frame store's runs a crash left, so the recovery copies are never kept in its folder.
TEST_F(OptionsTest, TheFrameFolderAsRecoveryFolderGivesTheDefaultBack) {
    AppOptions::Values v = window->options()->values();
    v.recoveryFolder = AppOptions::defaultFrameFolder();
    window->options()->setValues(v);
    EXPECT_EQ(window->options()->values().recoveryFolder, AppOptions::defaultRecoveryFolder());
}

// A frame folder that can't be made keeps the frames in memory, and says so at the start.
TEST_F(OptionsTest, AFrameFolderThatCantBeUsedIsToldAtTheStart) {
    QTemporaryDir home;
    const QString file = home.filePath(QStringLiteral("a-file"));
    QFile(file).open(QIODevice::WriteOnly);
    AppOptions::Values v = window->options()->values();
    v.frameFolder = file + QStringLiteral("/frames");  // inside a file: can't be made
    window->options()->setValues(v);
    const auto second = std::make_unique<MainWindow>();
    EXPECT_FALSE(second->frameStore()->isOpen());
    const QList<Toast*>& toasts = second->findChild<ToastStack*>()->toasts();
    EXPECT_TRUE(std::ranges::any_of(toasts, [](const Toast* t) { return t->text().contains(QStringLiteral("animation frames")); }));
}
