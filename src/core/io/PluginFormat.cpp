#include "core/io/PluginFormat.h"

#include "core/animation/AnimationOps.h"
#include "core/io/ImageConvert.h"
#include "core/layers/Compositor.h"
#include "core/text/TextLayout.h"
#include "plugin_host/PluginHostProtocol.h"

#include <QCoreApplication>
#include <QGuiApplication>
#include <QSet>
#include <QStringDecoder>

#include <algorithm>
#include <cmath>
#include <deque>
#include <map>
#include <optional>
#include <tuple>
#include <vector>

namespace doodlebold {

namespace {

constexpr int kT = Tile::kSize;
constexpr std::int64_t kMaxPluginFile = std::int64_t{4} << 30;  // 4 GiB: the plugin is given the whole file at once
constexpr std::int64_t kMaxArea = file_limits::kMaxLayerPixels;
constexpr std::size_t kSniffBytes = 4096;
// The resolutions a plugin may set, in pixels per inch: the range a .doodle file holds (its reader refuses others), so a picture a
// plugin opens can always be saved and opened again. Infinity or 1e300 would otherwise be kept, written where JSON can't hold it,
// and overflow the dots per metre a picture file stores. Outside it, the program's default stays.
constexpr double kLeastPpi = 1.0;
constexpr double kMostPpi = 100000.0;
static_assert(DOODLEBOLD_MOST_TEXT_SIZE == kMostTextSizePx, "plugins and .doodle files hold text sizes to one limit");

QString tr(const char* text) {
    return QCoreApplication::translate("PluginFormat", text);
}

FileError::Kind kindFor(int code) {
    switch (code) {
    case DOODLEBOLD_ERROR_NOT_THIS_FORMAT: return FileError::Kind::UnknownFormat;
    case DOODLEBOLD_ERROR_TRUNCATED: return FileError::Kind::Truncated;
    case DOODLEBOLD_ERROR_UNSUPPORTED: return FileError::Kind::Unsupported;
    case DOODLEBOLD_ERROR_TOO_LARGE:
    case DOODLEBOLD_ERROR_OUT_OF_MEMORY: return FileError::Kind::TooLarge;
    case DOODLEBOLD_ERROR_WRITE_FAILED: return FileError::Kind::CannotWrite;
    default: return FileError::Kind::Corrupt;
    }
}

// Pixels: the plugin's straight 16-bit RGBA and masks, and the layers' premultiplied tiles.

const std::uint16_t* rowAt(const std::uint16_t* first, std::size_t stride, int y) {
    return reinterpret_cast<const std::uint16_t*>(reinterpret_cast<const std::uint8_t*>(first) + stride * static_cast<std::size_t>(y));
}

std::uint16_t* rowAt(std::uint16_t* first, std::size_t stride, int y) {
    return reinterpret_cast<std::uint16_t*>(reinterpret_cast<std::uint8_t*>(first) + stride * static_cast<std::size_t>(y));
}

// The part of `rect`'s pixels that falls in tile (tx, ty), into that tile. False when it stays transparent.
bool fillTile(Tile& tile, int tx, int ty, const std::uint16_t* pixels, std::size_t stride, const QRect& rect, const QRect& part) {
    bool any = false;
    for (int y = part.top(); y <= part.bottom(); ++y) {
        const std::uint16_t* src = rowAt(pixels, stride, y - rect.top()) + std::size_t(part.left() - rect.left()) * 4;
        for (int x = part.left(); x <= part.right(); ++x, src += 4) {
            const int a = src[3];
            if (a == 0)
                continue;
            Channel* d = tile.at(x - tx * kT, y - ty * kT);
            for (int c = 0; c < 3; ++c)
                d[c] = static_cast<Channel>(mulChannel(src[c], a));
            d[3] = static_cast<Channel>(a);
            any = true;
        }
    }
    return any;
}

void unpremultiply(const Channel* p, std::uint16_t* out) {
    const std::int64_t a = p[3];
    for (int c = 0; c < 3; ++c)
        out[c] =
            a == 0 ? 0 : static_cast<std::uint16_t>(std::min<std::int64_t>(kChannelOne, (p[c] * std::int64_t{kChannelOne} + a / 2) / a));
    out[3] = static_cast<std::uint16_t>(a);
}

// `rect` of `image` as straight 16-bit RGBA; what has no tile is transparent.
void straightFromLayer(const TiledImage& image, const QRect& rect, std::uint16_t* out, std::size_t stride) {
    for (int y = 0; y < rect.height(); ++y)
        std::fill_n(rowAt(out, stride, y), std::size_t(rect.width()) * 4, std::uint16_t{0});
    for (const auto& [coord, tile] : image.tiles()) {
        const QRect part = coord.pixelRect().intersected(rect);
        if (!tile || part.isEmpty())
            continue;
        for (int y = part.top(); y <= part.bottom(); ++y) {
            std::uint16_t* d = rowAt(out, stride, y - rect.top()) + std::size_t(part.left() - rect.left()) * 4;
            for (int x = part.left(); x <= part.right(); ++x, d += 4)
                unpremultiply(tile->at(x - coord.x * kT, y - coord.y * kT), d);
        }
    }
}

// Nothing if it doesn't fit in `budget`.
std::optional<SelectionMask> maskFromCoverage(const doodlebold_layer& l, const QSize& canvas, file_limits::DecodeBudget& budget) {
    SelectionMask mask(canvas);
    const std::int64_t whole = mask.allocatedIfNoneShared();
    if (!budget.take(whole))
        return std::nullopt;
    for (int ty = 0; ty < mask.tilesY(); ++ty)
        for (int tx = 0; tx < mask.tilesX(); ++tx)
            mask.setUniform(tx, ty, l.mask_outside);
    const QRect rect(l.mask_x, l.mask_y, l.mask_width, l.mask_height);
    const QRect part = rect.intersected(mask.rect());
    for (int y = part.top(); y <= part.bottom(); ++y)
        mask.writeRow(y, part.left(), part.width(), rowAt(l.mask, l.mask_stride, y - rect.top()) + (part.left() - rect.left()));
    mask.squeeze();
    budget.giveBack(whole - mask.allocated());
    return mask;
}

// Reading: the plugin builds the document through these callbacks.

struct ReadSession {
    LoadedDocument out;
    bool canvasSet = false;
    // add_layer()'s numbers, each with what adding under it needs: so adding a layer never searches every layer (a file of n
    // layers took about n² steps: 62 s for the layer-limit test's 30,001).
    struct Added {
        LayerId id;
        bool folder = false;
        int depth = 0;  // LayerStack::depthOf: 0 at the top level
    };
    std::vector<Added> added;
    QStringList unknownModes;
    QString error;
    QSize tooLarge;  // a canvas set_canvas refused for being beyond kMaxCanvasSide
    // What the plugin hands over is held to the limits every reader keeps (FileLimits.h): it reads files Doodlebold doesn't know.
    file_limits::DecodeBudget budget;
    QString beyondLimits;  // why a layer was refused for its size or number, which fails the read whatever the plugin returns
    // Every name the stack's layers have, and the first folder and layer numbers no name is known to hold: a new layer's name as
    // LayerStack::nextFolderName and nextLayerName give it, without reading every layer. Layers are only added while a file is
    // read, so the first free number never falls.
    QSet<QString> names;
    bool namesKnown = false;
    int nextFolder = 1;
    int nextLayer = 1;
    int nextText = 1;
};

// The name a new folder, layer or text layer starts with: LayerStack::nextFolderName's, nextLayerName's or nextTextName's for the
// stack the session builds.
QString startingName(ReadSession& s, LayerKind kind) {
    if (!s.namesKnown) {
        s.out.content.state.layers.forEach([&s](const LayerNode& n) { s.names.insert(n.props.name); });
        s.namesKnown = true;
    }
    for (int& next = kind == LayerKind::Folder ? s.nextFolder : kind == LayerKind::Text ? s.nextText : s.nextLayer;; ++next) {
        const QString name = kind == LayerKind::Folder ? QStringLiteral("Folder%1").arg(next)
                             : kind == LayerKind::Text ? QStringLiteral("Text%1").arg(next)
                                                       : LayerStack::layerName(next);
        if (!s.names.contains(name))
            return name;
    }
}

ReadSession& sessionOf(void* context) {
    return *static_cast<ReadSession*>(context);
}

int setCanvas(void* context, std::int32_t width, std::int32_t height, double ppi, const std::uint8_t background[4]) {
    ReadSession& s = sessionOf(context);
    if (!s.canvasSet && width >= 1 && height >= 1 && beyondCanvasLimit(QSize(width, height)))
        s.tooLarge = QSize(width, height);
    if (s.canvasSet || width < 1 || height < 1 || beyondCanvasLimit(QSize(width, height)))
        return 0;
    s.out.content.state.layers = LayerStack(QSize(width, height));
    if (ppi >= kLeastPpi && ppi <= kMostPpi)
        s.out.content.resolution = ppi;
    s.out.content.state.background = CanvasBackground::fromPaper(QColor(background[0], background[1], background[2], background[3]));
    s.canvasSet = true;
    return 1;
}

bool pixelsFit(std::int32_t width, std::int32_t height, const void* data, std::size_t stride, std::size_t bytesPerPixel) {
    if (width == 0 && height == 0)
        return true;
    return width > 0 && height > 0 && std::int64_t{width} * height <= kMaxArea && data && stride >= std::size_t(width) * bytesPerPixel;
}

// `text`: the layer's text when it comes through add_text_layer(), which alone takes DOODLEBOLD_LAYER_TEXT.
bool layerFits(const doodlebold_layer& l, const doodlebold_text* text) {
    const bool kindFits = text ? l.kind == DOODLEBOLD_LAYER_TEXT : l.kind == DOODLEBOLD_LAYER_PIXELS || l.kind == DOODLEBOLD_LAYER_FOLDER;
    if (l.struct_size < sizeof(doodlebold_layer) || !kindFits)
        return false;
    if (l.kind == DOODLEBOLD_LAYER_PIXELS && !pixelsFit(l.width, l.height, l.pixels, l.stride, 8))
        return false;
    return !l.has_mask || pixelsFit(l.mask_width, l.mask_height, l.mask, l.mask_stride, 2);
}

// `text` read as UTF-8 that must be valid: nothing where it isn't. A leading byte order mark stays, as a character.
std::optional<QString> validUtf8(const char* text) {
    QStringDecoder decode(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless | QStringDecoder::Flag::ConvertInitialBom);
    QString out = decode(QByteArrayView(text));
    if (decode.hasError())
        return std::nullopt;
    return out;
}

bool finiteWithin(double value, double most) {
    return std::isfinite(value) && std::abs(value) <= most;
}

// Whether there are fonts to measure and draw with: they need a GUI application, which command-line tools and core tests lack.
bool haveFonts() {
    return qobject_cast<QGuiApplication*>(QCoreApplication::instance()) != nullptr;
}

// The size a font's proportions are measured at: large and whole, so the line height's rounding up to a whole pixel hardly moves
// them.
constexpr double kMeasuringSizePx = 1000.0;
// The most times emForHeight narrows its guess. Each scales it by the height wanted over the height drawn; over Liberation Mono,
// Liberation Serif, DejaVu Serif and the system's font, hinted or not, at 5 to 300 px, one was always enough. Four leaves room
// without ever looping long.
constexpr int kMostHeightSteps = 4;

// A letter every font has: a font's line is measured on it, so the height is the font's own and not a fallback font's.
QString measuringText() {
    return QStringLiteral("M");
}

// How far apart TextLayout puts the lines of `style`'s font, in px: the font's ascent and descent together, rounded up to a whole
// pixel, measured on the font Doodlebold resolves and draws with. QFontMetricsF isn't used: at some sizes its ascent and descent
// fit within a height whose drawn line is a pixel taller.
double lineHeight(const TextStyle& style, bool fitToPixelGrid) {
    TextContent line;
    line.fitToPixelGrid = fitToPixelGrid;
    line.append(measuringText(), style);
    return TextLayout(line).caret(0).length();
}

// The em, in px, at which `style`'s font draws lines at most `heightPx` apart, and as near it as the font allows: format_plugin.h's
// size_is_height. The font's proportions give a first guess; Qt draws fractional sizes at whole pixels, so the guess is measured at
// its own size and narrowed until it fits.
double emForHeight(TextStyle style, double heightPx, bool fitToPixelGrid) {
    style.sizePx = kMeasuringSizePx;
    const double measured = lineHeight(style, fitToPixelGrid);
    if (!(measured > 0.0))
        return heightPx;  // a font that gives no height: the size as it came
    double em = std::min(heightPx * kMeasuringSizePx / measured, kMostTextSizePx);
    for (int step = 0; step < kMostHeightSteps; ++step) {
        style.sizePx = em;
        const double height = lineHeight(style, fitToPixelGrid);
        if (height <= heightPx || !(height > 0.0))
            break;
        em *= heightPx / height;
    }
    return em;
}

// emForHeight's answers within one text: its runs often share a font and size, and each answer lays out a few lines.
using EmsForHeights = std::map<std::tuple<QString, bool, bool, double>, double>;

// `r`'s style; a size that is the font's whole height becomes the em, where there are fonts to measure (without them, the size as
// it came).
std::optional<TextStyle> styleFrom(const doodlebold_text_run& r, bool fitToPixelGrid, EmsForHeights& ems) {
    const std::optional<QString> font = r.font ? validUtf8(r.font) : QString();
    if (!font || !std::isfinite(r.size_px) || r.size_px <= 0.0 || r.size_px > kMostTextSizePx)
        return std::nullopt;
    TextStyle style;
    style.font = *font;
    style.sizePx = r.size_px;
    style.bold = r.bold != 0;
    style.italic = r.italic != 0;
    style.colour = QColor(r.colour[0], r.colour[1], r.colour[2]);
    if (plugin_host::sizeIsHeight(r) && haveFonts()) {
        const auto key = std::tuple(style.font, style.bold, style.italic, r.size_px);
        const auto known = ems.find(key);
        style.sizePx = known != ems.end() ? known->second : ems.emplace(key, emForHeight(style, r.size_px, fitToPixelGrid)).first->second;
    }
    return style;
}

// A plugin's text as a text layer's content, built as Doodlebold's own text tool builds it (empty runs dropped, neighbours of one
// style joined), in time linear in its runs; nothing when it is past format_plugin.h's limits.
std::optional<TextContent> textFrom(const doodlebold_text& t) {
    if (!plugin_host::textCountsFit(t) || !finiteWithin(t.origin_x, DOODLEBOLD_MOST_TEXT_ORIGIN) ||
        !finiteWithin(t.origin_y, DOODLEBOLD_MOST_TEXT_ORIGIN))
        return std::nullopt;
    TextContent content;
    content.origin = QPointF(t.origin_x, t.origin_y);
    content.vertical = t.vertical != 0;
    content.fitToPixelGrid = t.fit_to_pixel_grid != 0;
    EmsForHeights ems;
    for (std::uint32_t i = 0; i < t.run_count; ++i) {
        const doodlebold_text_run& r = plugin_host::runAt(t, i);
        const std::optional<QString> text = validUtf8(r.text);
        const std::optional<TextStyle> style = styleFrom(r, content.fitToPixelGrid, ems);
        if (!text || !style)
            return std::nullopt;
        content.append(*text, *style);
    }
    return content;
}

enum class Drawn {
    Done,
    TooLarge,    // it would cover more than the largest layer: refused, as a pixel rectangle that large is (layerFits)
    OverBudget,  // its text or pixels don't fit what is left of the budget: the read fails, as for pixels
};

// Draws a text layer's pixels as layer_ops::renderText does, held to the limits before anything is drawn: drawing makes one
// picture of the whole area first, and then a tile for each part of it with ink. Every tile the area covers is taken from the
// budget beforehand, and what stays empty is given back after.
Drawn drawText(file_limits::DecodeBudget& budget, LayerNode& node) {
    const std::int64_t textBytes = std::int64_t(node.text->length()) * std::int64_t(sizeof(QChar));
    if (!budget.take(textBytes))
        return Drawn::OverBudget;
    // Without fonts the pixels stay empty, as renderText leaves them.
    if (!haveFonts())
        return Drawn::Done;
    const TextLayout layout(*node.text);
    const QRect area = layout.drawnArea(node.pixels);
    if (std::int64_t{area.width()} * area.height() > kMaxArea) {
        budget.giveBack(textBytes);
        return Drawn::TooLarge;
    }
    const QRect tiles = node.pixels.tileRange(area);
    const std::int64_t reserved = std::int64_t{tiles.width()} * tiles.height() * std::int64_t(sizeof(Tile));
    if (!budget.take(reserved))
        return Drawn::OverBudget;
    layout.render(node.pixels);
    budget.giveBack(reserved - std::int64_t(node.pixels.tileCount()) * std::int64_t(sizeof(Tile)));
    return Drawn::Done;
}

// The folder `parent` names, kNoLayer for the top level, with its depth (-1 at the top level, as LayerStack::depthOf of no layer);
// nullopt when it isn't a folder added before.
std::optional<std::pair<LayerId, int>> parentFolder(const ReadSession& s, std::int32_t parent) {
    constexpr int kTopLevelDepth = -1;
    if (parent == -1)
        return std::pair(kNoLayer, kTopLevelDepth);
    if (parent < 0 || std::size_t(parent) >= s.added.size())
        return std::nullopt;
    const ReadSession::Added& a = s.added[std::size_t(parent)];
    return a.folder ? std::optional(std::pair(a.id, a.depth)) : std::nullopt;
}

BlendMode modeFor(ReadSession& s, const doodlebold_layer& l) {
    const QString key = l.blend_mode ? QString::fromUtf8(l.blend_mode) : QStringLiteral("normal");
    const std::optional<BlendMode> mode = blendModeFromKey(key);
    if (!mode && !s.unknownModes.contains(key))
        s.unknownModes << key;
    if (!mode || (*mode == BlendMode::PassThrough && l.kind != DOODLEBOLD_LAYER_FOLDER))
        return BlendMode::Normal;
    return *mode;
}

// False if its pixels or mask don't fit in what is left of the budget.
bool applyLayer(ReadSession& s, const doodlebold_layer& l, LayerNode& node) {
    LayerProps& p = node.props;
    if (l.name && *l.name)
        p.name = QString::fromUtf8(l.name);
    p.mode = modeFor(s, l);
    p.opacity = std::clamp(l.opacity, 0, 100);
    p.visible = l.visible != 0;
    p.clipping = l.clipping != 0;
    const QSize canvas = s.out.content.size();
    if (l.kind == DOODLEBOLD_LAYER_PIXELS && l.width > 0) {
        const QRect rect(l.x, l.y, l.width, l.height);
        std::optional<TiledImage> pixels = io::layerWithin(s.budget, canvas, rect, [&](Tile& tile, int tx, int ty, const QRect& part) {
            return fillTile(tile, tx, ty, l.pixels, l.stride, rect, part);
        });
        if (!pixels)
            return false;
        node.pixels = std::move(*pixels);
    }
    if (l.has_mask) {
        node.mask = maskFromCoverage(l, canvas, s.budget);
        if (node.mask)
            node.mask->keepOffCanvas();  // a layer's mask from here on
        p.maskEnabled = l.mask_enabled != 0;
    }
    return !l.has_mask || node.mask.has_value();
}

// `text`: the layer's text, for add_text_layer().
std::int32_t addLayerUnguarded(ReadSession& s, const doodlebold_layer& l, const doodlebold_text* text) {
    if (!s.canvasSet || !layerFits(l, text))
        return -1;
    std::optional<TextContent> content;
    if (text && !(content = textFrom(*text)))
        return -1;
    if (s.added.size() >= std::size_t(file_limits::kMaxLayers)) {
        s.beyondLimits = QStringLiteral("(more than %1 layers and folders)").arg(file_limits::kMaxLayers);
        return -1;
    }
    const auto parent = parentFolder(s, l.parent);
    if (!parent)
        return -1;
    const auto [parentId, parentDepth] = *parent;
    LayerStack& stack = s.out.content.state.layers;
    const bool folder = l.kind == DOODLEBOLD_LAYER_FOLDER;
    // As LayerStack::hasRoomForFolders for a folder: its own level and the one inside it fit.
    if (parentDepth + 1 + (folder ? 1 : 0) > LayerStack::kMaxFolderLevels)
        return -1;
    LayerNode node = folder    ? stack.makeFolder(startingName(s, LayerKind::Folder))
                     : content ? stack.makeText(startingName(s, LayerKind::Text), std::move(*content))
                               : stack.makeRaster(startingName(s, LayerKind::Raster));
    const Drawn drawn = node.text ? drawText(s.budget, node) : Drawn::Done;
    if (drawn == Drawn::TooLarge)
        return -1;
    if (drawn == Drawn::OverBudget || !applyLayer(s, l, node)) {
        s.beyondLimits = QStringLiteral("(layer %1)").arg(s.added.size() + 1);
        return -1;
    }
    s.names.insert(node.props.name);
    s.added.push_back({stack.insert(std::move(node), parentId, -1), folder, parentDepth + 1});
    return static_cast<std::int32_t>(s.added.size() - 1);
}

// Nothing thrown may cross into the plugin's C code.
std::int32_t addLayer(void* context, const doodlebold_layer* layer) {
    try {
        return layer ? addLayerUnguarded(sessionOf(context), *layer, nullptr) : -1;
    } catch (...) {
        return -1;
    }
}

std::int32_t addTextLayer(void* context, const doodlebold_layer* layer, const doodlebold_text* text) {
    try {
        return layer && text ? addLayerUnguarded(sessionOf(context), *layer, text) : -1;
    } catch (...) {
        return -1;
    }
}

void note(void* context, const char* text) {
    try {
        if (text && *text)
            sessionOf(context).out.notes << QString::fromUtf8(text);
    } catch (...) {  // NOLINT(bugprone-empty-catch): a plugin calls this from C, which no exception may cross
    }
}

void setReadError(void* context, const char* text) {
    try {
        sessionOf(context).error = text ? QString::fromUtf8(text) : QString();
    } catch (...) {  // NOLINT(bugprone-empty-catch): a plugin calls this from C, which no exception may cross
    }
}

FileResult<LoadedDocument> finishRead(ReadSession& s) {
    using R = FileResult<LoadedDocument>;
    if (!s.canvasSet || s.out.content.state.layers.isEmpty())
        return R::failure({FileError::Kind::Corrupt, tr("(the plugin gave no layers)")});
    s.out.content.state.current = s.out.content.state.layers.displayOrder().front()->props.id;
    // Each mask shows the paint the plugin gave its layer past the canvas, a folder's its layers': the folders came first.
    const auto show = [](const auto& self, std::vector<LayerNode>& nodes) -> void {
        for (LayerNode& n : nodes) {
            self(self, n.children);
            if (n.mask)
                showPaintPastCanvas(*n.mask, n);
        }
    };
    show(show, s.out.content.state.layers.root().children);
    for (const QString& key : s.unknownModes)
        s.out.notes << tr("Blend mode \"%1\" is not available in Doodlebold; Normal is used.").arg(key);
    return std::move(s.out);
}

// Writing: the plugin reads the document through these callbacks.

struct WriteSession {
    const DocumentContent* content = nullptr;
    QIODevice* device = nullptr;
    std::vector<const LayerNode*> nodes;  // beside `layers`
    std::vector<doodlebold_layer> layers;
    std::deque<QByteArray> names;         // what the layers' names point to
    QString error;
};

WriteSession& writeSessionOf(void* context) {
    return *static_cast<WriteSession*>(context);
}

doodlebold_layer describe(WriteSession& s, const LayerNode& node, std::int32_t parent) {
    doodlebold_layer l{};
    l.struct_size = sizeof l;
    l.kind = node.isFolder() ? DOODLEBOLD_LAYER_FOLDER : DOODLEBOLD_LAYER_PIXELS;
    l.parent = parent;
    l.name = s.names.emplace_back(node.props.name.toUtf8()).constData();
    l.blend_mode = blendModeInfo(node.props.mode).key;
    l.opacity = node.props.opacity;
    l.visible = node.props.visible ? 1 : 0;
    l.clipping = node.props.clipping ? 1 : 0;
    const QRect bounds = node.isFolder() ? QRect() : node.pixels.contentBounds(true).intersected(QRect(QPoint(), s.content->size()));
    l.x = bounds.x(), l.y = bounds.y(), l.width = bounds.width(), l.height = bounds.height();
    if (node.mask) {
        l.has_mask = 1;
        l.mask_enabled = node.props.maskEnabled ? 1 : 0;
        l.mask_width = s.content->size().width(), l.mask_height = s.content->size().height();
        l.mask_outside = kChannelOne;
    }
    return l;
}

// Each folder before the layers inside it, bottom to top.
void collectLayers(WriteSession& s, const LayerNode& folder, std::int32_t parent) {
    for (const LayerNode& child : folder.children) {
        const auto index = static_cast<std::int32_t>(s.layers.size());
        s.layers.push_back(describe(s, child, parent));
        s.nodes.push_back(&child);
        if (child.isFolder())
            collectLayers(s, child, index);
    }
}

int getPixels(void* context, std::uint32_t layer, std::uint16_t* out, std::size_t stride) {
    try {
        WriteSession& s = writeSessionOf(context);
        if (layer >= s.layers.size() || !out)
            return 0;
        const doodlebold_layer& l = s.layers[layer];
        if (stride < std::size_t(l.width) * 8)
            return 0;
        straightFromLayer(s.nodes[layer]->pixels, QRect(l.x, l.y, l.width, l.height), out, stride);
        return 1;
    } catch (...) {
        return 0;
    }
}

int getMask(void* context, std::uint32_t layer, std::uint16_t* out, std::size_t stride) {
    try {
        WriteSession& s = writeSessionOf(context);
        if (layer >= s.layers.size() || !out || !s.nodes[layer]->mask)
            return 0;
        const doodlebold_layer& l = s.layers[layer];
        if (stride < std::size_t(l.mask_width) * 2)
            return 0;
        for (int y = 0; y < l.mask_height; ++y)
            s.nodes[layer]->mask->row(y, 0, l.mask_width, rowAt(out, stride, y));
        return 1;
    } catch (...) {
        return 0;
    }
}

TiledImage composite(const DocumentContent& content) {
    // An animation's beat as the canvas shows it, a faded track faded (as io::flattenedPicture does for the built-in formats).
    const LayerStack stack = animation_ops::beatStack(content.state, content.state.animation.beat);
    if (!content.background().isTransparent())
        return Compositor::flattenOverPaper(stack, content.background().paperColor());
    std::vector<const LayerNode*> nodes;
    for (const LayerNode& n : stack.root().children)
        nodes.push_back(&n);
    return Compositor::flatten(nodes, stack.size());
}

int getComposite(void* context, std::uint16_t* out, std::size_t stride) {
    try {
        WriteSession& s = writeSessionOf(context);
        if (!out || stride < std::size_t(s.content->size().width()) * 8)
            return 0;
        straightFromLayer(composite(*s.content), QRect(QPoint(), s.content->size()), out, stride);
        return 1;
    } catch (...) {
        return 0;
    }
}

int writeBytes(void* context, const void* bytes, std::size_t size) {
    try {
        QIODevice& device = *writeSessionOf(context).device;
        return size == 0 || (bytes && device.write(static_cast<const char*>(bytes), qint64(size)) == qint64(size)) ? 1 : 0;
    } catch (...) {
        return 0;
    }
}

void setWriteError(void* context, const char* text) {
    try {
        writeSessionOf(context).error = text ? QString::fromUtf8(text) : QString();
    } catch (...) {  // NOLINT(bugprone-empty-catch): a plugin calls this from C, which no exception may cross
    }
}

void fillBackground(const CanvasBackground& background, std::uint8_t out[4]) {
    const QColor paper = background.paperColor();
    out[0] = std::uint8_t(paper.red()), out[1] = std::uint8_t(paper.green()), out[2] = std::uint8_t(paper.blue());
    out[3] = background.isTransparent() ? 0 : 255;
}

}

PluginFormat::PluginFormat(const doodlebold_format& format)
    : m_format(format),
      m_id(QString::fromUtf8(format.id)),
      m_name(QString::fromUtf8(format.name)),
      m_extensions(QString::fromUtf8(format.extensions).split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
    // The strings are the test's; they are copied, and the struct no longer points to them.
    m_format.id = m_format.name = m_format.extensions = nullptr;
}

PluginFormat PluginFormat::fromFunctionsForTests(const doodlebold_format& format) {
    return PluginFormat(format);
}

PluginFormat::PluginFormat(std::shared_ptr<io::PluginHost> host, std::uint32_t index, const io::PluginHost::Format& format,
                           QStringList extensions)
    : m_host(std::move(host)),
      m_index(index),
      m_reads(format.reads),
      m_writes(format.writes),
      m_recognizes(format.recognizes),
      m_format{},
      m_id(format.id),
      m_name(format.name),
      m_extensions(std::move(extensions)) {
    m_format.struct_size = format.structSize;
    m_format.flags = format.flags;
}

DocumentFormat::Features PluginFormat::features() const {
    Features f;
    f.layers = (m_format.flags & DOODLEBOLD_FORMAT_LAYERS) != 0;
    f.alpha = (m_format.flags & DOODLEBOLD_FORMAT_ALPHA) != 0;
    return f;
}

bool PluginFormat::recognizes(QIODevice& device) const {
    if (m_host) {
        if (!m_recognizes || !m_reads)
            return false;
        return m_host->recognizes(m_index, device.read(kSniffBytes));
    }
    if (!m_format.recognizes || !m_format.read)
        return false;
    const QByteArray head = device.read(kSniffBytes);
    return m_format.recognizes(reinterpret_cast<const std::uint8_t*>(head.constData()), std::size_t(head.size())) != 0;
}

FileResult<LoadedDocument> PluginFormat::read(QIODevice& device) const {
    using R = FileResult<LoadedDocument>;
    if (!canRead())
        return DocumentFormat::read(device);
    if (!device.isSequential() && device.size() > kMaxPluginFile)
        return R::failure({FileError::Kind::TooLarge, QStringLiteral("(file)")});
    const QByteArray data = device.readAll();
    ReadSession s;
    const doodlebold_read_host host{sizeof(doodlebold_read_host),
                                    &s,
                                    reinterpret_cast<const std::uint8_t*>(data.constData()),
                                    std::size_t(data.size()),
                                    setCanvas,
                                    addLayer,
                                    note,
                                    setReadError,
                                    addTextLayer};
    const int code = m_host ? m_host->read(m_index, &host, s.budget) : m_format.read(&host);
    if (!s.beyondLimits.isEmpty())
        return R::failure({FileError::Kind::TooLarge, s.beyondLimits});
    if (code == io::PluginHost::kStopped)
        return R::failure({FileError::Kind::PluginFailed, s.error});
    if (code != DOODLEBOLD_OK && s.tooLarge.isValid())
        return R::failure(FileError::canvasTooLarge(s.tooLarge, false));
    if (code != DOODLEBOLD_OK)
        return R::failure({kindFor(code), s.error});
    return finishRead(s);
}

FileResult<> PluginFormat::write(const DocumentContent& content, QIODevice& device, const ExportOptions& options) const {
    if (!canWrite())
        return DocumentFormat::write(content, device, options);
    WriteSession s;
    s.content = &content;
    s.device = &device;
    collectLayers(s, content.state.layers.root(), -1);
    doodlebold_write_host host{};
    host.struct_size = sizeof host;
    host.context = &s;
    host.width = content.size().width();
    host.height = content.size().height();
    host.ppi = content.resolution;
    fillBackground(content.background(), host.background);
    host.layer_count = static_cast<std::uint32_t>(s.layers.size());
    host.layers = s.layers.data();
    host.get_pixels = getPixels;
    host.get_mask = getMask;
    host.get_composite = getComposite;
    host.write = writeBytes;
    host.set_error = setWriteError;
    const int code = m_host ? m_host->write(m_index, &host) : m_format.write(&host);
    if (code == io::PluginHost::kStopped)
        return FileResult<>::failure({FileError::Kind::PluginFailed, s.error});
    if (code != DOODLEBOLD_OK)
        return FileResult<>::failure({kindFor(code), s.error});
    return {};
}

}
