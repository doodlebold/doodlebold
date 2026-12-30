#include "core/document/Document.h"
#include "core/effects/EffectJob.h"
#include "core/effects/EffectRender.h"
#include "core/effects/EffectSession.h"
#include "core/effects/PluginFilter.h"
#include "core/io/FormatRegistry.h"
#include "core/io/PluginHost.h"
#include "core/io/PluginLoader.h"
#include "core/selection/SelectionOps.h"

#include <doodlebold/format_plugin.h>

#include <QDir>
#include <QElapsedTimer>
#include <QLibrary>

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <functional>
#include <random>
#include <thread>

using namespace doodlebold;
using namespace std::chrono_literals;

namespace {

// The helper the plugins run in, as this build made it.
const bool kHelperFound = (io::PluginHost::setHelperPath(QStringLiteral(DOODLEBOLD_PLUGIN_HOST)), true);

io::PluginChoice allowAll(const QString&) {
    return io::PluginChoice::Allowed;
}

// The plugins of one test folder (tests/plugins/filter_plugin.c, or an example's), loaded as the program loads them.
io::PluginLoadReport loadFrom(const char* folder) {
    FormatRegistry registry;
    return io::loadFormatPlugins(registry, {QDir(QStringLiteral(DOODLEBOLD_TEST_PLUGIN_DIR)).filePath(QString::fromLatin1(folder))},
                                 allowAll);
}

std::shared_ptr<const PluginFilter> filterNamed(const io::PluginLoadReport& report, const QString& name) {
    for (const auto& f : report.filters)
        if (f->name() == name)
            return f;
    ADD_FAILURE() << "no filter " << qPrintable(name);
    return nullptr;
}

QStringList namesOf(const io::PluginLoadReport& report) {
    QStringList names;
    for (const auto& f : report.filters)
        names << f->name();
    return names;
}

// A layer of `size` full of colours and alphas of every kind, the faint ones too, where a round trip through straight alpha would
// show.
EffectSource noiseSource(const QSize& size) {
    EffectSource s;
    s.pixels = TiledImage(size);
    s.canvas = size;
    std::mt19937 random(7);
    for (int ty = 0; ty < s.pixels.tilesY(); ++ty)
        for (int tx = 0; tx < s.pixels.tilesX(); ++tx) {
            auto tile = std::make_shared<Tile>();
            for (int i = 0; i < Tile::kSize * Tile::kSize; ++i) {
                Channel* p = tile->px.data() + i * 4;
                p[3] = static_cast<Channel>(random() % (kChannelOne + 1));
                for (int c = 0; c < 3; ++c)  // premultiplied: no channel past its alpha
                    p[c] = static_cast<Channel>(random() % (p[3] + 1u));
            }
            s.pixels.setTile(tx, ty, std::move(tile));
        }
    return s;
}

bool samePixels(const TiledImage& a, const TiledImage& b, const QSize& size) {
    for (int y = 0; y < size.height(); ++y)
        for (int x = 0; x < size.width(); ++x)
            if (a.pixel(x, y) != b.pixel(x, y))
                return false;
    return true;
}

}

// A plugin may add only filters: it loads, says what it adds, and its settings come as it wrote them.
TEST(PluginFilters, FilterOnlyPluginLoads) {
    const io::PluginLoadReport report = loadFrom("filter_filters");
    EXPECT_TRUE(report.notes.isEmpty()) << qPrintable(report.notes.join(QLatin1Char('\n')));
    EXPECT_EQ(report.loaded, QStringList{QStringLiteral("Filter test")});
    EXPECT_EQ(namesOf(report), (QStringList{"Copy", "Settings <b>shown</b>", "Shift", "Fails", "Far copy"}));
    ASSERT_EQ(report.found.size(), 1u);
    ASSERT_TRUE(report.found[0].summary);
    EXPECT_EQ(report.found[0].summary->filters, namesOf(report));
    EXPECT_TRUE(report.found[0].summary->formats.isEmpty());

    const auto settings = filterNamed(report, QStringLiteral("Settings <b>shown</b>"));
    ASSERT_TRUE(settings);
    EXPECT_EQ(settings->plugin(), QStringLiteral("Filter test"));
    EXPECT_EQ(settings->description(), QStringLiteral("Shows its settings."));
    ASSERT_EQ(settings->settings().size(), 3u);
    const FilterSetting& slider = settings->settings()[0];
    EXPECT_EQ(slider.kind, FilterSetting::Kind::Slider);
    EXPECT_EQ(slider.label, QStringLiteral("Amount"));
    EXPECT_EQ(slider.minimum, 0);
    EXPECT_EQ(slider.maximum, 100);
    EXPECT_EQ(slider.start, 40);
    EXPECT_EQ(slider.suffix, QStringLiteral("%"));
    EXPECT_EQ(settings->settings()[1].kind, FilterSetting::Kind::Check);
    EXPECT_EQ(settings->settings()[1].start, 1);
    EXPECT_EQ(settings->settings()[2].kind, FilterSetting::Kind::Choice);
    EXPECT_EQ(settings->settings()[2].choices, (QStringList{"One", "Two", "Three"}));
    EXPECT_EQ(filterNamed(report, QStringLiteral("Shift"))->reach(), 1);
}

// Each limit of format_plugin.h is kept: a filter past one is skipped with a note saying which, and the plugin's others still load.
TEST(PluginFilters, AFilterPastALimitIsSkippedWithANote) {
    const io::PluginLoadReport report = loadFrom("filter_bad_filters");
    EXPECT_EQ(namesOf(report), QStringList{QStringLiteral("Good")});
    const QString notes = report.notes.join(QLatin1Char('\n'));
    ASSERT_EQ(report.notes.size(), 7) << qPrintable(notes);
    for (const char* why : {"reads 257 px", "has 9 settings", "\"Amount\" has no range", "\"Kind\" has 0 entries", "\"Odd\" is of no kind",
                            "no apply()", "an earlier filter has the id \"good\""})
        EXPECT_TRUE(notes.contains(QString::fromUtf8(why))) << why << "\n" << qPrintable(notes);
}

// The text after a slider's value keeps the space it starts with, so a bar reads "60 px"; the rest is tidied to one line of 64 characters.
TEST(PluginFilters, SuffixKeepsItsLeadingSpace) {
    const io::PluginLoadReport report = loadFrom("filter_suffixes");
    EXPECT_TRUE(report.notes.isEmpty()) << qPrintable(report.notes.join(QLatin1Char('\n')));
    const auto filter = filterNamed(report, QStringLiteral("Suffixes"));
    ASSERT_TRUE(filter);
    QStringList suffixes;
    for (const FilterSetting& s : filter->settings())
        suffixes << s.suffix;
    const QString cut = QStringLiteral(" 12345678901234567890123456789012345678901234567890123456789012\u2026");
    ASSERT_EQ(cut.size(), 64);
    EXPECT_EQ(suffixes, (QStringList{" px", "%", " px wide", "", "px", "px wide", " px wide", cut}));
}

// A plugin built before filters: its struct stops short of them, and whatever lies past its end is never read as filters.
TEST(PluginFilters, APluginBuiltBeforeFiltersHasNone) {
    const io::PluginLoadReport report = loadFrom("described_only");
    EXPECT_TRUE(report.notes.isEmpty()) << qPrintable(report.notes.join(QLatin1Char('\n')));
    EXPECT_EQ(report.loaded, QStringList{QStringLiteral("Described & test")});
    EXPECT_TRUE(report.filters.empty());
}

// The same plugin in two folders adds its filters once, as its formats.
TEST(PluginFilters, TwoFoldersAddOnce) {
    FormatRegistry registry;
    const QString folder = QDir(QStringLiteral(DOODLEBOLD_TEST_PLUGIN_DIR)).filePath(QStringLiteral("example_sepia"));
    const io::PluginLoadReport report = io::loadFormatPlugins(registry, {folder, folder}, allowAll);
    EXPECT_EQ(report.filters.size(), 1u);
    ASSERT_EQ(report.notes.size(), 1);
    EXPECT_TRUE(report.notes[0].contains(QStringLiteral("already loaded"))) << qPrintable(report.notes[0]);
}

// A plugin built against a later header, whose filters are larger: the helper steps through them by their own size.
TEST(PluginFilters, LaterHeaderSizeIsRead) {
    const io::PluginLoadReport report = loadFrom("filter_later_size");
    EXPECT_TRUE(report.notes.isEmpty()) << qPrintable(report.notes.join(QLatin1Char('\n')));
    EXPECT_EQ(namesOf(report), (QStringList{"Copy", "Shift"}));
    EXPECT_EQ(filterNamed(report, QStringLiteral("Shift"))->reach(), 1);
}

// Through the helper and back: the settings' values, the seed and the rectangle arrive as the program sent them.
TEST(PluginFilters, RectRoundTrips) {
    const io::PluginLoadReport report = loadFrom("filter_filters");
    const auto filter = filterNamed(report, QStringLiteral("Settings <b>shown</b>"));
    ASSERT_TRUE(filter);
    const std::vector<std::uint16_t> in(2 * 3 * 4, 0);
    io::PluginHost::FilterCall call;
    call.canvasWidth = 10, call.canvasHeight = 10, call.x = 4, call.y = 5, call.width = 2, call.height = 3;
    call.seed = 0x51234;
    call.settings = {50, 1, 2};
    call.pixels = in.data();
    std::vector<std::uint16_t> out;
    QString why;
    ASSERT_EQ(filter->apply(call, out, why), DOODLEBOLD_OK) << qPrintable(why);
    ASSERT_EQ(out.size(), in.size());
    for (std::size_t i = 0; i < out.size(); i += 4) {
        EXPECT_EQ(out[i], 32768) << "Amount 50 %";
        EXPECT_EQ(out[i + 1], 65535) << "the check box on";
        EXPECT_EQ(out[i + 2], 2000) << "the third choice";
        EXPECT_EQ(out[i + 3], 0x1234) << "the seed";
    }
}

// A filter that gives back what it got leaves every pixel exactly as it was, faint ones too: nothing is committed.
TEST(PluginFilters, NoOpFilterChangesNothing) {
    const io::PluginLoadReport report = loadFrom("filter_filters");
    const EffectSource source = noiseSource(QSize(150, 90));
    const TiledImage out = renderEffect(source, EffectSettings::start(filterNamed(report, QStringLiteral("Copy"))));
    EXPECT_TRUE(samePixels(out, source.pixels, source.canvas));

    Document doc(QSize(150, 90), Qt::white);
    doc.paintTarget(doc.currentLayerId()).value()->fill(QRect(0, 0, 150, 90), Qt::green);
    auto session = EffectSession::begin(doc, EffectSettings::start(filterNamed(report, QStringLiteral("Copy")))).value();
    ASSERT_TRUE(session->waitForResult(10s));
    const EditResult<> committed = session->commit();
    ASSERT_FALSE(committed.ok());
    EXPECT_EQ(committed.error(), EditError::NoChange);
}

// At the farthest reach a filter may have, the rectangle and its margin still go through the helper, the rectangle where the filter
// finds it.
TEST(PluginFilters, FullReachGetsMargin) {
    const io::PluginLoadReport report = loadFrom("filter_filters");
    const EffectSource source = noiseSource(QSize(150, 90));
    const TiledImage out = renderEffect(source, EffectSettings::start(filterNamed(report, QStringLiteral("Far copy"))));
    EXPECT_TRUE(samePixels(out, source.pixels, source.canvas));
}

// A filter with a reach gets its neighbours, the canvas's edge carried on beyond it, and changes only the selection.
TEST(PluginFilters, ReachKeepsToSelection) {
    const io::PluginLoadReport report = loadFrom("filter_filters");
    const auto shift = filterNamed(report, QStringLiteral("Shift"));
    EffectSource source;
    source.canvas = QSize(130, 70);  // past two tiles across: the reach crosses from one tile into the next
    source.pixels = TiledImage(source.canvas);
    source.pixels.fill(QRect(0, 0, 1, 70), Qt::red);    // the left edge
    source.pixels.fill(QRect(63, 0, 1, 70), Qt::blue);  // the last column of the first tile
    TiledImage out = renderEffect(source, EffectSettings::start(shift));
    EXPECT_EQ(out.pixel(64, 10), source.pixels.pixel(63, 10)) << "from the tile to its left";
    EXPECT_EQ(out.pixel(0, 10), source.pixels.pixel(0, 10)) << "the edge carried on beyond the canvas";
    EXPECT_EQ(out.pixel(1, 10), source.pixels.pixel(0, 10));
    EXPECT_EQ(out.pixel(63, 10)[3], 0) << "its left neighbour was transparent";

    source.selection = selection::rectangle(source.canvas, QRectF(0, 0, 130, 35), false);
    out = renderEffect(source, EffectSettings::start(shift));
    EXPECT_EQ(out.pixel(64, 10), source.pixels.pixel(63, 10)) << "inside the selection";
    EXPECT_EQ(out.pixel(64, 50), source.pixels.pixel(64, 50)) << "outside it, as it was";
}

// Beyond the canvas a filter with a reach is given the edge carried on, but the layer's own pixels there stay as they were.
TEST(PluginFilters, ReachLeavesOffCanvasPaint) {
    const io::PluginLoadReport report = loadFrom("filter_filters");
    EffectSource source = noiseSource(QSize(150, 90));  // the noise fills the edge tiles, off the canvas too
    const QRect tiles(0, 0, source.pixels.tilesX() * Tile::kSize, source.pixels.tilesY() * Tile::kSize);
    for (const char* name : {"Shift", "Far copy"})
        for (const bool selected : {false, true}) {
            source.selection.reset();
            if (selected)
                source.selection = selection::rectangle(source.canvas, QRectF(20, 20, 130, 70), false);
            const TiledImage out = renderEffect(source, EffectSettings::start(filterNamed(report, QString::fromLatin1(name))));
            int changed = 0;
            for (int y = tiles.top(); y <= tiles.bottom(); ++y)
                for (int x = tiles.left(); x <= tiles.right(); ++x)
                    changed += !source.pixels.rect().contains(x, y) && out.pixel(x, y) != source.pixels.pixel(x, y);
            EXPECT_EQ(changed, 0) << name << (selected ? ", a selection" : "");
        }
}

// Under Preserve Opacity every pixel keeps its alpha, whatever the filter gives it.
TEST(PluginFilters, PreserveOpacityKeepsEachPixelsAlpha) {
    const io::PluginLoadReport report = loadFrom("filter_filters");
    EffectSource source;
    source.canvas = QSize(80, 80);
    source.pixels = TiledImage(source.canvas);
    source.pixels.fill(QRect(0, 0, 80, 40), QColor(200, 100, 50));
    source.pixels.fill(QRect(0, 40, 80, 40), QColor(200, 100, 50, 90));
    source.keepAlpha = true;
    EffectSettings s = EffectSettings::start(filterNamed(report, QStringLiteral("Settings <b>shown</b>")));
    s.seed = 0x1000;  // an alpha of its own, far from the layer's
    const TiledImage out = renderEffect(source, s);
    for (const QPoint p : {QPoint(10, 10), QPoint(70, 60)}) {
        EXPECT_EQ(out.pixel(p.x(), p.y())[3], source.pixels.pixel(p.x(), p.y())[3]);
        EXPECT_NE(out.pixel(p.x(), p.y())[0], source.pixels.pixel(p.x(), p.y())[0]) << "its colour is the filter's";
    }
}

// While the preview's values change, the calls of the jobs they leave behind aren't made, though they were already waiting for
// their turn: only those of the newest job whenever the helper is free.
TEST(PluginFilters, NewValuesDropOldCalls) {
    static std::atomic<int> calls{0};
    calls = 0;
    FilterSetting amount{FilterSetting::Kind::Slider, QStringLiteral("Amount"), 0, 100, 0, 0, {}, {}};
    const auto slow = std::make_shared<PluginFilter>(QStringLiteral("Local"), QStringLiteral("local.so"), QStringLiteral("slow"),
                                                     QStringLiteral("Slow"), QString(), 1, std::vector<FilterSetting>{amount},
                                                     [](const io::PluginHost::FilterCall& rect, std::vector<std::uint16_t>& out, QString&) {
                                                         ++calls;
                                                         std::this_thread::sleep_for(50ms);  // as a plugin's call takes a while
                                                         out.assign(std::size_t(rect.width) * std::size_t(rect.height) * 4, 0);
                                                         return int(DOODLEBOLD_OK);
                                                     });
    Document doc(QSize(100, 100), Qt::white);
    doc.paintTarget(doc.currentLayerId()).value()->fill(QRect(0, 0, 100, 100), Qt::green);
    auto session = EffectSession::begin(doc, EffectSettings::start(slow)).value();
    session->compute();
    std::this_thread::sleep_for(10ms);  // the first job's call is under way
    EffectSettings s = EffectSettings::start(slow);
    for (int value = 1; value <= 30; ++value) {
        s.values[0] = value;
        session->setSettings(s);
        std::this_thread::sleep_for(5ms);  // as a slider is dragged: each job is waiting for its turn when the next comes
    }
    ASSERT_TRUE(session->waitForResult(10s));
    // Over the 150 ms of changes, about one call each time the one before ends (50 ms), and the newest's.
    EXPECT_LE(calls.load(), 6) << "not one for each of the 30 values";
    session->cancel();
}

// A filter that fails stops the job at once, with the plugin's reason, and its result can't be committed.
TEST(PluginFilters, FailedFilterKeepsNothing) {
    const io::PluginLoadReport report = loadFrom("filter_filters");
    Document doc(QSize(200, 200), Qt::white);
    doc.paintTarget(doc.currentLayerId()).value()->fill(QRect(0, 0, 200, 200), Qt::green);
    auto session = EffectSession::begin(doc, EffectSettings::start(filterNamed(report, QStringLiteral("Fails")))).value();
    session->compute();
    QElapsedTimer waited;
    waited.start();
    while (session->failure().isEmpty() && waited.elapsed() < 10000)
        std::this_thread::sleep_for(10ms);
    EXPECT_EQ(session->failure(), QStringLiteral("broken on purpose"));
    EXPECT_FALSE(session->update()) << "never complete";
    const EditResult<> committed = session->commit();
    ASSERT_FALSE(committed.ok());
    EXPECT_EQ(committed.error(), EditError::FilterFailed);
}

namespace {

// The hang question as the window asks it: held open until the test lets it go, as a question on the window's thread is until
// answered. Static: the job's thread may still be leaving it after the test has gone.
std::atomic<int> s_asked{0};
std::atomic<bool> s_answered{false};

}

// Cancelling never waits for a plugin's call: one that hangs, with the user being asked about it, doesn't hold the window, which is
// where the question is asked.
TEST(PluginFilters, DropSkipsHungFilter) {
    const io::PluginLoadReport report = loadFrom("filter_hang");
    io::PluginHost::hangSeconds() = 1;
    io::PluginHost::setHangHandler([](const QString&) {
        ++s_asked;
        while (!s_answered.load())
            std::this_thread::sleep_for(10ms);
        return false;  // stop it
    });
    EffectSource source;
    source.canvas = QSize(64, 64);
    source.pixels = TiledImage(source.canvas);
    source.pixels.fill(QRect(0, 0, 64, 64), Qt::green);
    auto job = std::make_unique<EffectJob>(std::make_shared<const EffectSource>(source),
                                           EffectSettings::start(filterNamed(report, QStringLiteral("Hang"))), QRect());
    QElapsedTimer waited;
    waited.start();
    while (s_asked.load() == 0 && waited.elapsed() < 10000)
        std::this_thread::sleep_for(10ms);
    ASSERT_EQ(s_asked.load(), 1) << "the plugin hung, and the user is being asked";
    QElapsedTimer dropping;
    dropping.start();
    job.reset();
    EXPECT_LT(dropping.elapsed(), 1000) << "dropped without waiting for the question's answer";
    s_answered = true;
    std::this_thread::sleep_for(200ms);  // the job's thread leaves the question and stops the helper
    io::PluginHost::hangSeconds() = 15;
    io::PluginHost::setHangHandler([](const QString&) { return true; });
}

namespace {

std::atomic<int> s_askedAfterCancel{0};  // static, as above: a job's thread may ask after its test has gone
// How long the job is given to be in the plugin's call before it is cancelled, in ms: well under the hang time of 1 s.
constexpr int kIntoTheCallMs = 300;
// How long the test waits for a question after the cancel, in ms: past the hang time of 1 s, with room for a busy machine.
constexpr int kQuestionWouldComeMs = 2500;

}

// Cancel ends a hanging filter's question too: the call's job is cancelled before the plugin has been silent for the hang time, and
// at the hang time its helper is stopped without asking whether to wait for it.
TEST(PluginFilters, CancelledHangAsksNothing) {
    const io::PluginLoadReport report = loadFrom("filter_hang");
    io::PluginHost::hangSeconds() = 1;
    io::PluginHost::setHangHandler([](const QString&) {
        ++s_askedAfterCancel;
        return false;
    });
    EffectSource source;
    source.canvas = QSize(64, 64);
    source.pixels = TiledImage(source.canvas);
    source.pixels.fill(QRect(0, 0, 64, 64), Qt::green);
    auto job = std::make_unique<EffectJob>(std::make_shared<const EffectSource>(source),
                                           EffectSettings::start(filterNamed(report, QStringLiteral("Hang"))), QRect());
    std::this_thread::sleep_for(std::chrono::milliseconds(kIntoTheCallMs));
    job.reset();  // cancels it
    std::this_thread::sleep_for(std::chrono::milliseconds(kQuestionWouldComeMs));
    EXPECT_EQ(s_askedAfterCancel.load(), 0);
    io::PluginHost::hangSeconds() = 15;
    io::PluginHost::setHangHandler([](const QString&) { return true; });
}

// The example filter: Sepia Tone, the full tone at its start.
TEST(PluginFilters, TheExampleFilterTonesTheLayer) {
    const io::PluginLoadReport report = loadFrom("example_sepia");
    EXPECT_TRUE(report.notes.isEmpty()) << qPrintable(report.notes.join(QLatin1Char('\n')));
    ASSERT_EQ(namesOf(report), QStringList{QStringLiteral("Sepia Tone")});
    EffectSource source;
    source.canvas = QSize(10, 10);
    source.pixels = TiledImage(source.canvas);
    source.pixels.fill(QRect(0, 0, 10, 10), QColor(100, 100, 100));
    const TiledImage out = renderEffect(source, EffectSettings::start(report.filters[0]));
    const auto p = out.pixel(5, 5);
    EXPECT_GT(p[0], p[1]);
    EXPECT_GT(p[1], p[2]) << "brown: more red than green, more green than blue";
    EXPECT_EQ(p[3], 65535);
}

namespace {

// Warble Lines' settings, in its order.
struct Warble {
    double amount = 50, waveLength = 60, variation = 1, sharpness = 50;
};

std::shared_ptr<const PluginFilter> warbleLines() {
    static const io::PluginLoadReport report = loadFrom("example_warble");
    EXPECT_TRUE(report.notes.isEmpty()) << qPrintable(report.notes.join(QLatin1Char('\n')));
    return filterNamed(report, QStringLiteral("Warble Lines"));
}

// The layer with Warble Lines on it, through the plugin's helper, as the program does it.
TiledImage warbled(const EffectSource& source, const Warble& values, unsigned seed = 0) {
    EffectSettings s = EffectSettings::start(warbleLines());
    s.values[0] = values.amount, s.values[1] = values.waveLength, s.values[2] = values.variation, s.values[3] = values.sharpness;
    s.seed = seed;
    return renderEffect(source, s);
}

EffectSource filled(const QSize& canvas, const QColor& colour) {
    EffectSource source;
    source.canvas = canvas;
    source.pixels = TiledImage(canvas);
    source.pixels.fill(QRect(QPoint(0, 0), canvas), colour);
    return source;
}

// The plugin loaded into the tests themselves, where a test can ask for any rectangle, from several threads at once: the helper
// takes one call at a time.
const doodlebold_filter& warbleItself() {
    static QLibrary library(QDir(QStringLiteral(DOODLEBOLD_TEST_PLUGIN_DIR)).filePath(QStringLiteral("example_warble/warble")));
    static const auto entry = reinterpret_cast<doodlebold_plugin_entry_fn>(library.resolve(DOODLEBOLD_PLUGIN_ENTRY));
    if (!entry)
        qFatal("%s", qPrintable(library.errorString()));
    return entry(DOODLEBOLD_PLUGIN_API_VERSION)->filters[0];
}

using Rgba = std::array<std::uint16_t, 4>;

// The filter's new pixels for `rect`, row by row, of a picture that has picture(x, y) at each place.
std::vector<Rgba> warbledRect(const QRect& rect, const Warble& values, const std::function<Rgba(int x, int y)>& picture) {
    const doodlebold_filter& filter = warbleItself();
    const QRect around = rect.adjusted(-filter.reach, -filter.reach, filter.reach, filter.reach);
    std::vector<Rgba> in, out(std::size_t(rect.width()) * std::size_t(rect.height()));
    in.reserve(std::size_t(around.width()) * std::size_t(around.height()));
    for (int y = around.top(); y <= around.bottom(); ++y)
        for (int x = around.left(); x <= around.right(); ++x)
            in.push_back(picture(x, y));
    const double settings[] = {values.amount, values.waveLength, values.variation, values.sharpness};
    doodlebold_filter_host host{};
    host.struct_size = sizeof host;
    host.canvas_width = host.canvas_height = 1 << 20;  // larger than any place asked for
    host.x = rect.x(), host.y = rect.y(), host.width = rect.width(), host.height = rect.height();
    host.reach = filter.reach;
    host.pixels = in.data()->data();
    host.stride = std::size_t(around.width()) * sizeof(Rgba);
    host.out = out.data()->data();
    host.out_stride = std::size_t(rect.width()) * sizeof(Rgba);
    host.setting_count = filter.setting_count;
    host.settings = settings;
    EXPECT_EQ(filter.apply(&host), DOODLEBOLD_OK);
    return out;
}

// A colour and alpha of its own for every place.
Rgba noiseAt(int x, int y) {
    std::minstd_rand random(static_cast<unsigned>(y) * 65536u + static_cast<unsigned>(x) + 1u);
    Rgba p{};
    for (std::uint16_t& channel : p)
        channel = std::uint16_t(random());
    return p;
}

// Where each pixel of `rect` takes its colour from, in pixels from the rectangle's corner: read off a picture whose red grows evenly
// across and its green down, which mixing neighbours leaves exact.
std::vector<QPointF> placesTaken(const QRect& rect, const Warble& values) {
    constexpr int kStep = 170;  // a pixel's step in colour: the largest that keeps 256 px and the reach on both sides within 16 bits
    const int reach = warbleItself().reach;
    const auto taken = warbledRect(rect, values, [&](int x, int y) {
        return Rgba{std::uint16_t((x - rect.x() + reach) * kStep), std::uint16_t((y - rect.y() + reach) * kStep), 0, 65535};
    });
    std::vector<QPointF> places;
    places.reserve(taken.size());
    for (const Rgba& p : taken)
        places.emplace_back(double(p[0]) / kStep - reach, double(p[1]) / kStep - reach);
    return places;
}

// The largest rectangle a filter is given, at a place of its own for each Variation.
QRect largestRect(int variation) {
    return QRect(variation * 977, variation * 613, DOODLEBOLD_MOST_FILTER_SIDE, DOODLEBOLD_MOST_FILTER_SIDE);
}

constexpr int kVariations = 100;

}

// The dialog's texts, ranges and starting values.
TEST(WarbleLines, SettingsAreAsDesigned) {
    const auto filter = warbleLines();
    ASSERT_TRUE(filter);
    EXPECT_EQ(filter->plugin(), QStringLiteral("Warble"));
    EXPECT_EQ(filter->id(), QStringLiteral("warble-lines"));
    EXPECT_EQ(filter->description(), QStringLiteral("Bends the layer's lines in random waves."));
    struct Expected {
        const char *label, *suffix;
        double minimum, maximum, start;
    };
    const std::vector<Expected> expected{
        {"Amount", "%", 0, 100, 50}, {"Wave Length", " px", 10, 400, 60}, {"Variation", "", 1, 100, 1}, {"Sharpness", "%", 0, 100, 50}};
    ASSERT_EQ(filter->settings().size(), expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const FilterSetting& s = filter->settings()[i];
        EXPECT_EQ(s.kind, FilterSetting::Kind::Slider);
        EXPECT_EQ(s.label, QString::fromLatin1(expected[i].label));
        EXPECT_EQ(s.minimum, expected[i].minimum) << expected[i].label;
        EXPECT_EQ(s.maximum, expected[i].maximum) << expected[i].label;
        EXPECT_EQ(s.start, expected[i].start) << expected[i].label;
        EXPECT_EQ(s.decimals, 0) << expected[i].label;
        EXPECT_EQ(s.suffix, QString::fromLatin1(expected[i].suffix)) << expected[i].label;
    }
}

TEST(WarbleLines, AmountZeroChangesNothing) {
    const EffectSource source = noiseSource(QSize(300, 90));
    EXPECT_TRUE(samePixels(warbled(source, {.amount = 0, .sharpness = 100}), source.pixels, source.canvas));
    EXPECT_FALSE(samePixels(warbled(source, {.amount = 1}), source.pixels, source.canvas)) << "the least Amount does";
}

// The same values bend the same way each time the dialog opens, though it opens with another seed.
TEST(WarbleLines, VariationAlonePicksTheShape) {
    const EffectSource source = noiseSource(QSize(300, 90));
    const TiledImage first = warbled(source, {.variation = 1}, 1);
    EXPECT_TRUE(samePixels(warbled(source, {.variation = 1}, 2), first, source.canvas));
    EXPECT_FALSE(samePixels(warbled(source, {.variation = 2}, 1), first, source.canvas));
}

// A pixel comes out the same whichever rectangle it is asked in, on one thread or on several at once.
TEST(WarbleLines, NoSeamsBetweenRectangles) {
    const QRect whole(700, 300, DOODLEBOLD_MOST_FILTER_SIDE, DOODLEBOLD_MOST_FILTER_SIDE);
    constexpr int kAcross = 37, kDown = 53;  // no whole number of these fits in the tiles, the rectangle or a wave
    constexpr int kThreads = 4;
    for (const double waveLength : {10.0, 60.0, 400.0}) {
        const Warble values{.amount = 100, .waveLength = waveLength};
        const std::vector<Rgba> expected = warbledRect(whole, values, noiseAt);
        std::vector<QRect> pieces;
        for (int y = whole.top(); y <= whole.bottom(); y += kDown)
            for (int x = whole.left(); x <= whole.right(); x += kAcross)
                pieces.push_back(QRect(x, y, kAcross, kDown) & whole);
        std::atomic<std::size_t> next{0};
        std::atomic<int> different{0};
        std::vector<std::thread> threads;
        threads.reserve(kThreads);
        for (int t = 0; t < kThreads; ++t)
            threads.emplace_back([&] {
                for (std::size_t i = next++; i < pieces.size(); i = next++) {
                    const QRect piece = pieces[i];
                    const std::vector<Rgba> got = warbledRect(piece, values, noiseAt);
                    for (std::size_t k = 0; k < got.size(); ++k) {
                        const int x = piece.x() - whole.x() + int(k) % piece.width(), y = piece.y() - whole.y() + int(k) / piece.width();
                        different += got[k] != expected[std::size_t(y * whole.width() + x)];
                    }
                }
            });
        for (std::thread& t : threads)
            t.join();
        EXPECT_EQ(different.load(), 0) << "at " << waveLength << " px";
    }
}

// At full Amount no part of the picture is turned over or shown twice: the places that three neighbouring pixels take their colours
// from lie the same way round as the pixels themselves.
TEST(WarbleLines, FullAmountNeverFolds) {
    constexpr int kSide = DOODLEBOLD_MOST_FILTER_SIDE;
    const auto turned = [](QPointF corner, QPointF across, QPointF down) {
        const QPointF a = across - corner, b = down - corner;
        return a.x() * b.y() - a.y() * b.x() <= 0;
    };
    for (const double waveLength : {10.0, 60.0, 400.0})
        for (int variation = 1; variation <= kVariations; ++variation) {
            const auto from = placesTaken(largestRect(variation), {100, waveLength, double(variation)});
            int folds = 0;
            for (int y = 0; y + 1 < kSide; ++y)
                for (int x = 0; x + 1 < kSide; ++x) {
                    const QPointF* p = &from[std::size_t(y * kSide + x)];
                    folds += turned(p[0], p[1], p[kSide]) || turned(p[kSide + 1], p[kSide], p[1]);
                }
            ASSERT_EQ(folds, 0) << "at " << waveLength << " px, Variation " << variation;
        }
}

// The longest waves bend as far as the filter ever does: nearly to its reach, and never past it.
TEST(WarbleLines, BendStaysWithinTheReach) {
    constexpr int kSide = DOODLEBOLD_MOST_FILTER_SIDE;
    double farthest = 0;
    for (int variation = 1; variation <= kVariations; ++variation) {
        const auto from = placesTaken(largestRect(variation), {100, 400, double(variation)});
        for (int i = 0; i < kSide * kSide; ++i) {
            const QPointF bend = from[std::size_t(i)] - QPointF(i % kSide, i / kSide);
            farthest = std::max(farthest, std::hypot(bend.x(), bend.y()));
        }
    }
    EXPECT_LT(farthest, warbleItself().reach);
    EXPECT_GT(farthest, warbleItself().reach - 3) << "no wider a margin than it needs";
}

// Where every pixel round a place is alike, bending shows nothing: not a bit changes.
TEST(WarbleLines, FlatColourStaysTheSame) {
    const QSize canvas(300, 200);
    for (const QColor& colour : {QColor(201, 98, 33), QColor(201, 98, 33, 90), QColor(Qt::transparent)}) {
        const EffectSource source = filled(canvas, colour);
        EXPECT_TRUE(samePixels(warbled(source, {.amount = 100}), source.pixels, canvas)) << qPrintable(colour.name(QColor::HexArgb));
    }
}

// Pure red over transparency stays pure red however faint its edge gets: the transparent pixels' black isn't mixed in.
TEST(WarbleLines, ColouredEdgeGetsNoFringe) {
    EffectSource source;
    source.canvas = QSize(300, 200);
    source.pixels = TiledImage(source.canvas);
    source.pixels.fill(QRect(60, 50, 150, 90), Qt::red);
    const TiledImage out = warbled(source, {.amount = 100, .sharpness = 100});
    int faint = 0;
    for (int y = 0; y < source.canvas.height(); ++y)
        for (int x = 0; x < source.canvas.width(); ++x) {
            const auto p = out.pixel(x, y);
            faint += p[3] > 0 && p[3] < kChannelOne;
            ASSERT_TRUE(p[0] == p[3] && p[1] == 0 && p[2] == 0) << "at " << x << ", " << y;
        }
    EXPECT_GT(faint, 100) << "the edge has faint pixels to look at";
}

namespace {

// Lines of ink over transparency at a slant, 3 px thick, each edge fading over a pixel as a pen's does.
EffectSource slantedLines(const QSize& canvas) {
    constexpr double kApart = 25, kSlant = 0.3, kHalfThickness = 1.5;
    EffectSource source;
    source.canvas = canvas;
    source.pixels = TiledImage(canvas);
    for (int y = 0; y < canvas.height(); ++y)
        for (int x = 0; x < canvas.width(); ++x) {
            const double off = std::abs(std::remainder(y + kSlant * x, kApart));
            const double ink = std::clamp(kHalfThickness + 0.5 - off, 0.0, 1.0);
            if (ink > 0)
                source.pixels.fill(QRect(x, y, 1, 1), QColor(20, 20, 30, int(std::lround(ink * 255))));
        }
    return source;
}

// How soft the ink's edges are: the pixels neither nearly empty nor nearly full, for each pixel's worth of ink. Not for each full
// pixel: thin lines have few, so softening one would count twice.
double softness(const TiledImage& pixels, const QSize& canvas) {
    constexpr double kNearly = 0.05;
    int soft = 0;
    double ink = 0;
    for (int y = 0; y < canvas.height(); ++y)
        for (int x = 0; x < canvas.width(); ++x) {
            const double alpha = double(pixels.pixel(x, y)[3]) / kChannelOne;
            ink += alpha;
            soft += alpha > kNearly && alpha < 1 - kNearly;
        }
    return soft / ink;
}

}

// At its start Sharpness leaves bent lines about as crisp as they were drawn; less is softer, more is harder.
TEST(WarbleLines, SharpnessKeepsLinesCrisp) {
    const EffectSource source = slantedLines(QSize(300, 200));
    const double drawn = softness(source.pixels, source.canvas);
    const auto bent = [&](double sharpness) { return softness(warbled(source, {.sharpness = sharpness}), source.canvas) / drawn; };
    EXPECT_NEAR(bent(50), 1, 0.15);
    EXPECT_GT(bent(0), 1.25);
    EXPECT_LT(bent(100), 0.75);
}

// However sharp, no pixel goes past the colours round it: a grey line on a lighter grey gets no dark or light halo.
TEST(WarbleLines, SharpEdgesGetNoHalo) {
    EffectSource source = filled(QSize(300, 200), QColor(180, 180, 180));
    source.pixels.fill(QRect(0, 90, 300, 4), QColor(90, 90, 90));
    const Channel light = source.pixels.pixel(0, 0)[0], dark = source.pixels.pixel(0, 91)[0];
    const TiledImage out = warbled(source, {.amount = 100, .sharpness = 100});
    for (int y = 0; y < source.canvas.height(); ++y)
        for (int x = 0; x < source.canvas.width(); ++x) {
            const Channel grey = out.pixel(x, y)[0];
            ASSERT_TRUE(grey >= dark && grey <= light) << grey << " at " << x << ", " << y;
        }
}

// A painted canvas stays painted up to its edges, where the waves reach past it.
TEST(WarbleLines, PaintReachesTheCanvasEdges) {
    const QSize canvas(300, 200);  // no whole number of tiles
    EffectSource source = filled(canvas, Qt::white);
    for (int x = 0; x < canvas.width(); x += 20)
        source.pixels.fill(QRect(x, 0, 10, canvas.height()), Qt::blue);
    const TiledImage out = warbled(source, {.amount = 100, .waveLength = 400});
    EXPECT_FALSE(samePixels(out, source.pixels, canvas));
    for (int y = 0; y < canvas.height(); ++y)
        for (int x = 0; x < canvas.width(); ++x)
            ASSERT_EQ(out.pixel(x, y)[3], kChannelOne) << "at " << x << ", " << y;
}
