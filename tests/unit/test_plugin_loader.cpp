#include "IoTestSupport.h"

#include "core/document/Document.h"
#include "core/io/FileIo.h"
#include "core/io/FormatRegistry.h"
#include "core/io/PluginHost.h"
#include "core/io/PluginLoader.h"
#include "core/layers/Compositor.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QUuid>

#include <gtest/gtest.h>

#include <limits>
#include <optional>
#include <tuple>

using namespace doodlebold;
using namespace doodlebold::testing;

namespace {

// The helper the plugins run in, as this build made it.
const bool kHelperFound = (io::PluginHost::setHelperPath(QStringLiteral(DOODLEBOLD_PLUGIN_HOST)), true);

// These tests are about loading, so every plugin they meet was said yes to.
io::PluginChoice allowAll(const QString&) {
    return io::PluginChoice::Allowed;
}

QString exampleFolder() {
    return QStringLiteral(DOODLEBOLD_EXAMPLE_PLUGIN_DIR);
}

QString testPluginFolder(const char* name) {
    return QDir(QStringLiteral(DOODLEBOLD_TEST_PLUGIN_DIR)).filePath(QString::fromLatin1(name));
}

std::unique_ptr<FormatRegistry> builtInRegistry() {
    auto registry = std::make_unique<FormatRegistry>();
    registerBuiltInFormats(*registry);
    return registry;
}

using FormatSummary = std::tuple<QString, QString, QStringList, bool, bool>;

std::vector<FormatSummary> summaries(const FormatRegistry& registry) {
    std::vector<FormatSummary> out;
    for (const auto& f : registry.all())
        out.emplace_back(f->id(), f->name(), f->extensions(), f->canRead(), f->canWrite());
    return out;
}

QByteArray readAll(const QString& path) {
    QFile f(path);
    EXPECT_TRUE(f.open(QIODevice::ReadOnly)) << qPrintable(path);
    return f.readAll();
}

void writeAll(const QString& path, const QByteArray& bytes) {
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly)) << qPrintable(path);
    f.write(bytes);
}

LoadedDocument roundTrip(const FormatRegistry& registry, const DocumentContent& content, const QString& path) {
    const DocumentFormat* format = registry.forPath(path, true);
    EXPECT_NE(format, nullptr) << qPrintable(path);
    if (!format)
        return {};
    const auto saved = io::saveFile(content, path, *format);
    EXPECT_TRUE(saved.ok()) << (saved.ok() ? "" : qPrintable(saved.error().describe()));
    auto loaded = io::loadFile(path, registry);
    EXPECT_TRUE(loaded.ok()) << (loaded.ok() ? "" : qPrintable(loaded.error().describe()));
    return loaded.ok() ? loaded.value() : LoadedDocument{};
}

// Everything the plugin interface carries: a folder with a clipped layer and a layer with a mask, a hidden layer, blend modes,
// opacity, names, pixels up to the canvas's edge and an empty layer.
DocumentContent layeredContent() {
    DocumentContent c;
    LayerStack& s = c.state.layers;
    s = LayerStack(QSize(150, 100));

    LayerNode bottom = raster(s, QStringLiteral("Bottom"), BlendMode::Normal, 100);
    scribble(bottom.pixels = TiledImage(s.size()), QRect(0, 0, 150, 100), 11);
    s.insert(std::move(bottom), kNoLayer, -1);

    LayerNode folder = s.makeFolder(QStringLiteral("Mappe é中"));
    folder.props.mode = BlendMode::PassThrough;
    folder.props.opacity = 64;
    const LayerId folderId = s.insert(std::move(folder), kNoLayer, -1);

    LayerNode base = raster(s, QStringLiteral("Base"), BlendMode::Screen, 90);
    base.pixels = TiledImage(s.size());
    scribble(base.pixels, QRect(20, 30, 70, 50), 12);
    SelectionMask mask(s.size());
    mask.setUniform(0, 0, SelectionMask::kOne);
    std::vector<std::uint16_t> row(60);
    for (std::size_t i = 0; i < row.size(); ++i)
        row[i] = static_cast<std::uint16_t>(i * 1000);
    for (int y = 40; y < 70; ++y)
        mask.writeRow(y, 80, int(row.size()), row.data());
    mask.squeeze();
    base.mask = mask;
    s.insert(std::move(base), folderId, -1);

    LayerNode clipped = raster(s, QStringLiteral("Clipped"), BlendMode::Multiply, 55);
    clipped.pixels = TiledImage(s.size());
    scribble(clipped.pixels, QRect(100, 60, 50, 40), 13);
    clipped.props.clipping = true;
    clipped.mask = mask;
    clipped.props.maskEnabled = false;
    s.insert(std::move(clipped), folderId, -1);

    LayerNode hidden = raster(s, QStringLiteral("Hidden"), BlendMode::Overlay, 30);
    hidden.props.visible = false;
    hidden.pixels = TiledImage(s.size());
    s.insert(std::move(hidden), kNoLayer, -1);

    c.state.current = s.displayOrder().front()->props.id;
    c.state.background = CanvasBackground::fromPaper(QColor(250, 245, 230));
    c.resolution = 300.0;
    return c;
}

// The canvas's pixels only: a file keeps nothing outside it.
void expectSameOnCanvas(const TiledImage& a, const TiledImage& b) {
    ASSERT_EQ(a.size(), b.size());
    for (int y = 0; y < a.size().height(); ++y)
        for (int x = 0; x < a.size().width(); ++x)
            ASSERT_EQ(a.pixel(x, y), b.pixel(x, y)) << x << "," << y;
}

TiledImage flattenedOverTransparency(const DocumentContent& c) {
    std::vector<const LayerNode*> nodes;
    for (const LayerNode& n : c.state.layers.root().children)
        nodes.push_back(&n);
    return Compositor::flatten(nodes, c.size());
}

}

TEST(PluginLoader, TheExamplePluginJoinsOpenAndSave) {
    auto registry = builtInRegistry();
    const auto report = io::loadFormatPlugins(*registry, {exampleFolder()}, allowAll);
    EXPECT_EQ(report.loaded, QStringList{QStringLiteral("Farbfeld")});
    EXPECT_TRUE(report.notes.isEmpty()) << qPrintable(report.notes.join(QLatin1Char('\n')));
    for (const bool writing : {false, true}) {
        const DocumentFormat* format = registry->forPath(QStringLiteral("picture.ff"), writing);
        ASSERT_NE(format, nullptr);
        EXPECT_EQ(format->id(), QStringLiteral("farbfeld"));
        EXPECT_EQ(format->name(), QStringLiteral("Farbfeld image"));
    }
    EXPECT_TRUE(registry->openFilter().contains(QStringLiteral("Farbfeld image (*.ff)")));
    EXPECT_TRUE(registry->readableExtensions().contains(QStringLiteral("ff")));
}

TEST(PluginLoader, FarbfeldKeeps16Bits) {
    auto registry = builtInRegistry();
    io::loadFormatPlugins(*registry, {exampleFolder()}, allowAll);
    DocumentContent content = layeredContent();
    content.state.background.mode = BackgroundMode::TransparencyWhite;
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("picture.ff"));
    const LoadedDocument loaded = roundTrip(*registry, content, path);

    const QByteArray bytes = readAll(path);
    ASSERT_EQ(bytes.size(), 16 + 150 * 100 * 8);
    EXPECT_EQ(bytes.left(8), QByteArray("farbfeld"));
    EXPECT_EQ(bytes.mid(8, 8), QByteArray::fromHex("0000009600000064")) << "width and height, big-endian";

    ASSERT_EQ(loaded.content.state.layers.root().children.size(), 1u);
    EXPECT_TRUE(loaded.content.background().isTransparent());
    expectSameOnCanvas(loaded.content.state.layers.root().children[0].pixels, flattenedOverTransparency(content));
}

TEST(PluginLoader, OpaqueSavesOverBackground) {
    auto registry = builtInRegistry();
    io::loadFormatPlugins(*registry, {exampleFolder()}, allowAll);
    const DocumentContent content = layeredContent();
    QTemporaryDir dir;
    const LoadedDocument loaded = roundTrip(*registry, content, dir.filePath(QStringLiteral("picture.ff")));
    ASSERT_EQ(loaded.content.state.layers.root().children.size(), 1u);
    const TiledImage expected = Compositor::flattenOverPaper(content.state.layers, content.background().paperColor());
    expectSameOnCanvas(loaded.content.state.layers.root().children[0].pixels, expected);
}

// A plugin's composite of an animation shows a faded track as the canvas does (track opacity), as the built-in formats' do.
TEST(PluginLoader, CompositeFadesTracks) {
    auto registry = builtInRegistry();
    io::loadFormatPlugins(*registry, {exampleFolder()}, allowAll);
    Document doc(QSize(16, 16), Qt::white);
    ASSERT_TRUE(doc.fillLayer(doc.currentLayerId(), Qt::green));
    ASSERT_TRUE(doc.addTrack());
    ASSERT_TRUE(doc.fillLayer(doc.currentLayerId(), Qt::yellow));
    constexpr int kHalf = 50;  // percent
    ASSERT_TRUE(doc.setTrackOpacity(1, kHalf));
    QTemporaryDir dir;
    const LoadedDocument loaded = roundTrip(*registry, doc.content(), dir.filePath(QStringLiteral("animation.ff")));
    ASSERT_EQ(loaded.content.state.layers.root().children.size(), 1u);
    const std::array<Channel, 4> p = loaded.content.state.layers.root().children[0].pixels.pixel(4, 4);
    const QColor got = QColor::fromRgba64(p[0], p[1], p[2], p[3]);
    constexpr int kRounding = 2;  // 8-bit steps
    EXPECT_NEAR(got.red(), 128, kRounding);  // yellow at half over green
    EXPECT_NEAR(got.green(), 255, kRounding);
    EXPECT_NEAR(got.blue(), 0, kRounding);
}

TEST(PluginLoader, APluginFileIsRecognisedByItsContent) {
    auto registry = builtInRegistry();
    io::loadFormatPlugins(*registry, {exampleFolder()}, allowAll);
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("picture.ff"));
    roundTrip(*registry, layeredContent(), path);
    const QString renamed = dir.filePath(QStringLiteral("picture"));
    ASSERT_TRUE(QFile::rename(path, renamed));
    const auto loaded = io::loadFile(renamed, *registry);
    ASSERT_TRUE(loaded.ok()) << qPrintable(loaded.error().describe());
    EXPECT_EQ(loaded.value().content.size(), QSize(150, 100));
}

TEST(PluginLoader, LayerFieldsRoundTrip) {
    auto registry = builtInRegistry();
    const auto report = io::loadFormatPlugins(*registry, {testPluginFolder("layer_dump")}, allowAll);
    ASSERT_EQ(report.loaded, QStringList{QStringLiteral("Layer dump")});
    const DocumentContent content = layeredContent();
    QTemporaryDir dir;
    const LoadedDocument loaded = roundTrip(*registry, content, dir.filePath(QStringLiteral("layers.layerdump")));

    EXPECT_EQ(loaded.notes, QStringList{QStringLiteral("read by the layer dump plugin")});
    EXPECT_EQ(loaded.content.size(), content.size());
    EXPECT_EQ(loaded.content.state.background, content.state.background);
    EXPECT_DOUBLE_EQ(loaded.content.resolution, 300.0);
    const auto& a = content.state.layers.root().children;
    const auto& b = loaded.content.state.layers.root().children;
    ASSERT_EQ(a.size(), b.size());
    for (std::size_t i = 0; i < a.size(); ++i)
        expectSameNode(a[i], b[i], false);
    EXPECT_EQ(loaded.content.state.current, loaded.content.state.layers.displayOrder().front()->props.id) << "the top layer";
}

TEST(PluginLoader, UnknownModeIsNormal) {
    auto registry = builtInRegistry();
    io::loadFormatPlugins(*registry, {testPluginFolder("layer_dump")}, allowAll);
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("layers.layerdump"));
    roundTrip(*registry, layeredContent(), path);
    QByteArray bytes = readAll(path);
    ASSERT_EQ(bytes.count("multiply"), 1);
    writeAll(path, bytes.replace("multiply", "mulXiply"));

    const auto loaded = io::loadFile(path, *registry);
    ASSERT_TRUE(loaded.ok()) << qPrintable(loaded.error().describe());
    EXPECT_EQ(loaded.value().content.state.layers.root().children[1].children[1].props.mode, BlendMode::Normal);
    EXPECT_TRUE(loaded.value().notes.contains(QStringLiteral("Blend mode \"mulXiply\" is not available in Doodlebold; Normal is used.")));
}

TEST(PluginLoader, ADamagedFileIsAnErrorNotACrash) {
    auto registry = builtInRegistry();
    io::loadFormatPlugins(*registry, {testPluginFolder("layer_dump"), exampleFolder()}, allowAll);
    QTemporaryDir dir;
    for (const QString& name : {QStringLiteral("layers.layerdump"), QStringLiteral("picture.ff")}) {
        const QString path = dir.filePath(name);
        roundTrip(*registry, layeredContent(), path);
        const QByteArray bytes = readAll(path);
        for (const qsizetype keep : {qsizetype{0}, qsizetype{12}, qsizetype{40}, bytes.size() / 2, bytes.size() - 1}) {
            writeAll(path, bytes.left(keep));
            const auto loaded = io::loadFile(path, *registry);
            EXPECT_FALSE(loaded.ok()) << qPrintable(name) << " cut to " << keep;
        }
    }
}

TEST(PluginLoader, BrokenPluginsSkipped) {
    for (const char* name : {"no_entry", "future_version", "declines", "broken_formats"}) {
        SCOPED_TRACE(name);
        auto registry = builtInRegistry();
        const auto before = summaries(*registry);
        const auto report = io::loadFormatPlugins(*registry, {testPluginFolder(name)}, allowAll);
        EXPECT_TRUE(report.loaded.isEmpty());
        EXPECT_FALSE(report.notes.isEmpty());
        EXPECT_EQ(summaries(*registry), before);
    }
    auto registry = builtInRegistry();
    const auto future = io::loadFormatPlugins(*registry, {testPluginFolder("future_version")}, allowAll);
    ASSERT_EQ(future.notes.size(), 1);
    EXPECT_TRUE(future.notes[0].contains(QStringLiteral("built for plugin interface version 2"))) << qPrintable(future.notes[0]);
    const auto broken = io::loadFormatPlugins(*registry, {testPluginFolder("broken_formats")}, allowAll);
    EXPECT_EQ(broken.notes.size(), 2) << qPrintable(broken.notes.join(QLatin1Char('\n')));
}

TEST(PluginLoader, NonPluginSkipped) {
    QTemporaryDir dir;
#ifdef Q_OS_WIN
    const QString name = QStringLiteral("fake.dll");
#elif defined(Q_OS_MACOS)
    const QString name = QStringLiteral("fake.dylib");
#else
    const QString name = QStringLiteral("fake.so");
#endif
    writeAll(dir.filePath(name), "not a library");
    writeAll(dir.filePath(QStringLiteral("readme.txt")), "not looked at");
    auto registry = builtInRegistry();
    const auto before = summaries(*registry);
    const auto report = io::loadFormatPlugins(*registry, {dir.path(), dir.filePath(QStringLiteral("missing")), exampleFolder()}, allowAll);
    ASSERT_EQ(report.notes.size(), 1) << qPrintable(report.notes.join(QLatin1Char('\n')));
    EXPECT_TRUE(report.notes[0].contains(name));
    EXPECT_TRUE(report.notes[0].contains(QStringLiteral("the plugin can't be loaded"))) << "the helper says why, not only how it ended";
    EXPECT_EQ(report.loaded, QStringList{QStringLiteral("Farbfeld")}) << "the plugins after it still load";
    EXPECT_EQ(summaries(*registry).size(), before.size() + 1);
}

TEST(PluginLoader, BuiltInsKeepExtensions) {
    auto registry = builtInRegistry();
    const auto before = summaries(*registry);
    const QString png = registry->forPath(QStringLiteral("a.png"), false)->id();
    const auto report = io::loadFormatPlugins(*registry, {testPluginFolder("claims"), exampleFolder()}, allowAll);
    EXPECT_EQ(report.loaded, (QStringList{QStringLiteral("Bad"), QStringLiteral("Farbfeld")}));
    ASSERT_EQ(report.notes.size(), 1) << qPrintable(report.notes.join(QLatin1Char('\n')));
    EXPECT_TRUE(report.notes[0].contains(QStringLiteral(".png files stay with"))) << qPrintable(report.notes[0]);

    const auto after = summaries(*registry);
    ASSERT_EQ(after.size(), before.size() + 2);
    EXPECT_TRUE(std::equal(before.begin(), before.end(), after.begin())) << "the built-in formats as they were";
    EXPECT_EQ(registry->forPath(QStringLiteral("a.png"), false)->id(), png);
    EXPECT_EQ(registry->forPath(QStringLiteral("a.claimtest"), false)->id(), QStringLiteral("claims"));
}

TEST(PluginLoader, ThePluginInTwoFoldersLoadsOnce) {
    auto registry = builtInRegistry();
    const auto report = io::loadFormatPlugins(*registry, {exampleFolder(), exampleFolder()}, allowAll);
    EXPECT_EQ(report.loaded, QStringList{QStringLiteral("Farbfeld")});
    ASSERT_EQ(report.notes.size(), 1);
    EXPECT_TRUE(report.notes[0].contains(QStringLiteral("already loaded"))) << qPrintable(report.notes[0]);
    QTemporaryDir dir;
    EXPECT_EQ(roundTrip(*registry, layeredContent(), dir.filePath(QStringLiteral("picture.ff"))).content.size(), QSize(150, 100))
        << "the first copy still works";
}

// A plugin reads and writes the files opened and saved with it: none is loaded before they say yes to it, by its contents.
TEST(PluginLoader, OnlyAllowedPluginsAreLoaded) {
    const QString farbfeld = QDir(exampleFolder()).entryInfoList(QDir::Files).value(0).absoluteFilePath();
    const QString hash = io::pluginHash(farbfeld);
    ASSERT_EQ(hash.size(), 64) << "SHA-256, in hex";
    for (const io::PluginChoice choice : {io::PluginChoice::Unasked, io::PluginChoice::Refused}) {
        auto registry = builtInRegistry();
        const auto before = summaries(*registry);
        const auto report = io::loadFormatPlugins(*registry, {exampleFolder()}, [&](const QString&) { return choice; });
        EXPECT_TRUE(report.loaded.isEmpty());
        EXPECT_EQ(summaries(*registry), before) << "no format added";
        ASSERT_EQ(report.found.size(), 1u);
        EXPECT_EQ(report.found[0].hash, hash);
        EXPECT_EQ(report.found[0].choice, choice);
    }
    auto registry = builtInRegistry();
    const auto allowed = io::loadFormatPlugins(*registry, {exampleFolder()}, [&](const QString& h) {
        return h == hash ? io::PluginChoice::Allowed : io::PluginChoice::Unasked;
    });
    EXPECT_EQ(allowed.loaded, QStringList{QStringLiteral("Farbfeld")});
}

// A library left loaded can't be opened for writing on Windows, and a file that is no library at all is listed as readily: the files
// are only read.
TEST(PluginLoader, FindingLoadsNone) {
    QTemporaryDir dir;
    const QString farbfeld = QDir(exampleFolder()).entryInfoList(QDir::Files).value(0).absoluteFilePath();
    const QString copy = dir.filePath(QFileInfo(farbfeld).fileName());
    const QString broken = dir.filePath(QStringLiteral("zz-broken.") + QFileInfo(farbfeld).suffix());
    ASSERT_TRUE(QFile::copy(farbfeld, copy));
    writeAll(broken, "not a library");
    const auto found = io::findFormatPlugins({dir.path()}, [&](const QString& hash) {
        return hash == io::pluginHash(copy) ? io::PluginChoice::Allowed : io::PluginChoice::Unasked;
    });
    ASSERT_EQ(found.size(), 2u);
    EXPECT_EQ(found[0].path, copy);
    EXPECT_EQ(found[0].hash, io::pluginHash(farbfeld));
    EXPECT_EQ(found[0].choice, io::PluginChoice::Allowed);
    EXPECT_EQ(found[1].path, broken);
    EXPECT_EQ(found[1].choice, io::PluginChoice::Unasked);
    EXPECT_TRUE(QFile(copy).open(QIODevice::ReadWrite));
}

TEST(PluginLoader, AChangedFileIsAskedAboutAgain) {
    QTemporaryDir dir;
    const QString farbfeld = QDir(exampleFolder()).entryInfoList(QDir::Files).value(0).absoluteFilePath();
    const QString copy = dir.filePath(QFileInfo(farbfeld).fileName());
    ASSERT_TRUE(QFile::copy(farbfeld, copy));
    const QString was = io::pluginHash(copy);
    QFile file(copy);
    ASSERT_TRUE(file.open(QIODevice::Append));
    file.write("changed");
    file.close();
    EXPECT_NE(io::pluginHash(copy), was) << "a yes was for the file as it was";
}

// A crash in a plugin last time: it is kept from loading this time, till the user says whether to keep it off.
TEST(PluginLoader, APluginTheLastCrashWasInIsHeldBack) {
    const QString farbfeld = QDir(exampleFolder()).entryInfoList(QDir::Files).value(0).absoluteFilePath();
    const QString name = QFileInfo(farbfeld).fileName();
    const QString windowsReport = QStringLiteral("Crash: access violation 0xC0000005\nAt: %1+0x1A2B\nStack:\n  #0 %1+0x1A2B\n").arg(name);
    const QString linuxReport = QStringLiteral("Stack:\n/opt/doodlebold/plugins/%1(+0x1a2b)[0x7f00]\n").arg(name);
    EXPECT_EQ(io::pluginsNamedIn(windowsReport, {farbfeld}), QStringList{farbfeld});
    EXPECT_EQ(io::pluginsNamedIn(linuxReport, {farbfeld}), QStringList{farbfeld});
    EXPECT_TRUE(io::pluginsNamedIn(QStringLiteral("At: doodlebold.exe+0x10\n"), {farbfeld}).isEmpty());

    auto registry = builtInRegistry();
    const auto report = io::loadFormatPlugins(*registry, {exampleFolder()}, allowAll, {farbfeld});
    EXPECT_TRUE(report.loaded.isEmpty());
    ASSERT_EQ(report.found.size(), 1u);
    EXPECT_TRUE(report.found[0].heldBack);
}

namespace {

// The summary the loader gives the one plugin in `folder`, loading it as allowed. It comes from the load itself, not read back
// from the settings, which other tests running beside this one write too.
std::optional<io::PluginSummary> summaryOfLoaded(const QString& folder, io::PluginLoadReport* reportOut = nullptr) {
    auto registry = builtInRegistry();
    io::PluginLoadReport report = io::loadFormatPlugins(*registry, {folder}, allowAll);
    EXPECT_EQ(report.found.size(), 1u);
    if (report.found.empty())
        return std::nullopt;
    const std::optional<io::PluginSummary> summary = report.found[0].summary;
    if (reportOut)
        *reportOut = std::move(report);
    return summary;
}

}

// What a plugin said of itself is kept by its hash beside the user's choice, and forgotten with it. A made-up hash: no other test
// writes it.
TEST(PluginLoader, SummaryKeptByHash) {
    const QString hash = QStringLiteral("summary-round-trip-test");
    const io::PluginSummary summary{QStringLiteral("Kept"),
                                    QStringLiteral("Kept by its hash."),
                                    QStringLiteral("https://example.com/"),
                                    {QStringLiteral("Kept picture (.kept)")}};
    io::savePluginChoice(hash, QStringLiteral("/plugins/kept.so"), io::PluginChoice::Refused);
    io::savePluginSummary(hash, summary);
    EXPECT_EQ(io::savedPluginSummary(hash), summary);
    EXPECT_EQ(io::savedPluginChoice(hash), io::PluginChoice::Refused) << "beside the choice, not over it";
    io::savePluginChoice(hash, QStringLiteral("/plugins/kept.so"), io::PluginChoice::Unasked);
    EXPECT_EQ(io::savedPluginSummary(hash), std::nullopt);
}

// Options › Plugins shows what a plugin is while it is off: what it said of itself the last time it loaded is kept by its hash.
TEST(PluginLoader, DescriptionKeptByHash) {
    const auto summary = summaryOfLoaded(exampleFolder());
    ASSERT_TRUE(summary);
    EXPECT_EQ(summary->name, QStringLiteral("Farbfeld"));
    EXPECT_TRUE(summary->description.startsWith(QStringLiteral("Opens and saves farbfeld pictures")));
    EXPECT_EQ(summary->sourceUrl, QStringLiteral("https://github.com/doodlebold/doodlebold/tree/main/plugins/examples/farbfeld"));
    EXPECT_EQ(summary->formats, QStringList{QStringLiteral("Farbfeld image (.ff)")});
}

TEST(PluginLoader, APluginsOwnTextsArriveAsItGaveThem) {
    const auto described = summaryOfLoaded(testPluginFolder("described"));
    ASSERT_TRUE(described);
    EXPECT_EQ(described->name, QStringLiteral("Described & test"));
    EXPECT_EQ(described->description, QStringLiteral("Reads <b>nothing</b> & says so.")) << "shown later as plain text";
    EXPECT_EQ(described->sourceUrl, QStringLiteral("https://example.com/described?a=1&b=2"));
    const auto plain = summaryOfLoaded(testPluginFolder("plain_source"));
    ASSERT_TRUE(plain);
    EXPECT_EQ(plain->sourceUrl, QStringLiteral("javascript:alert(1)")) << "the page decides it isn't a link";
}

// The SAI plugin and every other built before the description fields keep loading: what lies past their struct isn't read.
TEST(PluginLoader, OldPluginLoadsBare) {
    io::PluginLoadReport report;
    const auto summary = summaryOfLoaded(testPluginFolder("old_size"), &report);
    EXPECT_EQ(report.loaded, QStringList{QStringLiteral("Described & test")});
    EXPECT_TRUE(report.notes.isEmpty()) << qPrintable(report.notes.join(QLatin1Char('\n')));
    ASSERT_TRUE(summary);
    EXPECT_TRUE(summary->description.isEmpty());
    EXPECT_TRUE(summary->sourceUrl.isEmpty());
    EXPECT_EQ(summary->formats, QStringList{QStringLiteral("Described test (.describedtest)")});
}

// One never loaded has no summary: its code can't run before the user allows it. A copy with bytes of its own, so its hash is one
// no other test has loaded.
TEST(PluginLoader, APluginNeverLoadedHasNoSummary) {
    QTemporaryDir dir;
    const QString plugin = QDir(testPluginFolder("described")).entryInfoList(QDir::Files).value(0).absoluteFilePath();
    const QString copy = dir.filePath(QFileInfo(plugin).fileName());
    ASSERT_TRUE(QFile::copy(plugin, copy));
    QFile file(copy);
    ASSERT_TRUE(file.open(QIODevice::Append));
    file.write(QUuid::createUuid().toByteArray());
    file.close();
    const auto found = io::findFormatPlugins({dir.path()}, [](const QString&) { return io::PluginChoice::Unasked; });
    ASSERT_EQ(found.size(), 1u);
    EXPECT_EQ(found[0].summary, std::nullopt);
}

// A plugin is given a layer mask's canvas part alone: what a mask keeps past the canvas is Doodlebold's own.
TEST(PluginLoader, MaskGoesOutAsItsCanvas) {
    auto registry = builtInRegistry();
    io::loadFormatPlugins(*registry, {testPluginFolder("layer_dump")}, allowAll);
    DocumentContent content = layeredContent();
    LayerNode& base = content.state.layers.root().children[1].children[0];
    ASSERT_TRUE(base.mask);
    base.mask->keepOffCanvas();
    base.mask->setUniform(-1, 0, SelectionMask::kOne);  // a tile wholly past the canvas's left edge
    ASSERT_TRUE(base.mask->holdsOffCanvas());
    QTemporaryDir dir;
    const LoadedDocument loaded = roundTrip(*registry, content, dir.filePath(QStringLiteral("layers.layerdump")));
    const LayerNode& back = loaded.content.state.layers.root().children[1].children[0];
    ASSERT_TRUE(back.mask);
    EXPECT_EQ(*back.mask, base.mask->onCanvas());
}

// A plugin built against the header as it was before text layers (plugins/header-before-text) still reads and writes every layer
// field, of every layer: text added nothing to the layer struct, so its layer array steps as it did.
TEST(PluginLoader, OldHeaderPluginRoundTrips) {
    auto registry = builtInRegistry();
    const auto report = io::loadFormatPlugins(*registry, {testPluginFolder("old_layer_dump")}, allowAll);
    ASSERT_EQ(report.loaded, QStringList{QStringLiteral("Layer dump")});
    const DocumentContent content = layeredContent();
    QTemporaryDir dir;
    const LoadedDocument loaded = roundTrip(*registry, content, dir.filePath(QStringLiteral("layers.layerdump")));
    const auto& a = content.state.layers.root().children;
    const auto& b = loaded.content.state.layers.root().children;
    ASSERT_EQ(a.size(), b.size());
    for (std::size_t i = 0; i < a.size(); ++i)
        expectSameNode(a[i], b[i], false);
}

// Through the helper, a text layer reaches a writing plugin as a pixel layer, and comes back as one.
TEST(PluginLoader, TextLayerSavesAsPixelLayer) {
    auto registry = builtInRegistry();
    io::loadFormatPlugins(*registry, {testPluginFolder("layer_dump")}, allowAll);
    DocumentContent content = layeredContent();
    LayerStack& s = content.state.layers;
    TextContent words;
    words.insert(0, QStringLiteral("words"), TextStyle{});
    LayerNode text = s.makeText(QStringLiteral("Words"), words);
    text.props.opacity = 70;
    s.insert(std::move(text), kNoLayer, -1);
    QTemporaryDir dir;
    const LoadedDocument loaded = roundTrip(*registry, content, dir.filePath(QStringLiteral("text.layerdump")));
    ASSERT_EQ(loaded.content.state.layers.root().children.size(), s.root().children.size());
    const LayerNode& back = loaded.content.state.layers.root().children.back();
    EXPECT_EQ(back.props.kind, LayerKind::Raster);
    EXPECT_FALSE(back.text);
    EXPECT_EQ(back.props.name, QStringLiteral("Words"));
    EXPECT_EQ(back.props.opacity, 70);
}

namespace {

// A .layerdump file (tests/plugins/layer_dump.c) of one fully transparent layer over all of a `side` × `side` canvas of `ppi`: its
// plane is side² × 8 bytes as it crosses from the helper, though its layer keeps no tiles.
QByteArray transparentLayerDump(std::int32_t side, double ppi = 0.0) {
    QByteArray b("LAYRDUMP");
    const auto putI32 = [&b](std::int32_t v) { b.append(reinterpret_cast<const char*>(&v), sizeof v); };
    putI32(side), putI32(side);
    b.append(reinterpret_cast<const char*>(&ppi), sizeof ppi);
    b.append(4, char(-1));  // a white background
    putI32(1);
    const std::int32_t numbers[16] = {DOODLEBOLD_LAYER_PIXELS, -1, 100, 1, 0, 0, 0, side, side, 0, 0, 0, 0, 0, 0, 0};
    for (const std::int32_t n : numbers)
        putI32(n);
    putI32(0), putI32(0);  // no name, no blend key
    b.append(QByteArray(qsizetype(side) * side * 4 * qsizetype(sizeof(std::uint16_t)), '\0'));
    return b;
}

}

// The pixels a helper sends are held to the read's decode budget before the program makes room for them: a helper may say a layer
// is any size. A transparent layer keeps no tiles, so only the plane itself counts against the budget here.
TEST(PluginLoader, PlaneTakesBudgetFirst) {
    constexpr std::int32_t kSide = 1024;                  // an 8 MiB plane
    constexpr std::int64_t kSmallBudget = std::int64_t{1} << 20;  // 1 MiB
    auto registry = builtInRegistry();
    io::loadFormatPlugins(*registry, {testPluginFolder("layer_dump")}, allowAll);
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("clear.layerdump"));
    writeAll(path, transparentLayerDump(kSide));
    EXPECT_TRUE(io::loadFile(path, *registry).ok()) << "within the machine's budget";

    struct BudgetOf {
        explicit BudgetOf(std::int64_t bytes) { file_limits::decodeBudgetOverride() = bytes; }
        ~BudgetOf() { file_limits::decodeBudgetOverride() = 0; }
    } smallBudget(kSmallBudget);
    const auto loaded = io::loadFile(path, *registry);
    ASSERT_FALSE(loaded.ok());
    EXPECT_EQ(loaded.error().kind, FileError::Kind::TooLarge);
    EXPECT_TRUE(loaded.error().describe().contains(QStringLiteral("(layer 1)"))) << qPrintable(loaded.error().describe());
}

// A resolution a .doodle file couldn't hold, which a plugin sets, leaves the program's default: the picture can be saved and opened
// again.
TEST(PluginLoader, OddResolutionIsDefault) {
    constexpr std::int32_t kSide = 8;
    auto registry = builtInRegistry();
    io::loadFormatPlugins(*registry, {testPluginFolder("layer_dump")}, allowAll);
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("ppi.layerdump"));
    const auto resolutionOf = [&](double ppi) {
        writeAll(path, transparentLayerDump(kSide, ppi));
        const auto loaded = io::loadFile(path, *registry);
        EXPECT_TRUE(loaded.ok()) << ppi;
        return loaded.ok() ? loaded.value().content.resolution : 0.0;
    };
    for (const double odd : {std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN(), 1e300, 100000.5, 0.5, 0.0, -300.0})
        EXPECT_EQ(resolutionOf(odd), kDefaultResolution) << odd;
    for (const double fine : {1.0, 300.0, 100000.0})
        EXPECT_EQ(resolutionOf(fine), fine);
}
