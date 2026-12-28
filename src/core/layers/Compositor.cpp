#include "core/layers/Compositor.h"

#include "core/layers/BlendOps.h"
#include "core/layers/PaperEffect.h"
#include "core/layers/StyleRender.h"
#include "core/util/ParallelFor.h"
#include "core/util/WorkerPool.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <unordered_set>

namespace doodlebold {

namespace {

constexpr int kT = Tile::kSize;
constexpr int kFloats = kT * kT * 4;

using Buffer = std::vector<float>;

inline std::uint8_t toDisplay(float v) {
    return unitToUnorm8(v);
}

bool isZero(const Buffer& b, int pixels) {
    for (int i = 3; i < pixels * 4; i += 4)
        if (b[static_cast<std::size_t>(i)] > 0.0f)
            return false;
    return true;
}

// The layers' style tiles for the picture being made; null when none of its layers shows a style.
using Styled = const styles::StyleFrame*;

// What the walk over the layers (compositeChildren) is given for the tile it makes: how many pixels it has, and how a layer's own paint
// and a mask's coverage, 0 to 1, are read into them. This one is a tile at full size.
struct WholeTile {
    int tx, ty;
    Styled styled;

    static constexpr int pixels() { return kT * kT; }

    // False where the layer has no paint; `out` is sized only where it has.
    bool readLayer(const LayerNode& n, Buffer& out) const {
        const Tile* t = n.pixels.tile(tx, ty);
        if (!t)
            return false;
        out.resize(kFloats);
        for (int i = 0; i < kFloats; ++i)
            out[static_cast<std::size_t>(i)] = t->px[static_cast<std::size_t>(i)] * kChannelToFloat;
        paper::applyToTile(n.props.paper, tx * kT, ty * kT, kT, out.data());
        return true;
    }

    void readMask(const SelectionMask& mask, Buffer& coverage) const {
        std::array<std::uint16_t, kT> row{};
        for (int y = 0; y < kT; ++y) {
            mask.row(ty * kT + y, tx * kT, kT, row.data());
            for (int x = 0; x < kT; ++x)
                coverage[static_cast<std::size_t>(y * kT + x)] = static_cast<float>(row[static_cast<std::size_t>(x)]) / SelectionMask::kOne;
        }
    }
};

// A tile reduced by 2^level a side, each pixel the average of its block. A running stroke's blocks stand in for its layer's (`stroke`).
struct ReducedTile {
    int tx, ty;
    Styled styled;
    int level;
    const Compositor::ReducedOverride* stroke;

    int side() const { return kT >> level; }
    int pixels() const { return side() * side(); }

    bool readLayer(const LayerNode& n, Buffer& out) const {
        if (stroke && stroke->blocks && n.props.id == stroke->layer)
            if (const auto found = stroke->blocks->find(TileCoord{tx, ty}); found != stroke->blocks->end()) {
                out.resize(static_cast<std::size_t>(pixels()) * 4);
                std::copy(found->second.begin(), found->second.end(), out.begin());
                return true;
            }
        const Tile* t = n.pixels.tile(tx, ty);
        if (!t)
            return false;
        out.resize(static_cast<std::size_t>(pixels()) * 4);
        Compositor::reduceTile(*t, TileCoord{tx, ty}, n.pixels.size(), level, out.data());
        return true;
    }

    // A mask is 0 off the canvas, so a block part off it is divided by its pixels on it alone (one at least for a block wholly off it,
    // which is never shown).
    void readMask(const SelectionMask& mask, Buffer& coverage) const {
        const int block = 1 << level;
        const QSize onCanvas = Compositor::tileOnCanvas(TileCoord{tx, ty}, mask.size());
        std::array<std::uint16_t, kT> row{};
        std::vector<float> k(static_cast<std::size_t>(side()));
        for (int y = 0; y < side(); ++y) {
            std::ranges::fill(k, 0.0f);
            for (int by = 0; by < block; ++by) {
                mask.row(ty * kT + y * block + by, tx * kT, kT, row.data());
                for (int x = 0; x < kT; ++x)
                    k[static_cast<std::size_t>(x / block)] += static_cast<float>(row[static_cast<std::size_t>(x)]);
            }
            for (int x = 0; x < side(); ++x)
                coverage[static_cast<std::size_t>(y * side() + x)] =
                    k[static_cast<std::size_t>(x)] /
                    (static_cast<float>(std::max(1, Compositor::blockPixelsOnCanvas(onCanvas, level, x, y))) * SelectionMask::kOne);
        }
    }
};

void scaleByCoverage(const Buffer& coverage, int pixels, Buffer& content) {
    for (int p = 0; p < pixels; ++p) {
        const float k = coverage[static_cast<std::size_t>(p)];
        const std::size_t i = static_cast<std::size_t>(p) * 4;
        for (std::size_t c = 0; c < 4; ++c)
            content[i + c] *= k;
    }
}

// A layer mask as the layer's mode takes it (blend::coverageActsAsAlpha): multiplied into the content, or, for the modes that push
// less where the layer is less solid, the coverage their finished result is mixed with the backdrop by. Null: nothing left to mix.
template <typename TileReader> const float* applyMask(const LayerNode& n, const TileReader& tile, Buffer& content, Buffer& coverage) {
    const SelectionMask* mask = n.activeMask();
    if (!mask)
        return nullptr;
    coverage.resize(static_cast<std::size_t>(tile.pixels()));
    tile.readMask(*mask, coverage);
    if (!blend::coverageActsAsAlpha(n.props.mode))
        return coverage.data();
    scaleByCoverage(coverage, tile.pixels(), content);
    return nullptr;
}

template <typename TileReader> void compositeChildren(const std::vector<LayerNode>& kids, const TileReader& tile, Buffer& acc);

template <typename TileReader> bool nodeContent(const LayerNode& n, const TileReader& tile, Buffer& out) {
    if (!n.isFolder())
        return tile.readLayer(n, out);
    out.resize(static_cast<std::size_t>(tile.pixels()) * 4);
    std::ranges::fill(out, 0.0f);
    compositeChildren(n.children, tile, out);
    return !isZero(out, tile.pixels());
}

// A clipped layer shows only where its base is: source-atop, and the base keeps its alpha. The three channels are written out: as a
// loop, GCC stopped unrolling them once compositeChildren grew with the blend modes, and the frame took 2 % more instructions. Not
// measured with Clang.
void clipOnto(const LayerNode& c, const Buffer& src, Buffer& base, int pixels) {
    const float opacity = c.props.opacityFraction();
    for (int i = 0; i < pixels; ++i) {
        float* b = base.data() + i * 4;
        const float* s = src.data() + i * 4;
        const float through = 1.0f - s[3] * opacity;
        b[0] = s[0] * opacity * b[3] + b[0] * through;
        b[1] = s[1] * opacity * b[3] + b[1] * through;
        b[2] = s[2] * opacity * b[3] + b[2] * through;
    }
}

// Whether a clipped layer is laid by plain source-atop (clipOnto), not in a mode of its own (blend::clipSpan).
bool clipsAsNormal(const LayerNode& c, const float* coverage) {
    return !coverage && (c.props.mode == BlendMode::Normal || c.props.mode == BlendMode::PassThrough);
}

bool isPassThrough(const LayerNode& n) {
    return n.isFolder() && n.props.mode == BlendMode::PassThrough && !n.props.styles.shows();
}

// What of a layer's styles is drawn in a tile; null where none is.
template <typename TileReader> const styles::Drawn* drawnOf(const LayerNode& n, const TileReader& tile) {
    return tile.styled && n.props.styles.shows() ? tile.styled->find(n, tile.tx, tile.ty) : nullptr;
}

// A clipped layer with styles, laid on its base as if the base were solid, which then keeps its own solidity (as blend::clipSpan):
// what the styles draw past the clipped layer's paint stays inside the base too. `content` null: only its styles are here.
void clipStyled(const LayerNode& c, const styles::Drawn& drawn, float* content, const float* coverage, Buffer& base, int pixels) {
    Buffer solid(static_cast<std::size_t>(pixels) * 4);
    for (int i = 0; i < pixels; ++i) {
        const float* b = base.data() + i * 4;
        float* s = solid.data() + i * 4;
        for (int ch = 0; ch < 3; ++ch)
            s[ch] = b[3] > 0.0f ? std::min(1.0f, b[ch] / b[3]) : 0.0f;
        s[3] = 1.0f;
    }
    styles::lay(c, drawn, content, coverage, solid.data(), pixels);
    for (int i = 0; i < pixels; ++i) {
        float* b = base.data() + i * 4;
        for (int ch = 0; ch < 3; ++ch)
            b[ch] = solid[static_cast<std::size_t>(i * 4 + ch)] * b[3];
    }
}

// The layers in kids[from, to), clipped to the one below them, laid on `base`, its content.
template <typename TileReader>
void clipStyledLayers(const std::vector<LayerNode>& kids, std::size_t from, std::size_t to, const TileReader& tile, Buffer& clipped,
                      Buffer& coverage, Buffer& base) {
    const int pixels = tile.pixels();
    for (std::size_t c = from; c < to; ++c) {
        const LayerNode& cl = kids[c];
        if (!cl.props.visible || cl.props.opacity <= 0)
            continue;
        const styles::Drawn* drawn = drawnOf(cl, tile);
        const bool painted = nodeContent(cl, tile, clipped);
        if (!painted && !drawn)
            continue;
        if (drawn && painted)
            styles::layPattern(*cl.props.styles, *drawn, clipped.data(), pixels);
        const float* covered = painted ? applyMask(cl, tile, clipped, coverage) : nullptr;
        if (drawn)
            clipStyled(cl, *drawn, painted ? clipped.data() : nullptr, covered, base, pixels);
        else if (clipsAsNormal(cl, covered))
            clipOnto(cl, clipped, base, pixels);
        else
            blend::clipSpan(cl.props.mode, clipped.data(), cl.props.opacityFraction(), covered, base.data(), pixels);
    }
}

// Whether the layer kids[at] or one clipped to it, up to kids[end], shows a style.
bool anyStyledIn(const std::vector<LayerNode>& kids, std::size_t at, std::size_t end) {
    for (; at < end; ++at)
        if (kids[at].props.styles.shows())
            return true;
    return false;
}

// The layer kids[at] and the layers clipped to it, up to kids[end], some with styles. Apart from compositeChildren, whose loop every layer
// without styles goes through.
template <typename TileReader>
void compositeStyled(const std::vector<LayerNode>& kids, std::size_t at, std::size_t end, const TileReader& tile, Buffer& content,
                     Buffer& clipped, Buffer& coverage, Buffer& acc) {
    const int pixels = tile.pixels();
    const LayerNode& node = kids[at];
    const styles::Drawn* drawn = drawnOf(node, tile);
    const bool painted = nodeContent(node, tile, content);
    const float* covered = nullptr;
    if (painted) {
        if (drawn)
            styles::layPattern(*node.props.styles, *drawn, content.data(), pixels);
        clipStyledLayers(kids, at + 1, end, tile, clipped, coverage, content);
        covered = applyMask(node, tile, content, coverage);
    }
    if (drawn)
        styles::lay(node, *drawn, painted ? content.data() : nullptr, covered, acc.data(), pixels);
    else if (painted && covered)
        blend::blendSpanCovered(node.props.mode, content.data(), node.props.opacityFraction(), covered, acc.data(), pixels);
    else if (painted)
        blend::blendSpan(node.props.mode, content.data(), node.props.opacityFraction(), acc.data(), pixels);
}

// A Pass Through folder's layers blend straight onto what lies below the folder; its opacity and mask then fade from that backdrop
// to the result.
template <typename TileReader> void compositePassThrough(const LayerNode& folder, const TileReader& tile, Buffer& acc) {
    const SelectionMask* mask = folder.activeMask();
    const float opacity = folder.props.opacityFraction();
    if (!mask && opacity >= 1.0f) {
        compositeChildren(folder.children, tile, acc);
        return;
    }
    const Buffer before = acc;
    compositeChildren(folder.children, tile, acc);
    Buffer coverage;
    if (mask) {
        coverage.resize(static_cast<std::size_t>(tile.pixels()));
        tile.readMask(*mask, coverage);
    }
    blend::crossFade(before.data(), mask ? coverage.data() : nullptr, opacity, acc.data(), tile.pixels());
}

template <typename TileReader> void compositeChildren(const std::vector<LayerNode>& kids, const TileReader& tile, Buffer& acc) {
    const int pixels = tile.pixels();
    // Sized when first used (content and clipped by nodeContent, coverage by the first mask), not made and cleared, 64 KB each, for
    // every tile of every folder: most tiles of most layers are empty. With the rounding without lround (unitToUnorm8), an empty
    // 3000 x 3000 canvas composited into memory already written in 3.9 ms, not 9.2.
    Buffer content, clipped, coverage;
    const std::size_t n = kids.size();
    for (std::size_t i = 0; i < n; ++i) {
        const LayerNode& node = kids[i];
        // Clipped layers belong to the nearest non-clipping layer below; a clipping layer with no base (bottom of its folder)
        // is drawn as an ordinary layer.
        if (node.props.clipping && i > 0)
            continue;
        std::size_t j = i + 1;
        while (j < n && kids[j].props.clipping)
            ++j;
        if (!node.props.visible || node.props.opacity <= 0)
            continue;
        // A Pass Through folder with clipped layers on it is the base they clip to, so it is composited on its own, as Normal.
        if (isPassThrough(node) && j == i + 1) {
            compositePassThrough(node, tile, acc);
            continue;
        }
        if (tile.styled && anyStyledIn(kids, i, j)) {
            compositeStyled(kids, i, j, tile, content, clipped, coverage, acc);
            continue;
        }
        if (!nodeContent(node, tile, content))
            continue;
        for (std::size_t c = i + 1; c < j; ++c) {
            const LayerNode& cl = kids[c];
            if (!cl.props.visible || cl.props.opacity <= 0 || !nodeContent(cl, tile, clipped))
                continue;
            const float* clippedCoverage = applyMask(cl, tile, clipped, coverage);
            if (clipsAsNormal(cl, clippedCoverage))
                clipOnto(cl, clipped, content, pixels);
            else
                blend::clipSpan(cl.props.mode, clipped.data(), cl.props.opacityFraction(), clippedCoverage, content.data(), pixels);
        }
        if (const float* covered = applyMask(node, tile, content, coverage))
            blend::blendSpanCovered(node.props.mode, content.data(), node.props.opacityFraction(), covered, acc.data(), pixels);
        else
            blend::blendSpan(node.props.mode, content.data(), node.props.opacityFraction(), acc.data(), pixels);
    }
}
}

namespace {

std::vector<QPoint> tilesOf(const QRect& r) {
    std::vector<QPoint> out;
    if (r.isEmpty())
        return out;
    for (int ty = r.top() / kT; ty <= r.bottom() / kT; ++ty)
        for (int tx = r.left() / kT; tx <= r.right() / kT; ++tx)
            out.emplace_back(tx, ty);
    return out;
}

// One job per tile on the shared pool (its threads live on, so a frame that recomposites a stroke's tiles does not start
// and join threads). The display render runs on the GUI thread only, never from inside a pool job.
template <typename F> void forEachTile(const std::vector<TileCoord>& tiles, F&& f) {
    if (tiles.size() < 4) {
        for (const TileCoord t : tiles)
            f(t.x, t.y);
        return;
    }
    WorkerPool::shared().run(int(tiles.size()), [&](int i) { f(tiles[std::size_t(i)].x, tiles[std::size_t(i)].y); });
}

// Tiles of a picture with styles made at a time. Their style tiles, up to 88 KB each with every style on, are all there at once, so a
// large canvas is made in parts; many enough that each part keeps every core busy, and what its edge tiles read twice doesn't tell.
constexpr std::size_t kTilesAtOnce = 1024;
// What a picture made once keeps from one part to the next, bytes: a part's own edge, not the canvas's whole cache.
constexpr std::int64_t kPartsLimit = std::int64_t{16} << 20;

// `draw(tiles, styled)` for the tiles of a picture of `nodes`: once, with null, when none of them shows a style.
template <typename Draw>
void inParts(const std::vector<LayerNode>& nodes, std::vector<TileCoord> tiles, int level, const Compositor::ReducedOverride* override,
             const styles::FolderPicture& folderPicture, styles::StyleCache* cache, const Draw& draw) {
    if (!styles::anyShown(nodes)) {
        draw(tiles, nullptr);
        return;
    }
    styles::StyleCache own(kPartsLimit);
    const styles::StrokeBlocks stroke{override ? override->layer : kNoLayer, override ? override->blocks : nullptr};
    std::ranges::sort(tiles, {}, [](TileCoord c) { return std::pair(c.y, c.x); });  // so a part's tiles lie together
    for (std::size_t from = 0; from < tiles.size(); from += kTilesAtOnce) {
        const std::vector<TileCoord> part(tiles.begin() + static_cast<std::ptrdiff_t>(from),
                                          tiles.begin() + static_cast<std::ptrdiff_t>(std::min(from + kTilesAtOnce, tiles.size())));
        const styles::StyleFrame styled = styles::prepare(nodes, part, level, stroke, folderPicture, cache ? cache : &own);
        draw(part, &styled);
    }
}

// inParts at full size.
template <typename Draw>
void inParts(const std::vector<LayerNode>& nodes, std::vector<TileCoord> tiles, styles::StyleCache* cache, const Draw& draw) {
    inParts(
        nodes, std::move(tiles), 0, nullptr,
        [](const LayerNode& folder, TileCoord at, const styles::StyleFrame& frame, Buffer& out) {
            return nodeContent(folder, WholeTile{at.x, at.y, &frame}, out);
        },
        cache, draw);
}

std::vector<TileCoord> coordsOf(const std::vector<QPoint>& tiles) {
    std::vector<TileCoord> out;
    out.reserve(tiles.size());
    for (const QPoint& t : tiles)
        out.push_back({t.x(), t.y()});
    return out;
}

using PaperRgb = std::array<float, 3>;

PaperRgb rgbOf(const QColor& paper) {
    return {fromUnorm8(paper.red()) * kChannelToFloat, fromUnorm8(paper.green()) * kChannelToFloat,
            fromUnorm8(paper.blue()) * kChannelToFloat};
}

// `acc` filled with the opaque paper: the layers blend against it, not against transparency. The colour comes by value: by reference, each
// float written could be it, so it was read again for every pixel.
void startOnPaper(const PaperRgb paper, Buffer& acc) {
    for (std::size_t i = 0; i < acc.size(); i += 4) {
        float* p = acc.data() + i;
        p[0] = paper[0], p[1] = paper[1], p[2] = paper[2], p[3] = 1.0f;
    }
}

// The two ways a pixel is shown. Inline, as each has two callers: GCC otherwise left them out of the loops, and a frame at full size took
// 2 to 4 % longer over the checker. Not measured with Clang.
inline void showOpaque(const float* s, std::uint8_t* dst) {
    dst[0] = toDisplay(s[0]);
    dst[1] = toDisplay(s[1]);
    dst[2] = toDisplay(s[2]);
    dst[3] = 255;
}

// The composite is premultiplied, so what shows through is (1 - alpha) of the backdrop colour.
inline void showOver(QRgb back, const float* s, std::uint8_t* dst) {
    const float through = 1.0f - s[3];
    dst[0] = toDisplay(s[0] + through * fromUnorm8(qRed(back)) * kChannelToFloat);
    dst[1] = toDisplay(s[1] + through * fromUnorm8(qGreen(back)) * kChannelToFloat);
    dst[2] = toDisplay(s[2] + through * fromUnorm8(qBlue(back)) * kChannelToFloat);
    dst[3] = 255;
}

// The picture the tiles are written into. Its pixels are taken once, before the threads: QImage::bits() detaches a shared image, and
// detaching from several threads at once races (each could write into a copy of its own).
struct Shown {
    std::uint8_t* pixels;
    qsizetype stride;
    QRect rect;  // what of it is written
};

// `show(composited, x, y, displayed)` for each pixel of the tile, `side` pixels a side, inside the picture.
template <typename Show> void writeTile(const Buffer& acc, int side, int tx, int ty, const Shown& to, const Show& show) {
    const QRect part = QRect(tx * side, ty * side, side, side).intersected(to.rect);
    for (int y = part.top(); y <= part.bottom(); ++y) {
        std::uint8_t* dst = to.pixels + y * to.stride + part.left() * 4;
        const float* s = acc.data() + ((y - ty * side) * side + (part.left() - tx * side)) * 4;
        for (int x = part.left(); x <= part.right(); ++x, s += 4, dst += 4)
            show(s, x, y, dst);
    }
}
}

void Compositor::renderOpaque(const LayerStack& stack, const QRect& rect, const QColor& paper, QImage* out) {
    const QRect r = rect.intersected(QRect(QPoint(0, 0), stack.size()));
    renderOpaqueTiles(stack, tilesOf(r), r, paper, out);
}

void Compositor::renderOpaqueTiles(const LayerStack& stack, const std::vector<QPoint>& tiles, const QRect& r, const QColor& paper,
                                   QImage* out, styles::StyleCache* styleCache) {
    Q_ASSERT(out && out->size() == stack.size() && out->format() == QImage::Format_RGBA8888_Premultiplied);
    const PaperRgb rgb = rgbOf(paper);
    const Shown to{out->bits(), out->bytesPerLine(), r};
    inParts(stack.root().children, coordsOf(tiles), styleCache, [&](const std::vector<TileCoord>& now, Styled styled) {
        forEachTile(now, [&](int tx, int ty) {
            Buffer acc(kFloats);
            startOnPaper(rgb, acc);
            compositeChildren(stack.root().children, WholeTile{tx, ty, styled}, acc);
            writeTile(acc, kT, tx, ty, to, [](const float* s, int, int, std::uint8_t* dst) { showOpaque(s, dst); });
        });
    });
}

void Compositor::renderOverBackdrop(const LayerStack& stack, const QRect& rect, const Backdrop& backdrop, QImage* out) {
    const QRect r = rect.intersected(QRect(QPoint(0, 0), stack.size()));
    renderOverBackdropTiles(stack, tilesOf(r), r, backdrop, out);
}

void Compositor::renderOverBackdropTiles(const LayerStack& stack, const std::vector<QPoint>& tiles, const QRect& r,
                                         const Backdrop& backdrop, QImage* out, styles::StyleCache* styleCache) {
    Q_ASSERT(out && out->size() == stack.size() && out->format() == QImage::Format_RGBA8888_Premultiplied);
    const Shown to{out->bits(), out->bytesPerLine(), r};
    inParts(stack.root().children, coordsOf(tiles), styleCache, [&](const std::vector<TileCoord>& now, Styled styled) {
        forEachTile(now, [&](int tx, int ty) {
            Buffer acc(kFloats, 0.0f);
            compositeChildren(stack.root().children, WholeTile{tx, ty, styled}, acc);
            writeTile(acc, kT, tx, ty, to, [&](const float* s, int x, int y, std::uint8_t* dst) { showOver(backdrop.at(x, y), s, dst); });
        });
    });
}

void Compositor::renderDisplay(const LayerStack& stack, const QRect& rect, const CanvasBackground& background, QImage* out) {
    if (background.isTransparent())
        renderOverBackdrop(stack, rect, background.backdrop(stack.size()), out);
    else
        renderOpaque(stack, rect, background.paperColor(), out);
}

QSize Compositor::tileOnCanvas(TileCoord at, const QSize& canvas) {
    const QRect on = at.pixelRect() & QRect(QPoint(0, 0), canvas);
    return on.isEmpty() ? QSize(0, 0) : on.size();
}

int Compositor::blockPixelsOnCanvas(const QSize& onCanvas, int level, int x, int y) {
    const int block = 1 << level;
    return std::clamp(onCanvas.width() - x * block, 0, block) * std::clamp(onCanvas.height() - y * block, 0, block);
}

namespace {

// Compositor::reduceTile's blocks; `whole` for a tile all on the canvas, whose blocks all have block^2 pixels. Counting each block's
// pixels on the canvas in every tile took 2 to 7 % longer a tile (levels 6 to 2); set apart, a whole tile takes what it did before.
template <bool whole> void reduceBlocks(const Tile& tile, const QSize& onCanvas, int level, float* out) {
    const int side = kT >> level, block = 1 << level;
    for (int y = 0; y < side; ++y) {
        const int rows = whole ? block : std::clamp(onCanvas.height() - y * block, 0, block);
        for (int x = 0; x < side; ++x) {
            const int columns = whole ? block : std::clamp(onCanvas.width() - x * block, 0, block);
            std::array<std::uint32_t, 4> sum{};
            for (int by = 0; by < rows; ++by) {
                const Channel* p = tile.px.data() + static_cast<std::size_t>(((y * block + by) * kT + x * block) * 4);
                for (int bx = 0; bx < columns; ++bx, p += 4)
                    for (std::size_t c = 0; c < 4; ++c)
                        sum[c] += p[c];
            }
            // A block wholly off the canvas has no pixels and sums to 0; it is never shown.
            const float share = kChannelToFloat / static_cast<float>(std::max(1, rows * columns));
            for (std::size_t c = 0; c < 4; ++c)
                out[(y * side + x) * 4 + static_cast<int>(c)] = static_cast<float>(sum[c]) * share;
        }
    }
}

}

void Compositor::reduceTile(const Tile& tile, TileCoord at, const QSize& canvas, int level, float* out) {
    const QSize onCanvas = tileOnCanvas(at, canvas);
    if (onCanvas == QSize(kT, kT))
        reduceBlocks<true>(tile, onCanvas, level, out);
    else
        reduceBlocks<false>(tile, onCanvas, level, out);
}

void Compositor::renderDisplayTilesReduced(const LayerStack& stack, const std::vector<QPoint>& tiles, const CanvasBackground& background,
                                           int level, QImage* out, const ReducedOverride* override, styles::StyleCache* styleCache) {
    const int side = kT >> level, block = 1 << level;
    const Shown to{out->bits(), out->bytesPerLine(), out->rect()};
    const bool transparent = background.isTransparent();
    const Backdrop backdrop = background.backdrop(stack.size());
    const PaperRgb paper = rgbOf(background.paperColor());
    const styles::FolderPicture folderPicture = [&](const LayerNode& folder, TileCoord at, const styles::StyleFrame& frame,
                                                    Buffer& picture) {
        return nodeContent(folder, ReducedTile{at.x, at.y, &frame, level, override}, picture);
    };
    const auto drawTile = [&](int tx, int ty, Styled styled) {
        Buffer acc(static_cast<std::size_t>(side * side * 4), 0.0f);
        if (!transparent)
            startOnPaper(paper, acc);
        compositeChildren(stack.root().children, ReducedTile{tx, ty, styled, level, override}, acc);
        if (transparent)
            writeTile(acc, side, tx, ty, to, [&](const float* s, int x, int y, std::uint8_t* dst) {
                showOver(backdrop.at(x * block + block / 2, y * block + block / 2), s, dst);  // the backdrop at the block's middle
            });
        else
            writeTile(acc, side, tx, ty, to, [](const float* s, int, int, std::uint8_t* dst) { showOpaque(s, dst); });
    };
    inParts(stack.root().children, coordsOf(tiles), level, override, folderPicture, styleCache,
            [&](const std::vector<TileCoord>& now, Styled styled) { forEachTile(now, [&](int tx, int ty) { drawTile(tx, ty, styled); }); });
}

void Compositor::renderDisplayTiles(const LayerStack& stack, const std::vector<QPoint>& tiles, const CanvasBackground& background,
                                    QImage* out, styles::StyleCache* styleCache) {
    const QRect doc(QPoint(0, 0), stack.size());
    if (background.isTransparent())
        renderOverBackdropTiles(stack, tiles, doc, background.backdrop(stack.size()), out, styleCache);
    else
        renderOpaqueTiles(stack, tiles, doc, background.paperColor(), out, styleCache);
}

namespace {

TilePtr tileOf(const Buffer& acc) {
    auto t = std::make_shared<Tile>();
    for (int i = 0; i < kFloats; ++i)
        t->px[static_cast<std::size_t>(i)] = fromUnit(acc[static_cast<std::size_t>(i)]);
    return t;
}

// `tileAt(coord, styled)` for each of `coords`, in parallel, put into `out` where it isn't null.
template <typename TileAt>
void composeTiles(const std::vector<LayerNode>& nodes, std::vector<TileCoord> coords, TiledImage* out, const TileAt& tileAt) {
    inParts(nodes, std::move(coords), nullptr, [&](const std::vector<TileCoord>& now, Styled styled) {
        std::vector<TilePtr> tiles(now.size());
        parallelFor(static_cast<int>(now.size()),
                    [&](int i) { tiles[static_cast<std::size_t>(i)] = tileAt(now[static_cast<std::size_t>(i)], styled); });
        for (std::size_t i = 0; i < now.size(); ++i)
            if (tiles[i])
                out->setTile(now[i].x, now[i].y, std::move(tiles[i]));
    });
}

}

TiledImage Compositor::flattenOverPaper(const LayerStack& stack, const QColor& paper) {
    TiledImage result(stack.size());
    const int count = result.tilesX() * result.tilesY();
    const PaperRgb rgb = rgbOf(paper);
    std::vector<TileCoord> coords;
    for (int idx = 0; idx < count; ++idx)
        coords.push_back({idx % result.tilesX(), idx / result.tilesX()});
    composeTiles(stack.root().children, std::move(coords), &result, [&](TileCoord c, Styled styled) {
        Buffer acc(kFloats);
        startOnPaper(rgb, acc);
        compositeChildren(stack.root().children, WholeTile{c.x, c.y, styled}, acc);
        return tileOf(acc);
    });
    return result;
}

namespace {

using TileSet = std::unordered_set<TileCoord, TileCoordHash>;

void collectTiles(const std::vector<LayerNode>& kids, TileSet& out);

// Every tile the layer shows in: its paint's, or its layers', and as far around as its styles reach.
void collectTiles(const LayerNode& n, TileSet& out) {
    const auto collectOwn = [&n](TileSet& own) {
        if (n.isFolder())
            collectTiles(n.children, own);
        else
            for (const auto& [coord, tile] : n.pixels.tiles())
                if (tile)
                    own.insert(coord);
    };
    if (!n.props.styles.shows()) {
        collectOwn(out);
        return;
    }
    TileSet own;
    collectOwn(own);
    const QMargins reach = n.props.styles->reach();
    for (const TileCoord c : own) {
        const QRect shown = TiledImage::tileRect(c.x, c.y).marginsAdded(reach);
        for (int ty = TiledImage::tileOf(shown.top()); ty <= TiledImage::tileOf(shown.bottom()); ++ty)
            for (int tx = TiledImage::tileOf(shown.left()); tx <= TiledImage::tileOf(shown.right()); ++tx)
                out.insert({tx, ty});
    }
}

void collectTiles(const std::vector<LayerNode>& kids, TileSet& out) {
    for (const LayerNode& n : kids)
        collectTiles(n, out);
}

}

TiledImage Compositor::flatten(const std::vector<const LayerNode*>& nodes, const QSize& size) {
    std::vector<LayerNode> kids;
    kids.reserve(nodes.size());
    for (const LayerNode* n : nodes)
        kids.push_back(*n);
    TiledImage result(size);
    // Every tile any layer has, on or off the canvas: what lies past the edge stays in the result.
    TileSet present;
    collectTiles(kids, present);
    composeTiles(kids, {present.begin(), present.end()}, &result, [&](TileCoord c, Styled styled) -> TilePtr {
        Buffer acc(kFloats, 0.0f);
        compositeChildren(kids, WholeTile{c.x, c.y, styled}, acc);
        return isZero(acc, kT * kT) ? nullptr : tileOf(acc);
    });
    return result;
}

}
