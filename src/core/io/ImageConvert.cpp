#include "core/io/ImageConvert.h"

#include "core/animation/AnimationOps.h"
#include "core/layers/Compositor.h"
#include "core/util/ParallelFor.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <new>

namespace doodlebold::io {

namespace {

constexpr int kT = Tile::kSize;
constexpr int kBitsPerByte = 8;

bool isDeep(const QImage& img) {
    switch (img.format()) {
    case QImage::Format_Grayscale16:
    case QImage::Format_BGR30:
    case QImage::Format_RGB30:
    case QImage::Format_A2BGR30_Premultiplied:
    case QImage::Format_A2RGB30_Premultiplied: return true;
    default: return img.depth() > 32;
    }
}

inline Channel premul(int c, int a) {
    return static_cast<Channel>(mulChannel(c, a));
}

// Writes the pixels of tile (tx, ty) from `src` (RGBA8888, or RGBA64 when `deep`), premultiplied. False if they are all transparent.
bool fillFromPicture(Tile& tile, int tx, int ty, const QImage& src, bool deep) {
    const int w = src.width(), h = src.height();
    bool any = false;
    for (int y = 0; y < kT && ty * kT + y < h; ++y) {
        const int sy = ty * kT + y;
        for (int x = 0; x < kT && tx * kT + x < w; ++x) {
            const int sx = tx * kT + x;
            int c[4];
            if (deep) {
                const auto* p = reinterpret_cast<const std::uint16_t*>(src.constScanLine(sy)) + sx * 4;
                for (int i = 0; i < 4; ++i)
                    c[i] = p[i];
            } else {
                const std::uint8_t* p = src.constScanLine(sy) + sx * 4;
                for (int i = 0; i < 4; ++i)
                    c[i] = fromUnorm8(p[i]);
            }
            if (c[3] == 0)
                continue;
            Channel* d = tile.at(x, y);
            d[0] = premul(c[0], c[3]);
            d[1] = premul(c[1], c[3]);
            d[2] = premul(c[2], c[3]);
            d[3] = static_cast<Channel>(c[3]);
            any = true;
        }
    }
    return any;
}

QImage::Format layerSourceFormat(const QImage& picture) {
    return isDeep(picture) ? QImage::Format_RGBA64 : QImage::Format_RGBA8888;
}

}

TiledImage layerFromImage(const QImage& picture) {
    TiledImage out(picture.size());
    if (picture.isNull())
        return out;
    const bool deep = isDeep(picture);
    const QImage src = picture.convertToFormat(layerSourceFormat(picture));
    const int count = out.tilesX() * out.tilesY();
    std::vector<std::shared_ptr<Tile>> tiles(static_cast<std::size_t>(count));
    parallelFor(count, [&](int idx) {
        const int tx = idx % out.tilesX(), ty = idx / out.tilesX();
        auto tile = std::make_shared<Tile>();
        if (fillFromPicture(*tile, tx, ty, src, deep))
            tiles[static_cast<std::size_t>(idx)] = std::move(tile);
    });
    for (int idx = 0; idx < count; ++idx)
        if (tiles[static_cast<std::size_t>(idx)])
            out.setTile(idx % out.tilesX(), idx / out.tilesX(), std::move(tiles[static_cast<std::size_t>(idx)]));
    return out;
}

std::optional<TiledImage> layerFromImage(const QImage& picture, file_limits::DecodeBudget& budget) {
    if (picture.isNull())
        return TiledImage(picture.size());
    const bool deep = isDeep(picture);
    const QImage::Format format = layerSourceFormat(picture);
    // The converted copy, held while the tiles are made (none when the picture is in that format already, but counted all the same).
    const std::int64_t converting =
        std::int64_t(picture.width()) * picture.height() * (QImage::toPixelFormat(format).bitsPerPixel() / kBitsPerByte);
    if (!budget.take(converting))
        return std::nullopt;
    const QImage src = picture.convertToFormat(format);
    const auto fill = [&](Tile& tile, int tx, int ty, const QRect&) { return fillFromPicture(tile, tx, ty, src, deep); };
    std::optional<TiledImage> out = layerWithin(budget, picture.size(), picture.rect(), fill);
    budget.giveBack(converting);
    return out;
}

std::optional<TiledImage> layerWithin(file_limits::DecodeBudget& budget, const QSize& canvas, const QRect& rect, const FillTile& fill,
                                      PastCanvas past) {
    TiledImage out(canvas);
    const QRect area = rect.intersected(past == PastCanvas::Keep ? out.paintArea() : out.rect());
    if (area.isEmpty())
        return out;
    const QRect range = out.tileRange(area);
    std::vector<TilePtr> tiles(std::size_t(range.width()) * std::size_t(range.height()));
    std::atomic<bool> spent{false};
    parallelFor(int(tiles.size()), [&](int i) {
        if (spent)
            return;
        if (!budget.take(sizeof(Tile))) {
            spent = true;
            return;
        }
        // An exception couldn't leave this thread, so running out of memory counts as the budget running out.
        std::shared_ptr<Tile> tile(new (std::nothrow) Tile);
        const int tx = range.left() + i % range.width(), ty = range.top() + i / range.width();
        if (!tile)
            spent = true;
        else if (fill(*tile, tx, ty, TiledImage::tileRect(tx, ty).intersected(area)))
            tiles[std::size_t(i)] = budget.kept(std::move(tile));
        else
            budget.giveBack(sizeof(Tile));
    });
    if (spent)
        return std::nullopt;
    for (std::size_t i = 0; i < tiles.size(); ++i)
        if (tiles[i])
            out.setTile(range.left() + int(i) % range.width(), range.top() + int(i) / range.width(), std::move(tiles[i]));
    return out;
}

QImage flattenedPicture(const DocumentContent& content, bool keepAlpha) {
    // An animation's beat as the canvas shows it: a faded track's layers in a folder at its opacity (the same stack otherwise).
    const LayerStack stack = animation_ops::beatStack(content.state, content.state.animation.beat);
    const bool alpha = keepAlpha && hasTransparentBackground(content);
    TiledImage flat;
    if (alpha) {
        std::vector<const LayerNode*> nodes;
        for (const LayerNode& n : stack.root().children)
            nodes.push_back(&n);
        flat = Compositor::flatten(nodes, stack.size());
    } else {
        flat =
            Compositor::flattenOverPaper(stack, hasTransparentBackground(content) ? QColor(Qt::white) : content.background().paperColor());
    }
    QImage out(stack.size(), alpha ? QImage::Format_RGBA8888 : QImage::Format_RGB888);
    if (out.isNull())
        return out;
    out.setDotsPerMeterX(dotsPerMeter(content.resolution));
    out.setDotsPerMeterY(dotsPerMeter(content.resolution));
    // The pixels are taken here, once, as Compositor::renderOpaqueTiles does: QImage::scanLine() detaches, and every thread calling
    // it for every pixel both raced and took about half of a JPEG save's time.
    std::uint8_t* const pixels = out.bits();
    const qsizetype stride = out.bytesPerLine();
    parallelFor(flat.tilesY(), [&](int ty) {
        for (int tx = 0; tx < flat.tilesX(); ++tx) {
            const Tile* t = flat.tile(tx, ty);
            for (int y = ty * kT; y < std::min(out.height(), (ty + 1) * kT); ++y) {
                for (int x = tx * kT; x < std::min(out.width(), (tx + 1) * kT); ++x) {
                    const Channel* p = t ? t->at(x % kT, y % kT) : nullptr;
                    const int a = p ? p[3] : 0;
                    if (alpha) {
                        // Straight colour: premultiplied value / alpha, rounded to the nearest level.
                        std::uint8_t* d = pixels + y * stride + x * 4;
                        for (int c = 0; c < 3; ++c)
                            d[c] = a == 0 ? 0 : static_cast<std::uint8_t>(std::min(255, (p[c] * 255 + a / 2) / a));
                        d[3] = toUnorm8(a);
                    } else {
                        std::uint8_t* d = pixels + y * stride + x * 3;
                        for (int c = 0; c < 3; ++c)
                            d[c] = p ? toUnorm8(p[c]) : 0;
                    }
                }
            }
        }
    });
    return out;
}

int dotsPerMeter(double pixelsPerInch) {
    return static_cast<int>(std::lround(pixelsPerInch / 0.0254));
}

double pixelsPerInch(int dotsPerMeter) {
    return dotsPerMeter * 0.0254;
}

TiledImage mergedLayer(const DocumentContent& content) {
    const auto& kids = content.state.layers.root().children;
    if (kids.size() == 1 && !kids[0].isFolder() && kids[0].props.visible && kids[0].props.mode == BlendMode::Normal &&
        kids[0].props.opacity == 100 && !kids[0].props.paper.shows() && !kids[0].props.styles.shows())
        return kids[0].pixels;
    std::vector<const LayerNode*> nodes;
    nodes.reserve(kids.size());
    for (const LayerNode& n : kids)
        nodes.push_back(&n);
    return Compositor::flatten(nodes, content.size());
}

namespace {

DocumentContent contentHolding(const QSize& size, TiledImage pixels) {
    DocumentContent c;
    c.state.layers = LayerStack(size);
    LayerNode layer = c.state.layers.makeRaster(c.state.layers.nextLayerName());
    layer.pixels = std::move(pixels);
    c.state.current = c.state.layers.insert(std::move(layer), kNoLayer, -1);
    return c;
}

}

DocumentContent contentFromPicture(const QImage& picture) {
    return contentHolding(picture.size(), layerFromImage(picture));
}

std::optional<DocumentContent> contentFromPicture(const QImage& picture, file_limits::DecodeBudget& budget) {
    std::optional<TiledImage> pixels = layerFromImage(picture, budget);
    if (!pixels)
        return std::nullopt;
    return contentHolding(picture.size(), std::move(*pixels));
}

}
