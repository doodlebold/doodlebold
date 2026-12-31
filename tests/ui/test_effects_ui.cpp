#include "core/document/Document.h"
#include "core/effects/EffectRender.h"
#include "core/effects/EffectSession.h"
#include "core/effects/PluginFilter.h"
#include "core/selection/SelectionOps.h"
#include "core/tools/ToolBoxStore.h"
#include "ui/DocumentTabs.h"
#include "ui/EffectController.h"
#include "ui/EffectDialog.h"
#include "ui/MainWindow.h"
#include "ui/ValueBar.h"
#include "ScreenshotSupport.h"

#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QFile>
#include <QFormLayout>
#include <QMenu>
#include <QMenuBar>
#include <QLabel>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QThread>

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <thread>
#include <functional>
#include <latch>
#include <map>
#include <memory>
#include <mutex>

using namespace doodlebold;

namespace {

class EffectsUiTest : public testing::Test {
protected:
    void SetUp() override {
        QStandardPaths::setTestModeEnabled(true);  // never touch the real tools.json
        test::applyTheme();
        QFile::remove(ToolBoxStore::defaultPath());
        window = std::make_unique<MainWindow>();
        window->newDocument();  // before show(): the offscreen platform cannot paint a canvas added to a visible window
        window->show();
        QCoreApplication::processEvents();
        ASSERT_TRUE(doc()->fillLayer(layer(), kColour));
    }
    void TearDown() override {
        window.reset();
        QFile::remove(ToolBoxStore::defaultPath());
    }

    Document* doc() const { return window->tabs()->currentDocument(); }
    LayerId layer() const { return doc()->currentLayerId(); }
    const TiledImage& pixels() const { return doc()->currentLayer()->pixels; }
    int steps() const { return doc()->undoStack()->count(); }
    EffectController* effects() const { return window->effects(); }
    EffectDialog* dialog() const { return effects()->dialog(); }

    void trigger(const char* id) const { trigger(QString::fromLatin1(id)); }
    void trigger(const QString& id) const {
        QAction* a = window->command(id);
        ASSERT_NE(a, nullptr) << qPrintable(id);
        ASSERT_TRUE(a->isEnabled()) << qPrintable(id);
        a->trigger();
        QCoreApplication::processEvents();
    }
    // Runs the event loop until `done` holds, as the window would between a person's clicks.
    static bool waitUntil(const std::function<bool()>& done, int ms = 20000) {
        QElapsedTimer t;
        t.start();
        while (!done()) {
            if (t.elapsed() > ms)
                return false;
            QCoreApplication::processEvents();
            QThread::msleep(2);
        }
        return true;
    }
    void pressOk() const { dialog()->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok)->click(); }
    void pressCancel() const { dialog()->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Cancel)->click(); }
    // The layer as the effect alone would leave it.
    QImage expected(const EffectSettings& s, const std::optional<SelectionMask>& selection = std::nullopt) const {
        EffectSource source;
        source.pixels = TiledImage(doc()->size());
        source.pixels.fill(kColour);
        source.canvas = doc()->size();
        source.selection = selection;
        return renderEffect(source, s).toImage();
    }

    static inline const QColor kColour{190, 70, 40};
    std::unique_ptr<MainWindow> window;
};

QStringList formLabels(const QDialog* d) {
    QStringList out;
    const auto* form = d->findChild<QFormLayout*>();
    for (int row = 0; row < form->rowCount(); ++row)
        if (QLayoutItem* item = form->itemAt(row, QFormLayout::LabelRole))
            if (const auto* label = qobject_cast<QLabel*>(item->widget()); label && !label->text().isEmpty())
                out << label->text();
    return out;
}

}

TEST_F(EffectsUiTest, EveryEntryWithDotsOpensItsDialog) {
    for (const EffectSpec& spec : allEffects()) {
        if (spec.sliders.empty())
            continue;
        trigger(spec.id);
        ASSERT_NE(dialog(), nullptr) << spec.id;
        EXPECT_TRUE(dialog()->isVisible());
        EXPECT_TRUE(dialog()->isModal()) << "the canvas can't change underneath it";
        EXPECT_EQ(dialog()->windowTitle(), QString::fromUtf8(spec.title));
        EXPECT_EQ(dialog()->sliderCount(), static_cast<int>(spec.sliders.size()));
        EXPECT_TRUE(dialog()->previewBox()->isChecked()) << "Preview starts on";
        EXPECT_EQ(dialog()->optionBox() != nullptr, spec.option != nullptr);
        pressCancel();
        QCoreApplication::processEvents();
        EXPECT_FALSE(effects()->isBusy()) << spec.id;
    }
}

TEST_F(EffectsUiTest, DialogsOfferTheSliders) {
    trigger("effects.hueSaturation");
    EXPECT_EQ(formLabels(dialog()), (QStringList{"Hue :", "Saturation :", "Lightness :"}));
    EXPECT_EQ(dialog()->optionBox()->text(), QStringLiteral("Colorize"));
    EXPECT_EQ(dialog()->slider(0)->text(), QStringLiteral("0°"));
    EXPECT_TRUE(test::saveScreenshot(dialog()->grab(), QStringLiteral("effects-hue-saturation")));
    pressCancel();
    trigger("effects.levels");
    EXPECT_EQ(formLabels(dialog()), (QStringList{"Input Black :", "Input White :", "Gamma :", "Output Black :", "Output White :"}));
    EXPECT_EQ(dialog()->slider(1)->value(), 255);
    EXPECT_EQ(dialog()->slider(2)->text(), QStringLiteral("1.00"));
    EXPECT_TRUE(test::saveScreenshot(dialog()->grab(), QStringLiteral("effects-levels")));
    pressCancel();
}

// The reference's dialog: Mode first, Linear to start; Angle only for Linear, the Center only for Radial, in canvas
// pixels from 0 to the canvas's width and height, starting at its centre. Each change shows on the layer.
TEST_F(EffectsUiTest, AberrationLinearAndRadial) {
    trigger("effects.chromaticAberration");
    EXPECT_EQ(formLabels(dialog()), (QStringList{"Mode :", "Amount :", "Angle :", "Center X :", "Center Y :"}));
    QComboBox* mode = dialog()->modeBox();
    ASSERT_NE(mode, nullptr);
    EXPECT_EQ(mode->currentText(), QStringLiteral("Linear"));
    EXPECT_EQ(mode->count(), 2);
    EXPECT_EQ(dialog()->slider(chromatic::kAmount)->text(), QStringLiteral("4 px"));
    EXPECT_EQ(dialog()->slider(chromatic::kAmount)->maximum(), 100);
    const QSize canvas = doc()->size();
    EXPECT_EQ(dialog()->slider(chromatic::kCenterX)->maximum(), canvas.width());
    EXPECT_EQ(dialog()->slider(chromatic::kCenterY)->maximum(), canvas.height());
    EXPECT_EQ(dialog()->slider(chromatic::kCenterX)->value(), std::round(canvas.width() / 2.0));
    EXPECT_EQ(dialog()->slider(chromatic::kCenterY)->value(), std::round(canvas.height() / 2.0));
    EXPECT_TRUE(dialog()->slider(chromatic::kAngle)->isEnabled());
    EXPECT_FALSE(dialog()->slider(chromatic::kCenterX)->isEnabled());
    EXPECT_FALSE(dialog()->slider(chromatic::kCenterY)->isEnabled());
    EXPECT_TRUE(test::saveScreenshot(dialog()->grab(), QStringLiteral("effects-chromatic-linear")));

    EffectSettings want = dialog()->settings();
    ASSERT_TRUE(waitUntil([&] { return pixels().toImage() == expected(want); })) << "Linear at 4 px shows at once";
    mode->setCurrentIndex(chromatic::kRadial);
    dialog()->setValue(chromatic::kAmount, 30);
    dialog()->setValue(chromatic::kCenterX, 10);
    EXPECT_FALSE(dialog()->slider(chromatic::kAngle)->isEnabled());
    EXPECT_TRUE(dialog()->slider(chromatic::kCenterX)->isEnabled());
    EXPECT_TRUE(dialog()->slider(chromatic::kCenterY)->isEnabled());
    want = dialog()->settings();
    EXPECT_EQ(want.mode, chromatic::kRadial);
    EXPECT_EQ(want.value(chromatic::kCenterX), 10);
    ASSERT_TRUE(waitUntil([&] { return pixels().toImage() == expected(want); })) << "Radial about the moved centre";
    EXPECT_TRUE(test::saveScreenshot(dialog()->grab(), QStringLiteral("effects-chromatic-radial")));
    pressOk();
    ASSERT_TRUE(waitUntil([&] { return !effects()->isBusy(); }));
    EXPECT_EQ(pixels().toImage(), expected(want));
}

TEST_F(EffectsUiTest, SlidersPreviewCancelReverts) {
    const QImage before = pixels().toImage();
    const int start = steps();
    trigger("effects.hueSaturation");
    dialog()->setValue(0, 120);
    EffectSettings s = EffectSettings::start(EffectKind::HueSaturation);
    s.values[0] = 120;
    const QImage turned = expected(s);
    ASSERT_TRUE(waitUntil([&] { return pixels().toImage() == turned; })) << "the canvas shows it while the dialog is open";
    dialog()->previewBox()->setChecked(false);
    EXPECT_EQ(pixels().toImage(), before) << "Preview off";
    dialog()->previewBox()->setChecked(true);
    ASSERT_TRUE(waitUntil([&] { return pixels().toImage() == turned; }));
    pressCancel();
    QCoreApplication::processEvents();
    EXPECT_EQ(pixels().toImage(), before);
    EXPECT_EQ(steps(), start);
    EXPECT_EQ(dialog(), nullptr);
}

TEST_F(EffectsUiTest, OkKeepsTheLastValuesAsOneUndoStep) {
    const QImage before = pixels().toImage();
    const int start = steps();
    trigger("effects.levels");
    for (const double v : {200.0, 30.0, 90.0})
        dialog()->setValue(0, v);
    pressOk();
    ASSERT_TRUE(waitUntil([&] { return !effects()->isBusy(); }));
    EffectSettings s = EffectSettings::start(EffectKind::Levels);
    s.values[0] = 90;
    EXPECT_EQ(pixels().toImage(), expected(s));
    EXPECT_EQ(steps(), start + 1);
    EXPECT_EQ(doc()->undoStack()->undoText(), QStringLiteral("Levels"));
    window->command(QStringLiteral("edit.undo"))->trigger();
    EXPECT_EQ(pixels().toImage(), before);
}

TEST_F(EffectsUiTest, OkWithPreviewOffStillApplies) {
    trigger("effects.posterize");
    dialog()->previewBox()->setChecked(false);
    dialog()->setValue(0, 2);
    const QImage before = pixels().toImage();
    QCoreApplication::processEvents();
    EXPECT_EQ(pixels().toImage(), before);
    pressOk();
    ASSERT_TRUE(waitUntil([&] { return !effects()->isBusy(); }));
    EffectSettings s = EffectSettings::start(EffectKind::Posterize);
    s.values[0] = 2;
    EXPECT_EQ(pixels().toImage(), expected(s));
}

namespace {

// A filter run in this process, as a plugin's helper would run it: `run` gets each rectangle's pixels and settings. Its plugin's file
// is named after the plugin unless `file` names it.
std::shared_ptr<const PluginFilter> localFilter(const QString& plugin, const QString& name, std::vector<FilterSetting> settings,
                                                PluginFilter::Run run, const QString& description = QString(), QString file = QString()) {
    if (file.isEmpty())
        file = plugin.toLower() + QStringLiteral(".so");
    return std::make_shared<PluginFilter>(plugin, file, name.toLower(), name, description, 0, std::move(settings), std::move(run));
}

// Each channel turned over, alpha kept: the rectangle's straight 16-bit RGBA from what it got.
int turnOver(const io::PluginHost::FilterCall& rect, std::vector<std::uint16_t>& out, QString&) {
    out.assign(rect.pixels, rect.pixels + std::size_t(rect.width) * std::size_t(rect.height) * 4);
    for (std::size_t i = 0; i < out.size(); i += 4)
        for (std::size_t c = 0; c < 3; ++c)
            out[i + c] = std::uint16_t(65535 - out[i + c]);
    return DOODLEBOLD_OK;
}

std::vector<FilterSetting> threeSettings() {
    FilterSetting slider{FilterSetting::Kind::Slider, QStringLiteral("Amount <b>"), 0, 100, 40, 0, QStringLiteral("%"), {}};
    FilterSetting check{FilterSetting::Kind::Check, QStringLiteral("Both & more"), 0, 1, 1, 0, {}, {}};
    FilterSetting choice{FilterSetting::Kind::Choice, QStringLiteral("Kind"), 0, 1, 1, 0, {}, {"One", "Two", "Three"}};
    return {slider, check, choice};
}

QMenu* effectsMenu(MainWindow* window) {
    for (QAction* top : window->menuBar()->actions())
        if (top->objectName() == QLatin1String("Effects"))
            return top->menu();
    return nullptr;
}

}

// Each plugin with filters has a submenu under its name at the end of Effects, after a separator, its entries following the canvas's
// state as the menu's own do; loading again doesn't add them twice.
TEST_F(EffectsUiTest, PluginFiltersGetASubmenu) {
    io::PluginLoadReport plugins;
    plugins.filters = {localFilter(QStringLiteral("Local & test"), QStringLiteral("Turn & over"), {}, turnOver),
                       localFilter(QStringLiteral("Local & test"), QStringLiteral("Tone"), threeSettings(), turnOver),
                       localFilter(QStringLiteral("Second"), QStringLiteral("Other"), {}, turnOver)};
    for (int load = 0; load < 2; ++load) {
        window->setPlugins(plugins, false);
        QMenu* effects = effectsMenu(window.get());
        ASSERT_TRUE(effects);
        const QList<QAction*> entries = effects->actions();
        const qsizetype separators = std::ranges::count_if(entries, [](const QAction* a) { return a->isSeparator(); });
        EXPECT_EQ(separators, 3) << "the menu's own two and the one over the filters, no more on loading again";
        ASSERT_GE(entries.size(), 3);
        EXPECT_TRUE(entries[entries.size() - 3]->isSeparator());
        QMenu* local = entries[entries.size() - 2]->menu();
        QMenu* second = entries.back()->menu();
        ASSERT_TRUE(local && second);
        EXPECT_EQ(local->title(), QStringLiteral("Local && test")) << "the plugin's &, not a key";
        EXPECT_EQ(second->title(), QStringLiteral("Second"));
        ASSERT_EQ(local->actions().size(), 2);
        EXPECT_EQ(local->actions()[0]->text(), QStringLiteral("Turn && over"));
        EXPECT_EQ(local->actions()[1]->text(), QStringLiteral("Tone…")) << "it opens a dialog";
        EXPECT_EQ(window->command(MainWindow::filterCommandId(*plugins.filters[0])), local->actions()[0]) << "a command of the window's";
        EXPECT_TRUE(local->actions()[0]->isEnabled());
    }
}

// Two plugins of one name, from two files, have a submenu each, named with the file in brackets; a plugin whose name no other has
// keeps its name alone.
TEST_F(EffectsUiTest, PluginsOfOneNameHaveASubmenuEach) {
    io::PluginLoadReport plugins;
    plugins.filters = {localFilter(QStringLiteral("Twin"), QStringLiteral("Blur"), {}, turnOver, {}, QStringLiteral("twin-a.so")),
                       localFilter(QStringLiteral("Twin"), QStringLiteral("Sharpen"), {}, turnOver, {}, QStringLiteral("twin-b.so")),
                       localFilter(QStringLiteral("Single"), QStringLiteral("Other"), {}, turnOver)};
    window->setPlugins(plugins, false);
    QMenu* effects = effectsMenu(window.get());
    ASSERT_TRUE(effects);
    const QList<QAction*> entries = effects->actions();
    ASSERT_GE(entries.size(), 4);
    QMenu* first = entries[entries.size() - 3]->menu();
    QMenu* second = entries[entries.size() - 2]->menu();
    QMenu* single = entries.back()->menu();
    ASSERT_TRUE(first && second && single);
    EXPECT_EQ(first->title(), QStringLiteral("Twin (twin-a.so)"));
    EXPECT_EQ(second->title(), QStringLiteral("Twin (twin-b.so)"));
    EXPECT_EQ(single->title(), QStringLiteral("Single"));
    ASSERT_EQ(first->actions().size(), 1);
    ASSERT_EQ(second->actions().size(), 1);
    EXPECT_EQ(first->actions()[0]->text(), QStringLiteral("Blur"));
    EXPECT_EQ(second->actions()[0]->text(), QStringLiteral("Sharpen"));
}

TEST_F(EffectsUiTest, PlainFilterAppliesAtOnce) {
    io::PluginLoadReport plugins;
    plugins.filters = {localFilter(QStringLiteral("Local"), QStringLiteral("Turn over"), {}, turnOver)};
    window->setPlugins(plugins, false);
    const int start = steps();
    trigger(MainWindow::filterCommandId(*plugins.filters[0]));
    ASSERT_TRUE(waitUntil([&] { return !effects()->isBusy(); }));
    EXPECT_EQ(dialog(), nullptr) << "no dialog";
    EXPECT_EQ(steps(), start + 1);
    const auto p = pixels().pixel(10, 10);
    EXPECT_EQ(QColor::fromRgba64(p[0], p[1], p[2], p[3]).toRgb(), QColor(255 - kColour.red(), 255 - kColour.green(), 255 - kColour.blue()));
    EXPECT_EQ(doc()->undoStack()->text(doc()->undoStack()->count() - 1), QStringLiteral("Turn over"));
}

// A filter's dialog: a slider, check box or choice for each setting, in its order, with its texts as plain text, and the values
// the filter gets are the ones chosen.
TEST_F(EffectsUiTest, FilterDialogShowsSettings) {
    std::vector<double> got;
    io::PluginLoadReport plugins;
    plugins.filters = {localFilter(
        QStringLiteral("Local"), QStringLiteral("Tone"), threeSettings(),
        [&got](const io::PluginHost::FilterCall& rect, std::vector<std::uint16_t>& out, QString& why) {
            got = rect.settings;
            return turnOver(rect, out, why);
        },
        QStringLiteral("Tones the <i>layer</i>."))};
    window->setPlugins(plugins, false);
    trigger(MainWindow::filterCommandId(*plugins.filters[0]));
    ASSERT_TRUE(dialog());
    EXPECT_EQ(dialog()->windowTitle(), QStringLiteral("Tone"));
    auto* description = dialog()->findChild<QLabel*>(QStringLiteral("effectDescription"));
    ASSERT_TRUE(description);
    EXPECT_EQ(description->text(), QStringLiteral("Tones the <i>layer</i>."));
    EXPECT_EQ(description->textFormat(), Qt::PlainText);
    EXPECT_TRUE(formLabels(dialog()).contains(QStringLiteral("Amount <b> :")));
    for (const QLabel* label : dialog()->findChildren<QLabel*>())
        if (label->text().startsWith(QStringLiteral("Amount")))
            EXPECT_EQ(label->textFormat(), Qt::PlainText);
    auto* slider = dialog()->findChild<ValueBar*>(QStringLiteral("effectSetting0"));
    auto* check = dialog()->findChild<QCheckBox*>(QStringLiteral("effectSetting1"));
    auto* choice = dialog()->findChild<QComboBox*>(QStringLiteral("effectSetting2"));
    ASSERT_TRUE(slider && check && choice);
    EXPECT_EQ(slider->value(), 40);
    EXPECT_EQ(check->text(), QStringLiteral("Both && more"));
    EXPECT_TRUE(check->isChecked());
    EXPECT_EQ(choice->count(), 3);
    EXPECT_EQ(choice->currentIndex(), 1);
    EXPECT_TRUE(test::saveScreenshot(dialog()->grab(), QStringLiteral("effect_plugin_filter")));

    slider->setValue(70);
    check->setChecked(false);
    choice->setCurrentIndex(2);
    const int start = steps();
    pressOk();
    ASSERT_TRUE(waitUntil([&] { return !effects()->isBusy(); }));
    EXPECT_EQ(steps(), start + 1);
    EXPECT_EQ(got, (std::vector<double>{70, 0, 2}));
}

// A filter that fails stops, says why, and leaves the layer and its undo steps as they were.
TEST_F(EffectsUiTest, FailedFilterSaysWhy) {
    io::PluginLoadReport plugins;
    plugins.filters = {localFilter(QStringLiteral("Local"), QStringLiteral("Broken"), {},
                                   [](const io::PluginHost::FilterCall&, std::vector<std::uint16_t>&, QString& why) {
                                       why = QStringLiteral("broken on purpose");
                                       return int(DOODLEBOLD_ERROR_CORRUPT);
                                   })};
    window->setPlugins(plugins, false);
    QStringList messages;
    QObject::connect(effects(), &EffectController::message, effects(), [&messages](const QString& text) { messages << text; });
    const QImage before = pixels().toImage();
    const int start = steps();
    trigger(MainWindow::filterCommandId(*plugins.filters[0]));
    ASSERT_TRUE(waitUntil([&] { return !effects()->isBusy(); }));
    EXPECT_EQ(steps(), start);
    EXPECT_EQ(pixels().toImage(), before);
    ASSERT_EQ(messages.size(), 1);
    EXPECT_TRUE(messages[0].contains(QStringLiteral("broken on purpose"))) << qPrintable(messages[0]);
}

namespace {

// A moment over a rectangle, as a plugin's helper would take.
void takeAMoment(double) {
    constexpr auto kCallTakes = std::chrono::milliseconds(1);
    std::this_thread::sleep_for(kCallTakes);
}

// The grey filter's slider when its dialog opens, in percent.
constexpr int kGreyOpening = 40;

// A filter whose one slider is the grey it paints, in percent. `beforeEachRect` runs before each rectangle, given that grey, so its
// job is still running when the slider moves on.
std::shared_ptr<const PluginFilter> greyFilter(std::function<void(double grey)> beforeEachRect = takeAMoment) {
    FilterSetting grey{FilterSetting::Kind::Slider, QStringLiteral("Grey"), 0, 100, kGreyOpening, 0, QStringLiteral("%"), {}};
    return localFilter(QStringLiteral("Local"), QStringLiteral("Grey"), {grey},
                       [beforeEachRect](const io::PluginHost::FilterCall& rect, std::vector<std::uint16_t>& out, QString&) {
                           beforeEachRect(rect.settings[0]);
                           out.assign(rect.pixels, rect.pixels + std::size_t(rect.width) * std::size_t(rect.height) * 4);
                           const auto level = std::uint16_t(std::lround(rect.settings[0] / 100 * 65535));
                           for (std::size_t i = 0; i < out.size(); i += 4)
                               out[i] = out[i + 1] = out[i + 2] = level;
                           return DOODLEBOLD_OK;
                       });
}

QColor colourAt(const TiledImage& pixels, int x, int y) {
    const auto p = pixels.pixel(x, y);
    return QColor::fromRgba64(p[0], p[1], p[2], p[3]).toRgb();
}

// Holds a filter's calls until the test opens it: once the first call has reached it, the job is running and has planned its
// tiles, however slow or busy the machine, without each call taking a set time. Counts the calls by the value they were for.
class Gate {
public:
    void pass(double value) {
        {
            const std::lock_guard lock(m_mutex);
            ++m_passed[value];
        }
        m_reached = true;
        m_open.wait();
    }
    bool reached() const { return m_reached; }
    void open() {
        std::call_once(m_opened, [this] { m_open.count_down(); });
    }
    int passed(double value) const {
        const std::lock_guard lock(m_mutex);
        const auto found = m_passed.find(value);
        return found == m_passed.end() ? 0 : found->second;
    }

private:
    mutable std::mutex m_mutex;
    std::map<double, int> m_passed;
    std::atomic<bool> m_reached{false};
    std::latch m_open{1};
    std::once_flag m_opened;
};

// Sets how long a job may run and still be shown whole for one test, so the filter's job counts as young however slow it is.
class WholeWithin {
public:
    explicit WholeWithin(std::chrono::milliseconds limit) { EffectSession::setWholeWithinForTesting(limit); }
    ~WholeWithin() { EffectSession::setWholeWithinForTesting(EffectSession::kWholeWithin); }
    WholeWithin(const WholeWithin&) = delete;
    WholeWithin& operator=(const WholeWithin&) = delete;
};

}

// The slider moves on while the filter's job runs: its newest value waits for that job, and OK still applies the newest.
TEST_F(EffectsUiTest, NewestValueWaitsForTheJob) {
    // A tenth of the fixture's canvas each way: 12 tiles a job instead of 768, so the filter's calls, made one at a time and
    // handed between threads, are few even on a busy machine.
    constexpr QSize kCanvas{200, 150};
    constexpr int kGreyPassedOver = 10;  // set while the opening value's job runs, then replaced before that job is done
    constexpr int kGreyNewest = 70;
    ASSERT_TRUE(doc()->resizeCanvas(kCanvas, Qt::AlignLeft | Qt::AlignTop));
    const WholeWithin young(std::chrono::hours(1));
    const auto gate = std::make_shared<Gate>();
    const auto openOnLeaving = qScopeGuard([gate] { gate->open(); });  // a failed check mustn't leave the job's thread held
    io::PluginLoadReport plugins;
    plugins.filters = {greyFilter([gate](double grey) { gate->pass(grey); })};
    window->setPlugins(plugins, false);
    const int start = steps();
    trigger(MainWindow::filterCommandId(*plugins.filters[0]));
    ASSERT_TRUE(dialog());
    ASSERT_TRUE(waitUntil([&] { return gate->reached(); })) << "the first value's job runs";
    auto* slider = dialog()->findChild<ValueBar*>(QStringLiteral("effectSetting0"));
    ASSERT_TRUE(slider);
    slider->setValue(kGreyPassedOver);
    slider->setValue(kGreyNewest);
    pressOk();
    gate->open();
    ASSERT_TRUE(waitUntil([&] { return !effects()->isBusy(); }));
    EXPECT_EQ(steps(), start + 1);
    EXPECT_GT(gate->passed(kGreyOpening), 0);
    EXPECT_EQ(gate->passed(kGreyOpening), gate->passed(kGreyNewest))
        << "the running job finished every rectangle before the newest value's job began";
    EXPECT_EQ(gate->passed(kGreyPassedOver), 0) << "passed over while it waited";
    const auto newest = std::uint16_t(std::lround(kGreyNewest / 100.0 * 65535));
    EXPECT_EQ(colourAt(pixels(), 10, 10), QColor::fromRgba64(newest, newest, newest).toRgb());
    EXPECT_EQ(colourAt(pixels(), doc()->size().width() - 1, doc()->size().height() - 1), colourAt(pixels(), 10, 10)) << "all of it";
}

// The same, and Cancel: the layer goes back, and the jobs still stopping leave it so.
TEST_F(EffectsUiTest, CancelRevertsWhileWaiting) {
    const WholeWithin young(std::chrono::hours(1));
    io::PluginLoadReport plugins;
    plugins.filters = {greyFilter()};
    window->setPlugins(plugins, false);
    const QImage before = pixels().toImage();
    const int start = steps();
    trigger(MainWindow::filterCommandId(*plugins.filters[0]));
    ASSERT_TRUE(dialog());
    auto* slider = dialog()->findChild<ValueBar*>(QStringLiteral("effectSetting0"));
    ASSERT_TRUE(slider);
    slider->setValue(10);
    slider->setValue(70);
    pressCancel();
    QCoreApplication::processEvents();
    EXPECT_EQ(pixels().toImage(), before);
    constexpr int kAfterCancelMs = 300;  // many of the filter's calls: a job still stopping would have shown a tile by now
    waitUntil([] { return false; }, kAfterCancelMs);
    EXPECT_EQ(pixels().toImage(), before);
    EXPECT_EQ(steps(), start);
}

TEST_F(EffectsUiTest, InvertAndDesaturateApplyAtOnce) {
    const int start = steps();
    trigger("effects.invert");
    ASSERT_TRUE(waitUntil([&] { return !effects()->isBusy(); }));
    EXPECT_EQ(dialog(), nullptr) << "no dialog";
    EXPECT_EQ(pixels().toImage(), expected(EffectSettings::start(EffectKind::Invert)));
    EXPECT_EQ(steps(), start + 1);
    trigger("effects.desaturate");
    ASSERT_TRUE(waitUntil([&] { return !effects()->isBusy(); }));
    EXPECT_EQ(steps(), start + 2);
    const auto p = pixels().pixel(10, 10);
    EXPECT_EQ(p[0], p[1]);
    EXPECT_EQ(p[1], p[2]);
}

TEST_F(EffectsUiTest, OnlyTheSelectionChanges) {
    ASSERT_TRUE(doc()->setSelection(selection::marquee(doc()->size(), QPoint(100, 100), QPoint(299, 199))));
    const auto outside = pixels().pixel(50, 50);
    trigger("effects.invert");
    ASSERT_TRUE(waitUntil([&] { return !effects()->isBusy(); }));
    EXPECT_EQ(pixels().pixel(50, 50), outside);
    EXPECT_NE(pixels().pixel(150, 150), outside);
    EXPECT_EQ(pixels().toImage(), expected(EffectSettings::start(EffectKind::Invert), doc()->selection()));
}

TEST_F(EffectsUiTest, ALockedLayerIsRefusedWithoutADialog) {
    LayerProps p = doc()->currentLayer()->props;
    p.locked = true;
    ASSERT_TRUE(doc()->setLayerProps(layer(), p));
    trigger("effects.gaussianBlur");
    EXPECT_EQ(dialog(), nullptr);
    EXPECT_FALSE(effects()->isBusy());
}

// With the mask as the target the effects that mean something for a grey run on it; the colour ones say why not.
TEST_F(EffectsUiTest, MaskTakesTheGreyEffects) {
    ASSERT_TRUE(doc()->addLayerMask(layer()));
    ASSERT_TRUE(doc()->maskTarget());
    const QStringList refused{QStringLiteral("Hue/Saturation/Lightness"), QStringLiteral("Color Balance"), QStringLiteral("Desaturate"),
                              QStringLiteral("Chromatic Aberration")};
    QString said;
    QObject::connect(effects(), &EffectController::message, window.get(), [&](const QString& text) { said = text; });
    for (const EffectSpec& spec : allEffects()) {
        said.clear();
        const int start = steps();
        trigger(spec.id);
        ASSERT_TRUE(waitUntil([&] { return dialog() || !effects()->isBusy(); })) << spec.title;
        if (refused.contains(QString::fromLatin1(spec.title))) {
            EXPECT_EQ(said, QStringLiteral("Effects change a layer's own pixels: click its thumbnail rather than its mask.")) << spec.title;
            EXPECT_FALSE(effects()->isBusy()) << spec.title;
            EXPECT_EQ(steps(), start) << spec.title;
            continue;
        }
        EXPECT_TRUE(said.isEmpty()) << spec.title;
        if (spec.sliders.empty()) {
            EXPECT_EQ(steps(), start + 1) << spec.title;
            continue;
        }
        ASSERT_NE(dialog(), nullptr) << spec.title;
        pressCancel();
        ASSERT_TRUE(waitUntil([&] { return !dialog(); }));
        EXPECT_EQ(steps(), start) << spec.title;
    }
    said.clear();
    const int start = steps();
    effects()->runFilter(localFilter(QStringLiteral("Local"), QStringLiteral("Turn over"), {}, turnOver), doc());
    EXPECT_FALSE(said.isEmpty()) << "a plugin's filter";
    EXPECT_FALSE(effects()->isBusy());
    EXPECT_EQ(steps(), start);
}

TEST_F(EffectsUiTest, MaskBlurFromTheMenu) {
    ASSERT_TRUE(doc()->pasteLayerMask(layer(), selection::marquee(doc()->size(), QPoint(0, 0), QPoint(499, 499))));
    const QImage before = pixels().toImage();
    const int start = steps();
    trigger("effects.gaussianBlur");
    ASSERT_NE(dialog(), nullptr);
    dialog()->setValue(0, 20);
    ASSERT_TRUE(waitUntil([&] { return doc()->currentLayer()->mask->at(505, 250) > 0; })) << "the mask shows the preview";
    pressOk();
    ASSERT_TRUE(waitUntil([&] { return !effects()->isBusy(); }));
    EXPECT_NEAR(doc()->currentLayer()->mask->at(500, 250) / double(SelectionMask::kOne), 0.49, 0.01);
    EXPECT_EQ(pixels().toImage(), before);
    EXPECT_EQ(steps(), start + 1);
}

// Several frames' effects change their layers' pixels, never by way of a mask that is the target: refused before anything changes,
// with a dialog or without.
TEST_F(EffectsUiTest, FramesRefuseTheMask) {
    ASSERT_TRUE(doc()->addLayerMask(layer()));
    int said = 0, applied = 0;
    QObject::connect(effects(), &EffectController::message, window.get(), [&] { ++said; });
    for (const EffectKind kind : {EffectKind::Invert, EffectKind::GaussianBlur})
        effects()->runOnFrames(kind, doc(), [&](const EffectSettings&) { ++applied; });
    effects()->runFilterOnFrames(localFilter(QStringLiteral("Local"), QStringLiteral("Turn over"), {}, turnOver), doc(),
                                 [&](const EffectSettings&) { ++applied; });
    EXPECT_EQ(said, 3);
    EXPECT_EQ(applied, 0);
    EXPECT_EQ(dialog(), nullptr);
}

// OK on a large layer (the whole 2000 × 1500 canvas): the click returns at once, the window keeps handling events while the blur is worked out, the dialog
// shows how far it is, and the result is one undo step.
TEST_F(EffectsUiTest, LargeLayerDoesNotBlock) {
    doc()->paintTarget(layer()).value()->fill(QRect(1000, 0, 10, 1500), Qt::white);  // a blur of one flat colour changes nothing
    trigger("effects.motionBlur");
    dialog()->previewBox()->setChecked(false);
    dialog()->setValue(1, 200);  // every pixel the mean of 201 along a line: seconds of work on the whole canvas
    const int start = steps();
    QElapsedTimer click;
    click.start();
    pressOk();
    EXPECT_LT(click.elapsed(), 200) << "OK returns while the work goes on";
    ASSERT_TRUE(effects()->isBusy());
    EXPECT_TRUE(dialog()->isApplying()) << "the dialog shows how far it is";
    EXPECT_TRUE(dialog()->findChild<QProgressBar*>()->isVisible());
    qint64 longestWait = 0;
    QElapsedTimer between;
    between.start();
    ASSERT_TRUE(waitUntil(
        [&] {
            longestWait = std::max(longestWait, between.restart());
            return !effects()->isBusy();
        },
        120000));
    EXPECT_LT(longestWait, 500) << "the event loop never waits long";
    EXPECT_EQ(steps(), start + 1);
    EXPECT_TRUE(waitUntil([&] { return dialog() == nullptr; })) << "and the dialog closes";
}

// Each effect on a sample picture, written out with the other screenshots for looking at by hand.
TEST(EffectScreenshots, EachEffectOnASamplePicture) {
    const QSize size(320, 200);
    QImage sample(size, QImage::Format_ARGB32_Premultiplied);
    sample.fill(Qt::transparent);
    {
        QPainter p(&sample);
        QLinearGradient sky(0, 0, 320, 0);
        sky.setColorAt(0, QColor(40, 90, 200));
        sky.setColorAt(1, QColor(250, 200, 80));
        p.fillRect(QRect(0, 0, 320, 140), sky);
        p.setRenderHint(QPainter::Antialiasing);
        p.setBrush(QColor(220, 40, 60));
        p.setPen(QPen(Qt::black, 3));
        p.drawEllipse(QPointF(110, 90), 50, 50);
        p.setBrush(Qt::white);
        p.drawRect(QRectF(200, 60, 70, 100));
    }
    EffectSource source;
    source.pixels = TiledImage(size);
    source.pixels.writeImage(sample, QPoint(0, 0));
    source.canvas = size;
    const std::pair<EffectKind, std::vector<double>> cases[] = {
        {EffectKind::BrightnessContrast, {20, 40}},
        {EffectKind::HueSaturation, {90, 30, 0}},
        {EffectKind::Levels, {30, 220, 1.6, 0, 255}},
        {EffectKind::ColorBalance, {40, 0, -40}},
        {EffectKind::Invert, {}},
        {EffectKind::Desaturate, {}},
        {EffectKind::Posterize, {4}},
        {EffectKind::GaussianBlur, {6}},
        {EffectKind::MotionBlur, {30, 40}},
        {EffectKind::RadialBlur, {20, 50, 50}},
        {EffectKind::UnsharpMask, {250, 3, 0}},
        {EffectKind::AddNoise, {20}},
        {EffectKind::ChromaticAberration, {8}},
    };
    EXPECT_TRUE(test::saveScreenshot(QPixmap::fromImage(sample), QStringLiteral("effect-sample")));
    for (const auto& [kind, values] : cases) {
        EffectSettings s = EffectSettings::start(kind);
        std::ranges::copy(values, s.values.begin());
        const QImage out = renderEffect(source, s).toImage();
        EXPECT_NE(out, source.pixels.toImage()) << effectSpec(kind).title;
        EXPECT_TRUE(
            test::saveScreenshot(QPixmap::fromImage(out), QStringLiteral("effect-") + QString::fromLatin1(effectSpec(kind).id + 8)));
    }
}
