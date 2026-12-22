#include "core/document/Document.h"
#include "core/io/ByteIO.h"
#include "core/io/DoodleFormat.h"
#include "core/io/FileIo.h"
#include "core/io/FileLimits.h"
#include "core/io/PluginFormat.h"
#include "core/io/PsdFormat.h"

#include <QBuffer>
#include <QFile>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <vector>

using namespace doodlebold;

namespace {

// The decode budget for one test, then the machine's again.
struct BudgetOf {
    explicit BudgetOf(std::int64_t bytes) { file_limits::decodeBudgetOverride() = bytes; }
    ~BudgetOf() { file_limits::decodeBudgetOverride() = 0; }
    BudgetOf(const BudgetOf&) = delete;
    BudgetOf& operator=(const BudgetOf&) = delete;
};

// A budget too small for one tile of 64 × 64 pixels.
constexpr std::int64_t kLessThanATile = 1024;

QByteArray written(const DocumentFormat& format, const DocumentContent& content) {
    QBuffer buf;
    buf.open(QIODevice::WriteOnly);
    const auto r = format.write(content, buf, {});
    EXPECT_TRUE(r.ok()) << qPrintable(r.ok() ? QString() : r.error().describe());
    return buf.data();
}

FileResult<LoadedDocument> readBack(const DocumentFormat& format, const QByteArray& bytes) {
    QBuffer buf;
    buf.setData(bytes);
    buf.open(QIODevice::ReadOnly);
    return format.read(buf);
}

// The layered files below: a canvas of kTilesAcross tiles each way, so a layer painted all over takes 8 MiB decoded and one with paint only in
// two corners 64 KiB, while both reach over the whole canvas.
constexpr int kTilesAcross = 16;
constexpr int kWideSide = kTilesAcross * Tile::kSize;
constexpr int kManyLayers = 40;
// Four painted layers' worth: past what the sparse ones keep (2.5 MiB) with room to decode each, and far under what their
// rectangles, or the painted ones, come to (320 MiB).
constexpr std::int64_t kFourPaintedLayers = std::int64_t{4} * kTilesAcross * kTilesAcross * std::int64_t{sizeof(Tile)};

// Everywhere: no two tiles of the file are equal. Copies: every layer is Everywhere's first one.
enum class Paint { Corners, Everywhere, Copies };

// The colour a tile of a layer painted all over has: red and green its column and row, blue the layer.
QColor tileColor(Paint paint, int layer, int tx, int ty) {
    return QColor(tx, ty, paint == Paint::Copies ? 0 : layer);
}

TiledImage paintedLayer(Paint paint, int layer) {
    TiledImage px(QSize(kWideSide, kWideSide));
    if (paint != Paint::Corners) {
        for (int ty = 0; ty < kTilesAcross; ++ty)
            for (int tx = 0; tx < kTilesAcross; ++tx)
                px.fill(TiledImage::tileRect(tx, ty), tileColor(paint, layer, tx, ty));
    } else {
        px.fill(QRect(0, 0, 1, 1), Qt::blue);
        px.fill(QRect(kWideSide - 1, kWideSide - 1, 1, 1), Qt::blue);
    }
    return px;
}

// Coverage that differs from pixel to pixel, so no tile of it is the shared full one.
SelectionMask unevenMask() {
    SelectionMask mask(QSize(kWideSide, kWideSide));
    std::vector<std::uint16_t> row(kWideSide);
    for (int x = 0; x < kWideSide; ++x)
        row[std::size_t(x)] = fromUnorm8(1 + x % 200);
    for (int y = 0; y < kWideSide; ++y)
        mask.writeRow(y, 0, kWideSide, row.data());
    return mask;
}

DocumentContent manyLayers(Paint paint, bool masked = false) {
    DocumentContent c;
    LayerStack& stack = c.state.layers;
    stack = LayerStack(QSize(kWideSide, kWideSide));
    for (int i = 0; i < kManyLayers; ++i) {
        LayerNode n = stack.makeRaster(stack.nextLayerName());
        n.pixels = paintedLayer(paint, i);
        if (masked)
            n.mask = unevenMask();
        c.state.current = stack.insert(std::move(n), kNoLayer, -1);
    }
    return c;
}

// Every layer of `content`, a file of Paint::Copies, holds the first one's tiles themselves and looks as it did.
void expectLayersShareTheirTiles(const DocumentContent& content) {
    const TiledImage whole = paintedLayer(Paint::Copies, 0);
    const std::vector<LayerNode>& layers = content.state.layers.root().children;
    ASSERT_EQ(layers.size(), std::size_t{kManyLayers});
    for (const LayerNode& layer : layers) {
        EXPECT_EQ(layer.pixels.toImage(), whole.toImage());
        for (int ty = 0; ty < kTilesAcross; ++ty)
            for (int tx = 0; tx < kTilesAcross; ++tx)
                ASSERT_EQ(layer.pixels.tile(tx, ty), layers.front().pixels.tile(tx, ty)) << tx << ", " << ty;
    }
}

void expectTooLarge(const FileResult<LoadedDocument>& r) {
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().kind, FileError::Kind::TooLarge);
}

DocumentContent painted() {
    Document doc(QSize(200, 150), Qt::white);
    EXPECT_TRUE(doc.fillLayer(doc.currentLayerId(), Qt::blue));
    return doc.content();
}

// A plugin's reader that adds one folder more than a file may hold, and says it went well.
int manyFolders(const doodlebold_read_host* host) {
    const std::uint8_t white[4] = {255, 255, 255, 255};
    host->set_canvas(host->context, 10, 10, 0.0, white);
    doodlebold_layer folder{};
    folder.struct_size = sizeof(doodlebold_layer);
    folder.kind = DOODLEBOLD_LAYER_FOLDER;
    folder.parent = -1;
    for (int i = 0; i <= file_limits::kMaxLayers; ++i)
        host->add_layer(host->context, &folder);
    return DOODLEBOLD_OK;
}

// A plugin's reader adding layers and folders, some named by the file and some not, folders inside folders, and names a new layer
// would otherwise start with: the names given where the file has none stay as LayerStack gives them.
int mixedLayers(const doodlebold_read_host* host) {
    const std::uint8_t white[4] = {255, 255, 255, 255};
    host->set_canvas(host->context, 10, 10, 0.0, white);
    const std::uint16_t pixel[4] = {0xFFFF, 0, 0, 0xFFFF};
    const auto add = [host, &pixel](std::int32_t kind, std::int32_t parent, const char* name) {
        doodlebold_layer l{};
        l.struct_size = sizeof(doodlebold_layer);
        l.kind = kind;
        l.parent = parent;
        l.name = name;
        l.opacity = 100;
        l.visible = 1;
        if (kind == DOODLEBOLD_LAYER_PIXELS) {
            l.width = l.height = 1;
            l.pixels = pixel;
            l.stride = sizeof(pixel);
        }
        return host->add_layer(host->context, &l);
    };
    const std::int32_t outer = add(DOODLEBOLD_LAYER_FOLDER, -1, nullptr);  // Folder1
    add(DOODLEBOLD_LAYER_PIXELS, -1, "Layer2");
    add(DOODLEBOLD_LAYER_PIXELS, outer, nullptr);                            // Layer1
    add(DOODLEBOLD_LAYER_PIXELS, outer, nullptr);                            // Layer3: Layer2 is the file's
    const std::int32_t inner = add(DOODLEBOLD_LAYER_FOLDER, outer, nullptr);  // Folder2
    add(DOODLEBOLD_LAYER_PIXELS, -1, "Folder3");
    add(DOODLEBOLD_LAYER_FOLDER, -1, nullptr);                               // Folder4: Folder3 is the file's
    add(DOODLEBOLD_LAYER_PIXELS, inner, nullptr);                            // Layer4
    return DOODLEBOLD_OK;
}

// A plugin's reader that adds one 100 × 100 layer.
int oneLayer(const doodlebold_read_host* host) {
    constexpr int kSide = 100;
    const std::uint8_t white[4] = {255, 255, 255, 255};
    host->set_canvas(host->context, kSide, kSide, 0.0, white);
    std::vector<std::uint16_t> pixels(std::size_t(kSide) * kSide * 4, 0xFFFF);
    doodlebold_layer layer{};
    layer.struct_size = sizeof(doodlebold_layer);
    layer.kind = DOODLEBOLD_LAYER_PIXELS;
    layer.parent = -1;
    layer.opacity = 100;
    layer.visible = 1;
    layer.width = layer.height = kSide;
    layer.pixels = pixels.data();
    layer.stride = std::size_t(kSide) * 4 * sizeof(std::uint16_t);
    return host->add_layer(host->context, &layer) < 0 ? DOODLEBOLD_ERROR_CORRUPT : DOODLEBOLD_OK;
}

// A plugin's reader that adds many layers over the whole canvas.
template <Paint paint> int manyWideLayers(const doodlebold_read_host* host) {
    const std::uint8_t white[4] = {255, 255, 255, 255};
    host->set_canvas(host->context, kWideSide, kWideSide, 0.0, white);
    std::vector<std::uint16_t> pixels(std::size_t(kWideSide) * kWideSide * 4);
    doodlebold_layer layer{};
    layer.struct_size = sizeof(doodlebold_layer);
    layer.kind = DOODLEBOLD_LAYER_PIXELS;
    layer.parent = -1;
    layer.opacity = 100;
    layer.visible = 1;
    layer.width = layer.height = kWideSide;
    layer.pixels = pixels.data();
    layer.stride = std::size_t(kWideSide) * 4 * sizeof(std::uint16_t);
    for (int i = 0; i < kManyLayers; ++i) {
        const TiledImage painted = paintedLayer(paint, i);
        for (int y = 0; y < kWideSide; ++y)
            for (int x = 0; x < kWideSide; ++x)
                std::ranges::copy(painted.pixel(x, y), pixels.begin() + (std::ptrdiff_t{y} * kWideSide + x) * 4);
        if (host->add_layer(host->context, &layer) < 0)
            return DOODLEBOLD_ERROR_CORRUPT;
    }
    return DOODLEBOLD_OK;
}

// A plugin's reader that adds one text layer of 2,000 characters: 4,000 bytes held as text.
int longText(const doodlebold_read_host* host) {
    constexpr std::size_t kCharacters = 2000;
    const std::uint8_t white[4] = {255, 255, 255, 255};
    host->set_canvas(host->context, 10, 10, 0.0, white);
    const std::string text(kCharacters, 'a');
    doodlebold_text_run run{};
    run.struct_size = sizeof run;
    run.text = text.c_str();
    run.size_px = 10.0;
    doodlebold_text t{};
    t.struct_size = sizeof t;
    t.run_count = 1;
    t.runs = &run;
    doodlebold_layer layer{};
    layer.struct_size = sizeof(doodlebold_layer);
    layer.kind = DOODLEBOLD_LAYER_TEXT;
    layer.parent = -1;
    layer.opacity = 100;
    layer.visible = 1;
    return host->add_text_layer(host->context, &layer, &t) < 0 ? DOODLEBOLD_ERROR_CORRUPT : DOODLEBOLD_OK;
}

PluginFormat pluginReadingWith(int (*read)(const doodlebold_read_host*)) {
    doodlebold_format f{};
    f.struct_size = sizeof(doodlebold_format);
    f.id = "limits-test";
    f.name = "Limits test";
    f.extensions = "limitstest";
    f.read = read;
    return PluginFormat::fromFunctionsForTests(f);
}

}

// A plugin reads files Doodlebold doesn't know, so what it hands over is held to the limits every reader keeps, whatever it returns.
TEST(FileLimits, PluginLayersAreLimited) {
    const PluginFormat plugin = pluginReadingWith(manyFolders);
    const auto r = readBack(plugin, "anything");
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().kind, FileError::Kind::TooLarge);
}

// The plugin reader names layers without reading every layer for each one (the layer-limit test above took 62 s), and the names
// come out as LayerStack::nextLayerName and nextFolderName give them.
TEST(FileLimits, PluginLayersGetNames) {
    const PluginFormat plugin = pluginReadingWith(mixedLayers);
    const auto r = readBack(plugin, "anything");
    ASSERT_TRUE(r.ok()) << qPrintable(r.error().describe());
    const auto namesIn = [](const std::vector<LayerNode>& nodes) {
        QStringList out;
        for (const LayerNode& n : nodes)
            out << n.props.name;
        return out;
    };
    const std::vector<LayerNode>& top = r.value().content.state.layers.root().children;
    ASSERT_EQ(namesIn(top), (QStringList{"Folder1", "Layer2", "Folder3", "Folder4"}));
    ASSERT_EQ(namesIn(top[0].children), (QStringList{"Layer1", "Layer3", "Folder2"}));
    EXPECT_EQ(namesIn(top[0].children[2].children), QStringList{"Layer4"});
}

TEST(FileLimits, PluginPixelsAreBudgeted) {
    const PluginFormat plugin = pluginReadingWith(oneLayer);
    EXPECT_TRUE(readBack(plugin, "anything").ok()) << "within the machine's budget";
    const BudgetOf smallBudget(kLessThanATile);
    const auto r = readBack(plugin, "anything");
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().kind, FileError::Kind::TooLarge);
}

// Checked before the layer's tiles are decoded: a file's lengths say what its pictures will take.
// A text layer's text counts too (and, with fonts, its drawn pixels): past the budget, the read fails as for pixels.
TEST(FileLimits, PluginTextIsBudgeted) {
    const PluginFormat plugin = pluginReadingWith(longText);
    EXPECT_TRUE(readBack(plugin, "anything").ok()) << "within the machine's budget";
    const BudgetOf smallBudget(kLessThanATile);
    const auto r = readBack(plugin, "anything");
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().kind, FileError::Kind::TooLarge);
}

TEST(FileLimits, DoodlePixelsAreBudgeted) {
    const QByteArray file = written(DoodleFormat(), painted());
    EXPECT_TRUE(readBack(DoodleFormat(), file).ok());
    const BudgetOf smallBudget(kLessThanATile);
    const auto r = readBack(DoodleFormat(), file);
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().kind, FileError::Kind::TooLarge);
}

TEST(FileLimits, PsdPixelsAreBudgeted) {
    const QByteArray file = written(PsdFormat(), painted());
    EXPECT_TRUE(readBack(PsdFormat(), file).ok());
    const BudgetOf smallBudget(kLessThanATile);
    const auto r = readBack(PsdFormat(), file);
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().kind, FileError::Kind::TooLarge);
}

// A layer reaching over the canvas with paint in two corners keeps two tiles, so that is what it counts for.
TEST(FileLimits, EmptyLayersCountPaint) {
    const QByteArray psd = written(PsdFormat(), manyLayers(Paint::Corners));
    const BudgetOf budget(kFourPaintedLayers);
    const auto r = readBack(PsdFormat(), psd);
    ASSERT_TRUE(r.ok()) << qPrintable(r.error().describe());
    EXPECT_EQ(r.value().content.state.layers.layerCount(), kManyLayers);
    const auto fromPlugin = readBack(pluginReadingWith(manyWideLayers<Paint::Corners>), "anything");
    ASSERT_TRUE(fromPlugin.ok()) << qPrintable(fromPlugin.error().describe());
    EXPECT_EQ(fromPlugin.value().content.state.layers.layerCount(), kManyLayers);
}

TEST(FileLimits, FullLayersPastBudgetFail) {
    const DocumentContent content = manyLayers(Paint::Everywhere);
    const QByteArray psd = written(PsdFormat(), content), doodle = written(DoodleFormat(), content);
    const BudgetOf budget(kFourPaintedLayers);
    expectTooLarge(readBack(PsdFormat(), psd));
    expectTooLarge(readBack(DoodleFormat(), doodle));
    expectTooLarge(readBack(pluginReadingWith(manyWideLayers<Paint::Everywhere>), "anything"));
}

// A file lists a copied layer's pixels in full, however little the copy took when it was saved: opened, it takes no more again.
TEST(FileLimits, CopiesCountOnce) {
    const DocumentContent content = manyLayers(Paint::Copies);
    const QByteArray psd = written(PsdFormat(), content), doodle = written(DoodleFormat(), content);
    const BudgetOf budget(kFourPaintedLayers);
    for (const auto& opened : {readBack(PsdFormat(), psd), readBack(DoodleFormat(), doodle),
                               readBack(pluginReadingWith(manyWideLayers<Paint::Copies>), "anything")}) {
        ASSERT_TRUE(opened.ok()) << qPrintable(opened.error().describe());
        expectLayersShareTheirTiles(opened.value().content);
    }
}

TEST(FileLimits, CopiedAnimationFramesCountOnce) {
    Document doc(manyLayers(Paint::Copies));
    ASSERT_TRUE(doc.duplicateFrames({0}));
    const QByteArray file = written(DoodleFormat(), doc.content());
    const BudgetOf budget(kFourPaintedLayers);
    const auto r = readBack(DoodleFormat(), file);
    ASSERT_TRUE(r.ok()) << qPrintable(r.error().describe());
}

// The layers share only what is equal: painting on one gives it tiles of its own.
TEST(FileLimits, PaintingACopyIsolates) {
    auto opened = readBack(DoodleFormat(), written(DoodleFormat(), manyLayers(Paint::Copies)));
    ASSERT_TRUE(opened.ok()) << qPrintable(opened.error().describe());
    Document doc(std::move(opened.value().content));
    const std::vector<LayerNode>& layers = doc.layers().root().children;
    ASSERT_TRUE(doc.fillLayer(layers.front().props.id, Qt::white));
    EXPECT_EQ(layers.front().pixels.pixel(0, 0), TiledImage::premultiplied(Qt::white));
    EXPECT_EQ(layers.back().pixels.toImage(), paintedLayer(Paint::Copies, 0).toImage());
}

// A layer is decoded whole before its empty tiles are left out, so one too large to decode is refused however little it keeps.
TEST(FileLimits, HugeLayerIsRefused) {
    const QByteArray psd = written(PsdFormat(), manyLayers(Paint::Corners));
    const BudgetOf budget(std::int64_t{kWideSide} * kWideSide);  // a byte a pixel, where a PSD's decoded layer takes four at least
    expectTooLarge(readBack(PsdFormat(), psd));
}

// A mask that varies from pixel to pixel packs to little and takes 2 MiB decoded, as many times as the file has layers.
TEST(FileLimits, MasksAreHeldToTheDecodeBudget) {
    const DocumentContent content = manyLayers(Paint::Corners, true);
    const QByteArray psd = written(PsdFormat(), content), doodle = written(DoodleFormat(), content);
    EXPECT_TRUE(readBack(PsdFormat(), psd).ok());
    EXPECT_TRUE(readBack(DoodleFormat(), doodle).ok());
    const BudgetOf budget(kFourPaintedLayers);
    expectTooLarge(readBack(PsdFormat(), psd));
    expectTooLarge(readBack(DoodleFormat(), doodle));
}

// Each writer refuses what its reader would: the file would save, then not open again.
TEST(FileLimits, TooManyLayersNotWritten) {
    DocumentContent content = painted();
    LayerStack& layers = content.state.layers;
    while (layers.layerCount() <= file_limits::kMaxLayers)
        layers.insert(layers.makeFolder(QStringLiteral("f")), kNoLayer, -1);
    QBuffer buf;
    buf.open(QIODevice::WriteOnly);
    const auto r = DoodleFormat().write(content, buf, {});
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().kind, FileError::Kind::TooLarge);
    EXPECT_TRUE(buf.data().isEmpty()) << "refused before anything is written";
}

// An 18-byte TGA header may claim 16384 × 16384 pixels it doesn't hold: refused before 2 GB are allocated for them.
TEST(FileLimits, TgaHeaderLieIsRefused) {
    QByteArray tga(18, '\0');
    tga[2] = 2;                                         // truecolour, uncompressed
    tga[12] = char(0x00), tga[13] = char(0x40);         // width 16384
    tga[14] = char(0x00), tga[15] = char(0x40);         // height 16384
    tga[16] = 32;                                       // bits per pixel
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("claims.tga"));
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(tga);
    f.close();
    EXPECT_FALSE(io::loadFile(path).ok());
}

// A PSD without layers is read from its merged image, which takes the budget for its planes, its picture and its layer as layers do:
// a small flat file of a large picture is refused when they don't fit.
TEST(FileLimits, PsdMergedImageTakesBudget) {
    constexpr int kSide = 4096;
    constexpr int kColourChannels = 3;
    constexpr int kRgbMode = 3;
    constexpr int kBitsPerChannel = 8;
    constexpr int kRleCompression = 1;
    // Far less than the picture takes decoded: 4096² × 3 planes is 48 MiB before its picture and layer are made.
    constexpr std::int64_t kBudgetBytes = std::int64_t{16} << 20;
    const QByteArray zeros(kSide, '\0');
    const QByteArray row = psd::packBitsRow(reinterpret_cast<const std::uint8_t*>(zeros.constData()), kSide);
    io::ByteWriter out(io::ByteOrder::Big);
    out.bytes("8BPS", 4);
    out.u16(1);
    out.zeros(6);
    out.u16(kColourChannels);
    out.u32(kSide);
    out.u32(kSide);
    out.u16(kBitsPerChannel);
    out.u16(kRgbMode);
    out.u32(0);  // colour mode data, image resources, layer section: none
    out.u32(0);
    out.u32(0);
    out.u16(kRleCompression);
    for (int i = 0; i < kColourChannels * kSide; ++i)
        out.u16(std::uint32_t(row.size()));
    for (int i = 0; i < kColourChannels * kSide; ++i)
        out.bytes(row);
    const BudgetOf budget(kBudgetBytes);
    const auto loaded = readBack(PsdFormat(), out.data());
    ASSERT_FALSE(loaded.ok()) << "a flat PSD of a large picture opened past a 16 MiB decode budget";
    EXPECT_EQ(loaded.error().kind, FileError::Kind::TooLarge);
}
