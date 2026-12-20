// Text layers from format plugins (format_plugin.h's add_text_layer): in this process, where PluginFormat alone checks them, and
// through the helper (tests/plugins/text_plugin.c), where both ends do.
#include "core/document/DocumentContent.h"
#include "core/io/FileIo.h"
#include "core/io/FormatRegistry.h"
#include "core/io/PluginFormat.h"
#include "core/io/PluginHost.h"
#include "core/io/PluginLoader.h"
#include "plugin_host/PluginHostProtocol.h"

#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include <cmath>
#include <cstddef>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <vector>

using namespace doodlebold;

namespace {

const bool kHelperFound = (io::PluginHost::setHelperPath(QStringLiteral(DOODLEBOLD_PLUGIN_HOST)), true);

io::PluginChoice allowAll(const QString&) {
    return io::PluginChoice::Allowed;
}

QString testPluginFolder(const char* name) {
    return QDir(QStringLiteral(DOODLEBOLD_TEST_PLUGIN_DIR)).filePath(QString::fromLatin1(name));
}

// ---- What text_plugin.c sends, and what the document should hold of it ----

constexpr double kTitleX = 12.5, kTitleY = 40.25;
constexpr int kMaskX = 10, kMaskY = 20, kMaskWidth = 4, kMaskHeight = 3;
constexpr std::uint16_t kMaskStep = 4000;  // each of the mask's values is its index times this
constexpr double kEmptyTextX = 150.0;

doodlebold_text_run runOf(const char* text, const char* font, double size, std::uint8_t r, std::uint8_t g, std::uint8_t b) {
    doodlebold_text_run run{};
    run.struct_size = sizeof run;
    run.text = text;
    run.font = font;
    run.size_px = size;
    run.colour[0] = r, run.colour[1] = g, run.colour[2] = b;
    return run;
}

// The title's runs, as text_plugin.c gives them: three styles, and an empty run that should be skipped.
std::vector<doodlebold_text_run> titleRuns() {
    std::vector<doodlebold_text_run> runs{runOf("H\xC3\xA9llo ", "", 24.0, 255, 0, 0),
                                          runOf("w\xC3\xB6rld\n", "DejaVu Sans", 37.5, 0, 128, 0), runOf("", nullptr, 99.0, 1, 2, 3),
                                          runOf("\xE4\xB8\xAD\xE6\x96\x87 \xF0\x9F\x98\x80", "Cascadia Code", 12.0, 0, 0, 255)};
    runs[0].bold = 1;
    runs[1].italic = 1;
    return runs;
}

doodlebold_text textOf(const std::vector<doodlebold_text_run>& runs) {
    doodlebold_text t{};
    t.struct_size = sizeof t;
    t.run_count = static_cast<std::uint32_t>(runs.size());
    t.runs = runs.empty() ? nullptr : runs.data();
    return t;
}

TextContent expectedTitle() {
    TextStyle hello, world, chinese;
    hello.sizePx = 24.0, hello.bold = true, hello.colour = QColor(255, 0, 0);
    world.font = QStringLiteral("DejaVu Sans"), world.sizePx = 37.5, world.italic = true, world.colour = QColor(0, 128, 0);
    chinese.font = QStringLiteral("Cascadia Code"), chinese.sizePx = 12.0, chinese.colour = QColor(0, 0, 255);
    TextContent t;
    t.origin = QPointF(kTitleX, kTitleY);
    t.fitToPixelGrid = true;
    t.runs = {{QStringLiteral(u"Héllo "), hello}, {QStringLiteral(u"wörld\n"), world}, {QStringLiteral(u"中文 😀"), chinese}};
    t.emptyStyle = hello;  // the first run's, as the text tool leaves it
    return t;
}

std::vector<std::uint16_t> titleMask() {
    std::vector<std::uint16_t> mask(std::size_t(kMaskWidth) * kMaskHeight);
    for (std::size_t i = 0; i < mask.size(); ++i)
        mask[i] = static_cast<std::uint16_t>(i * kMaskStep);
    return mask;
}

doodlebold_layer layerOf(std::int32_t kind, std::int32_t parent, const char* name) {
    doodlebold_layer l{};
    l.struct_size = sizeof l;
    l.kind = kind;
    l.parent = parent;
    l.name = name;
    l.opacity = 100;
    l.visible = 1;
    return l;
}

// text_plugin.c's folder and title, added through `host`.
std::int32_t addWordsAndTitle(const doodlebold_read_host* host) {
    const doodlebold_layer words = layerOf(DOODLEBOLD_LAYER_FOLDER, -1, "Words");
    const std::int32_t folder = host->add_layer(host->context, &words);
    const std::vector<doodlebold_text_run> runs = titleRuns();
    doodlebold_text t = textOf(runs);
    t.origin_x = kTitleX, t.origin_y = kTitleY;
    t.fit_to_pixel_grid = 1;
    const std::vector<std::uint16_t> mask = titleMask();
    doodlebold_layer title = layerOf(DOODLEBOLD_LAYER_TEXT, folder, "Title");
    title.blend_mode = "multiply";
    title.opacity = 80;
    title.clipping = 1;
    title.has_mask = 1;
    title.mask_enabled = 1;
    title.mask_x = kMaskX, title.mask_y = kMaskY, title.mask_width = kMaskWidth, title.mask_height = kMaskHeight;
    title.mask_outside = 65535;
    title.mask = mask.data();
    title.mask_stride = kMaskWidth * sizeof(std::uint16_t);
    return host->add_text_layer(host->context, &title, &t);
}

void expectTitle(const LayerNode& folder) {
    EXPECT_EQ(folder.props.name, QStringLiteral("Words"));
    ASSERT_EQ(folder.children.size(), 1u);
    const LayerNode& title = folder.children[0];
    ASSERT_TRUE(title.isText());
    ASSERT_TRUE(title.text);
    EXPECT_TRUE(*title.text == expectedTitle());
    EXPECT_EQ(title.props.name, QStringLiteral("Title"));
    EXPECT_EQ(title.props.mode, BlendMode::Multiply);
    EXPECT_EQ(title.props.opacity, 80);
    EXPECT_TRUE(title.props.visible);
    EXPECT_TRUE(title.props.clipping);
    EXPECT_TRUE(title.props.maskEnabled);
    ASSERT_TRUE(title.mask);
    const std::vector<std::uint16_t> mask = titleMask();
    for (int y = 0; y < kMaskHeight; ++y)
        for (int x = 0; x < kMaskWidth; ++x)
            EXPECT_EQ(title.mask->at(kMaskX + x, kMaskY + y), mask[std::size_t(y) * kMaskWidth + x]) << x << "," << y;
    EXPECT_EQ(title.mask->at(0, 0), 65535) << "outside the mask's rectangle";
}

void expectEmptyText(const LayerNode& n) {
    ASSERT_TRUE(n.isText());
    ASSERT_TRUE(n.text);
    TextContent empty;
    empty.origin = QPointF(kEmptyTextX, 0.0);
    empty.vertical = true;
    EXPECT_TRUE(*n.text == empty);
    EXPECT_EQ(n.props.name, QStringLiteral("Text1"));
    EXPECT_FALSE(n.props.visible);
}

// text_plugin.c's "Limits": the most runs and the most text, bold every other run, so none join.
void expectLimits(const LayerNode& n) {
    ASSERT_TRUE(n.text);
    EXPECT_EQ(n.props.name, QStringLiteral("Limits"));
    ASSERT_EQ(n.text->runs.size(), std::size_t{DOODLEBOLD_MOST_TEXT_RUNS});
    EXPECT_EQ(n.text->length(), int(DOODLEBOLD_MOST_TEXT_BYTES));
    EXPECT_FALSE(n.text->runs[0].style.bold);
    EXPECT_TRUE(n.text->runs[1].style.bold);
    EXPECT_EQ(n.text->runs[1].style.font, QString(DOODLEBOLD_MOST_FONT_BYTES, QLatin1Char('f')));
}

// ---- A plugin in this process ----

std::function<int(const doodlebold_read_host*)> g_read;
std::function<int(const doodlebold_write_host*)> g_write;

int readThrough(const doodlebold_read_host* host) {
    return g_read(host);
}

int writeThrough(const doodlebold_write_host* host) {
    return g_write(host);
}

PluginFormat inProcessPlugin() {
    doodlebold_format f{};
    f.struct_size = sizeof f;
    f.id = "text-test";
    f.name = "Text test";
    f.extensions = "texttest";
    f.read = readThrough;
    f.write = writeThrough;
    return PluginFormat(nullptr, f, {QStringLiteral("texttest")});
}

FileResult<LoadedDocument> readWith(std::function<int(const doodlebold_read_host*)> read) {
    g_read = std::move(read);
    const PluginFormat plugin = inProcessPlugin();
    QBuffer buf;
    buf.setData("anything");
    buf.open(QIODevice::ReadOnly);
    auto result = plugin.read(buf);
    g_read = nullptr;  // it may refer to the caller's variables
    return result;
}

void startCanvas(const doodlebold_read_host* host) {
    const std::uint8_t white[4] = {255, 255, 255, 255};
    host->set_canvas(host->context, 200, 100, 0.0, white);
}

// A good one-run text, spoilt by `spoil` in one way.
struct OneRun {
    doodlebold_layer layer = layerOf(DOODLEBOLD_LAYER_TEXT, -1, "spoilt");
    std::vector<doodlebold_text_run> runs{runOf("a", nullptr, 10.0, 0, 0, 0)};
    doodlebold_text text = textOf(runs);
};

struct BadText {
    const char* what;
    std::function<void(OneRun&)> spoil;
};

// Kept while the cases run: what their runs point to.
const std::string kTooMuchText(DOODLEBOLD_MOST_TEXT_BYTES + 1, 'a');
const std::string kTooLongFont(DOODLEBOLD_MOST_FONT_BYTES + 1, 'f');

std::vector<BadText> badTexts() {
    return {
        {"pixels kind", [](OneRun& o) { o.layer.kind = DOODLEBOLD_LAYER_PIXELS; }},
        {"too many runs",
         [](OneRun& o) {
             const doodlebold_text_run run = o.runs[0];
             o.runs.assign(DOODLEBOLD_MOST_TEXT_RUNS + 1, run);
             o.text = textOf(o.runs);
         }},
        {"too much text", [](OneRun& o) { o.runs[0].text = kTooMuchText.c_str(); }},
        {"too much text in two runs",
         [](OneRun& o) {
             const doodlebold_text_run run = o.runs[0];
             o.runs.assign(2, run);
             o.runs[0].text = kTooMuchText.c_str() + 2;  // one short of the limit, then two more
             o.runs[1].text = "aa";
             o.text = textOf(o.runs);
         }},
        {"too long a font", [](OneRun& o) { o.runs[0].font = kTooLongFont.c_str(); }},
        {"a lone continuation byte", [](OneRun& o) { o.runs[0].text = "a\x80z"; }},
        {"a cut-off character", [](OneRun& o) { o.runs[0].text = "a\xE2\x82"; }},
        {"an overlong slash", [](OneRun& o) { o.runs[0].text = "\xC0\xAF"; }},
        {"a surrogate", [](OneRun& o) { o.runs[0].text = "\xED\xA0\x80"; }},
        {"a font not UTF-8", [](OneRun& o) { o.runs[0].font = "\xFF"; }},
        {"a NaN size", [](OneRun& o) { o.runs[0].size_px = std::numeric_limits<double>::quiet_NaN(); }},
        {"an infinite size", [](OneRun& o) { o.runs[0].size_px = std::numeric_limits<double>::infinity(); }},
        {"a negative size", [](OneRun& o) { o.runs[0].size_px = -5.0; }},
        {"a zero size", [](OneRun& o) { o.runs[0].size_px = 0.0; }},
        {"too large a size",
         [](OneRun& o) { o.runs[0].size_px = std::nextafter(DOODLEBOLD_MOST_TEXT_SIZE, 2 * DOODLEBOLD_MOST_TEXT_SIZE); }},
        {"a NaN origin", [](OneRun& o) { o.text.origin_y = std::numeric_limits<double>::quiet_NaN(); }},
        {"an infinite origin", [](OneRun& o) { o.text.origin_x = -std::numeric_limits<double>::infinity(); }},
        {"too far an origin", [](OneRun& o) { o.text.origin_x = DOODLEBOLD_MOST_TEXT_ORIGIN + 1.0; }},
        {"runs missing", [](OneRun& o) { o.text.runs = nullptr; }},
        {"a run's text missing", [](OneRun& o) { o.runs[0].text = nullptr; }},
        {"a short run", [](OneRun& o) { o.runs[0].struct_size = static_cast<std::uint32_t>(offsetof(doodlebold_text_run, colour)); }},
        {"a short text", [](OneRun& o) { o.text.struct_size = static_cast<std::uint32_t>(offsetof(doodlebold_text, runs)); }},
        {"a short layer", [](OneRun& o) { o.layer.struct_size = static_cast<std::uint32_t>(offsetof(doodlebold_layer, mask_stride)); }},
    };
}

namespace pp = plugin_host;

// An AddTextLayer message's text, as a helper sends it: one run per entry of `texts`, each with these bytes as its text.
pp::Bytes textMessage(std::uint32_t count, const std::vector<std::string>& texts) {
    pp::Bytes b;
    b.put(1.0), b.put(2.0);
    b.put(std::uint8_t{0}), b.put(std::uint8_t{0});
    b.put(count);
    const std::uint8_t black[3] = {0, 0, 0};
    for (const std::string& text : texts) {
        b.put(static_cast<std::uint32_t>(text.size()));
        b.putBytes(text.data(), text.size());
        b.putText("");
        b.put(10.0);
        b.put(std::uint8_t{0}), b.put(std::uint8_t{0});
        b.putBytes(black, sizeof black);
        b.put(std::uint8_t{0});  // the size is the em
    }
    return b;
}

bool parses(pp::Bytes b) {
    pp::ReceivedText text;
    return pp::getTextContent(b, text);
}

}

TEST(PluginText, TextArrivesExactly) {
    const auto r = readWith([](const doodlebold_read_host* host) {
        startCanvas(host);
        return addWordsAndTitle(host) < 0 ? DOODLEBOLD_ERROR_CORRUPT : DOODLEBOLD_OK;
    });
    ASSERT_TRUE(r.ok()) << qPrintable(r.error().describe());
    const std::vector<LayerNode>& top = r.value().content.state.layers.root().children;
    ASSERT_EQ(top.size(), 1u);
    expectTitle(top[0]);
}

// Each spoilt text is refused, and the read goes on: the plugin may add the layer another way.
TEST(PluginText, BadTextIsRefused) {
    for (const BadText& bad : badTexts()) {
        SCOPED_TRACE(bad.what);
        std::int32_t added = 0;
        const auto r = readWith([&](const doodlebold_read_host* host) {
            startCanvas(host);
            OneRun o;
            bad.spoil(o);
            added = host->add_text_layer(host->context, &o.layer, &o.text);
            const doodlebold_layer folder = layerOf(DOODLEBOLD_LAYER_FOLDER, -1, "instead");
            return host->add_layer(host->context, &folder) < 0 ? DOODLEBOLD_ERROR_CORRUPT : DOODLEBOLD_OK;
        });
        EXPECT_EQ(added, -1);
        ASSERT_TRUE(r.ok()) << qPrintable(r.error().describe());
        EXPECT_EQ(r.value().content.state.layers.root().children.size(), 1u);
    }
}

// The limits themselves are taken: the most runs, the most text and the longest font, at the largest size and the farthest origin.
TEST(PluginText, TextAtTheLimitsIsTaken) {
    const std::string runText(DOODLEBOLD_MOST_TEXT_BYTES / DOODLEBOLD_MOST_TEXT_RUNS, 'a');
    const std::string longestFont(DOODLEBOLD_MOST_FONT_BYTES, 'f');
    const auto r = readWith([&](const doodlebold_read_host* host) {
        startCanvas(host);
        OneRun o;
        o.runs.assign(DOODLEBOLD_MOST_TEXT_RUNS, runOf(runText.c_str(), longestFont.c_str(), DOODLEBOLD_MOST_TEXT_SIZE, 0, 0, 0));
        for (std::size_t i = 1; i < o.runs.size(); i += 2)
            o.runs[i].italic = 1;  // every other run: none join
        o.text = textOf(o.runs);
        o.text.origin_x = -DOODLEBOLD_MOST_TEXT_ORIGIN, o.text.origin_y = DOODLEBOLD_MOST_TEXT_ORIGIN;
        return host->add_text_layer(host->context, &o.layer, &o.text) < 0 ? DOODLEBOLD_ERROR_CORRUPT : DOODLEBOLD_OK;
    });
    ASSERT_TRUE(r.ok()) << qPrintable(r.error().describe());
    const LayerNode& n = r.value().content.state.layers.root().children.at(0);
    ASSERT_TRUE(n.text);
    EXPECT_EQ(n.text->runs.size(), std::size_t{DOODLEBOLD_MOST_TEXT_RUNS});
    EXPECT_EQ(n.text->length(), int(DOODLEBOLD_MOST_TEXT_BYTES));
}

// What the SAI plugin sends (sai2-text-needs.md), each kept exactly. A text layer of one run of `text`, in `font` at `size` px,
// coloured `colour`, from a layer of `opacity` that is hidden.
std::optional<LayerNode> sentAs(const char* text, const char* font, double size, QColor colour = Qt::black, int opacity = 100) {
    const auto r = readWith([&](const doodlebold_read_host* host) {
        startCanvas(host);
        OneRun o;
        o.runs[0] = runOf(text, font, size, std::uint8_t(colour.red()), std::uint8_t(colour.green()), std::uint8_t(colour.blue()));
        o.layer.opacity = opacity;
        o.layer.visible = 0;
        return host->add_text_layer(host->context, &o.layer, &o.text) < 0 ? DOODLEBOLD_ERROR_CORRUPT : DOODLEBOLD_OK;
    });
    EXPECT_TRUE(r.ok()) << qPrintable(r.error().describe());
    if (!r.ok() || r.value().content.state.layers.root().children.empty())
        return std::nullopt;
    return r.value().content.state.layers.root().children[0];
}

TEST(PluginText, FractionalSizeArrives) {
    for (const double size : {37.5, 12.25, 0.01}) {
        const auto n = sentAs("a", nullptr, size);
        ASSERT_TRUE(n && n->text);
        EXPECT_EQ(n->text->runs.at(0).style.sizePx, size);
    }
}

// Each run names its own font, kept as named whether installed or not: drawing falls back as for the text tool's own layers
// (TextLayers.MissingPluginFontFallsBack).
TEST(PluginText, SeveralFontsArriveAsNamed) {
    const std::vector<doodlebold_text_run> runs{runOf("a", "DejaVu Sans", 20.0, 0, 0, 0), runOf("b", "Cascadia Code", 20.0, 0, 0, 0),
                                                runOf("c", "", 20.0, 0, 0, 0), runOf("d", nullptr, 20.0, 0, 0, 0)};
    const auto r = readWith([&](const doodlebold_read_host* host) {
        startCanvas(host);
        OneRun o;
        o.text = textOf(runs);
        return host->add_text_layer(host->context, &o.layer, &o.text) < 0 ? DOODLEBOLD_ERROR_CORRUPT : DOODLEBOLD_OK;
    });
    ASSERT_TRUE(r.ok()) << qPrintable(r.error().describe());
    const TextContent& t = *r.value().content.state.layers.root().children.at(0).text;
    ASSERT_EQ(t.runs.size(), 3u) << "the two runs of the system's font join";
    EXPECT_EQ(t.runs[0].style.font, QStringLiteral("DejaVu Sans"));
    EXPECT_EQ(t.runs[1].style.font, QStringLiteral("Cascadia Code"));
    EXPECT_TRUE(t.runs[2].style.font.isEmpty());
    EXPECT_EQ(t.runs[2].text, QStringLiteral("cd"));
}

TEST(PluginText, LineBreaksAndEmojiArrive) {
    const auto n = sentAs("one\ntwo \xF0\x9F\x98\x80\nthree", nullptr, 20.0);
    ASSERT_TRUE(n && n->text);
    EXPECT_EQ(n->text->plainText(), QStringLiteral(u"one\ntwo 😀\nthree"));
    EXPECT_EQ(n->text->length(), 16) << "the emoji is two UTF-16 code units";
}

// Colour is opaque RGB; the layer's opacity and visibility apply as for any layer.
TEST(PluginText, OpaqueColourKeepsOpacity) {
    const auto n = sentAs("a", nullptr, 20.0, QColor(255, 255, 255), 40);
    ASSERT_TRUE(n && n->text);
    EXPECT_EQ(n->text->runs.at(0).style.colour, QColor(255, 255, 255));
    EXPECT_EQ(n->text->runs.at(0).style.colour.alpha(), 255);
    EXPECT_EQ(n->props.opacity, 40);
    EXPECT_FALSE(n->props.visible);
}

TEST(PluginText, AddLayerRefusesTextKind) {
    std::int32_t added = 0;
    const auto r = readWith([&](const doodlebold_read_host* host) {
        startCanvas(host);
        const doodlebold_layer text = layerOf(DOODLEBOLD_LAYER_TEXT, -1, "text");
        added = host->add_layer(host->context, &text);
        const doodlebold_layer folder = layerOf(DOODLEBOLD_LAYER_FOLDER, -1, "instead");
        return host->add_layer(host->context, &folder) < 0 ? DOODLEBOLD_ERROR_CORRUPT : DOODLEBOLD_OK;
    });
    EXPECT_EQ(added, -1);
    EXPECT_TRUE(r.ok());
}

// Unnamed text layers are named as the text tool names them, around the names the file gives.
TEST(PluginText, UnnamedTextIsNamedText) {
    const auto r = readWith([](const doodlebold_read_host* host) {
        startCanvas(host);
        OneRun o;
        o.layer.name = nullptr;
        host->add_text_layer(host->context, &o.layer, &o.text);  // Text1
        o.layer.name = "Text2";
        host->add_text_layer(host->context, &o.layer, &o.text);
        o.layer.name = "";
        host->add_text_layer(host->context, &o.layer, &o.text);  // Text3: Text2 is the file's
        return DOODLEBOLD_OK;
    });
    ASSERT_TRUE(r.ok()) << qPrintable(r.error().describe());
    QStringList names;
    for (const LayerNode& n : r.value().content.state.layers.root().children)
        names << n.props.name;
    EXPECT_EQ(names, (QStringList{"Text1", "Text2", "Text3"}));
}

// Writing has no text: a text layer goes out as a pixel layer, as before text could come in.
TEST(PluginText, TextLayersWriteAsPixels) {
    DocumentContent content;
    LayerStack& s = content.state.layers;
    s = LayerStack(QSize(50, 40));
    s.insert(s.makeRaster(QStringLiteral("Paint")), kNoLayer, -1);
    s.insert(s.makeText(QStringLiteral("Words"), expectedTitle()), kNoLayer, -1);
    std::vector<std::int32_t> kinds;
    QStringList names;
    g_write = [&](const doodlebold_write_host* host) {
        for (std::uint32_t i = 0; i < host->layer_count; ++i) {
            kinds.push_back(host->layers[i].kind);
            names << QString::fromUtf8(host->layers[i].name);
        }
        return DOODLEBOLD_OK;
    };
    const PluginFormat plugin = inProcessPlugin();
    QBuffer buf;
    buf.open(QIODevice::WriteOnly);
    const bool written = plugin.write(content, buf, {}).ok();
    g_write = nullptr;
    ASSERT_TRUE(written);
    EXPECT_EQ(kinds, (std::vector<std::int32_t>{DOODLEBOLD_LAYER_PIXELS, DOODLEBOLD_LAYER_PIXELS}));
    EXPECT_EQ(names, (QStringList{"Paint", "Words"}));
}

// Through the helper: the text arrives as it was sent, and every bad text is refused, whichever end refuses it.
// text_plugin.c's document, read through the helper from the plugin in `folder`, with every bad text it tried refused.
std::vector<LayerNode> textPluginLayers(const char* folder) {
    EXPECT_TRUE(kHelperFound);
    FormatRegistry registry;
    const auto report = io::loadFormatPlugins(registry, {testPluginFolder(folder)}, allowAll);
    EXPECT_EQ(report.loaded, QStringList{QStringLiteral("Text layers")});
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("a.textlayers"));
    QFile f(path);
    EXPECT_TRUE(f.open(QIODevice::WriteOnly));
    f.write("anything");
    f.close();
    const auto loaded = io::loadFile(path, registry);
    EXPECT_TRUE(loaded.ok()) << (loaded.ok() ? "" : qPrintable(loaded.error().describe()));
    if (!loaded.ok())
        return {};
    QStringList refused;
    for (const char* what : {"text through add_layer", "pixels through add_text_layer", "too many runs", "too much text", "too long a font",
                             "a lone continuation byte", "a cut-off character", "a font not UTF-8", "a NaN size", "a negative size",
                             "a zero size", "too large a size", "an infinite origin", "too far an origin", "a short run", "a short text"})
        refused << QStringLiteral("refused: %1").arg(QString::fromLatin1(what));
    EXPECT_EQ(loaded.value().notes, refused);
    return loaded.value().content.state.layers.root().children;
}

TEST(PluginText, HelperCarriesTextExactly) {
    const std::vector<LayerNode> top = textPluginLayers("text_layers");
    ASSERT_EQ(top.size(), 4u);
    expectTitle(top[0]);
    expectEmptyText(top[1]);
    expectLimits(top[2]);
    // Without fonts, a size that is the font's height can't be measured, and stays as it came (TextLayers.HelperCarriesHeightSize
    // measures it).
    ASSERT_TRUE(top[3].text);
    EXPECT_EQ(top[3].props.name, QStringLiteral("Height"));
    EXPECT_EQ(top[3].text->plainText(), QStringLiteral("one\ntwo"));
}

// A plugin built against the header before size_is_height: its runs are shorter, and everything arrives as before.
TEST(PluginText, OldHeaderRunsStillWork) {
    const std::vector<LayerNode> top = textPluginLayers("old_text_layers");
    ASSERT_EQ(top.size(), 3u);
    expectTitle(top[0]);
    expectEmptyText(top[1]);
    expectLimits(top[2]);
}

// The helper's message says, for each run, whether its size is the font's height: never for a run that stops short of the field.
TEST(PluginText, MessageCarriesSizeIsHeight) {
    const auto received = [](const std::vector<doodlebold_text_run>& runs) {
        pp::Bytes b;
        pp::putTextContent(b, textOf(runs));
        pp::ReceivedText text;
        EXPECT_TRUE(pp::getTextContent(b, text));
        std::vector<std::int64_t> heights;
        for (const doodlebold_text_run& r : text.runs)
            heights.push_back(r.size_is_height);
        return heights;
    };
    std::vector<doodlebold_text_run> runs{runOf("a", nullptr, 20.0, 0, 0, 0), runOf("b", nullptr, 20.0, 0, 0, 0)};
    runs[0].size_is_height = 1;
    EXPECT_EQ(received(runs), (std::vector<std::int64_t>{1, 0}));
    std::vector<doodlebold_text_run> shortRun{runOf("a", nullptr, 20.0, 0, 0, 0)};
    shortRun[0].struct_size = static_cast<std::uint32_t>(pp::kFirstRunSize);
    shortRun[0].size_is_height = 1;  // past the run as its plugin made it: never read
    EXPECT_EQ(received(shortRun), std::vector<std::int64_t>{0});
}

// Doodlebold's own reading of the message, which a broken helper could send anything in: the counts are held before anything is
// kept, whatever the helper checked.
TEST(PluginText, MessageParserRefusesBadText) {
    EXPECT_TRUE(parses(textMessage(1, {"a"})));
    EXPECT_FALSE(parses(textMessage(DOODLEBOLD_MOST_TEXT_RUNS + 1, {}))) << "too many runs";
    EXPECT_FALSE(parses(textMessage(1, {std::string(DOODLEBOLD_MOST_TEXT_BYTES + 1, 'a')}))) << "one text too long";
    const std::string half(DOODLEBOLD_MOST_TEXT_BYTES / 2 + 1, 'a');
    EXPECT_FALSE(parses(textMessage(2, {half, half}))) << "too much text together";
    EXPECT_FALSE(parses(textMessage(1, {std::string("a\0b", 3)}))) << "a 0 byte in a text";
    pp::Bytes cut = textMessage(1, {"a"});
    cut.data().pop_back();
    EXPECT_FALSE(parses(std::move(cut))) << "the message ends too soon";
}
