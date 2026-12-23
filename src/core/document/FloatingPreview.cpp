#include "core/document/FloatingPreview.h"

#include "core/layers/Compositor.h"
#include "core/util/WorkerPool.h"

#include <algorithm>
#include <cstring>
#include <vector>

namespace doodlebold {

namespace {

// Where `id` is: from the root down, its own index and each folder's above it among their siblings. Walked by place, not by the
// folders' ids: the canvas's tree (Document::displayLayers) holds folders of its own (the onion skins, a faded track's) without
// one. Empty when the layer is not in the tree.
std::vector<std::size_t> placeOf(const LayerNode& folder, LayerId id) {
    for (std::size_t i = 0; i < folder.children.size(); ++i) {
        const LayerNode& c = folder.children[i];
        if (c.props.id == id)
            return {i};
        if (std::vector<std::size_t> below = c.isFolder() ? placeOf(c, id) : std::vector<std::size_t>{}; !below.empty()) {
            below.insert(below.begin(), i);
            return below;
        }
    }
    return {};
}

// The folders holding the layer at `place`, from the root (included) down.
template <typename Node> std::vector<Node*> foldersOn(Node& root, const std::vector<std::size_t>& place) {
    std::vector<Node*> out{&root};
    for (std::size_t depth = 0; depth + 1 < place.size(); ++depth)
        out.push_back(&out.back()->children[place[depth]]);
    return out;
}

// The nodes painted after the layer at `place` in paint order (bottom → top): first its later siblings, then those of its
// folder, and so on up to the top.
std::vector<const LayerNode*> laterNodes(const LayerNode& root, const std::vector<std::size_t>& place) {
    std::vector<const LayerNode*> out;
    const std::vector<const LayerNode*> folders = foldersOn(root, place);
    for (std::size_t depth = place.size(); depth-- > 0;) {
        const LayerNode& folder = *folders[depth];
        for (std::size_t i = place[depth] + 1; i < folder.children.size(); ++i)
            out.push_back(&folder.children[i]);
    }
    return out;
}

// The layer's opacity as shown: its own times its folders' (a faded track's among them); 0 when it or one of them is hidden.
double shownOpacity(const LayerNode& root, const std::vector<std::size_t>& place, const LayerNode& layer) {
    double opacity = layer.props.visible ? static_cast<double>(layer.props.opacityFraction()) : 0.0;
    const std::vector<const LayerNode*> folders = foldersOn(root, place);
    for (std::size_t depth = 1; depth < folders.size(); ++depth)
        opacity *= folders[depth]->props.visible ? static_cast<double>(folders[depth]->props.opacityFraction()) : 0.0;
    return opacity;
}

// Rows of a new picture written at a time when it is first written on the shared workers: one row of tiles. The compositor writes a
// picture a tile at a time, 16 tiles to each 4 KB memory page across, so its workers wait on each other for the same new pages:
// compositing an empty 3000 x 3000 canvas took 14 to 16 ms into a new picture, and 3.9 ms after 2.3 ms of first writes in bands of
// this height. No other height was tried.
constexpr int kFirstWriteBandRows = Tile::kSize;

// `img`'s new memory written once, a band of rows to a worker, before the compositor writes it a tile at a time.
void writeFirstInBands(QImage& img) {
    std::uint8_t* const bits = img.bits();  // taken here, once: from several threads at once a detach would race
    const qsizetype stride = img.bytesPerLine();
    const int height = img.height();
    WorkerPool::shared().run((height + kFirstWriteBandRows - 1) / kFirstWriteBandRows, [&](int band) {
        const int from = band * kFirstWriteBandRows, rows = std::min(kFirstWriteBandRows, height - from);
        std::memset(bits + qsizetype(from) * stride, 0, std::size_t(rows) * std::size_t(stride));
    });
}

// TiledImage::toImage's picture of `r`, each row of tiles made on a shared worker, and only the room no tile covers cleared (toImage
// clears all of it first, then writes the tiles over that, on one thread): on a 3000 x 3000 layer, 4 ms against 29.
QImage pictureByTileRows(const TiledImage& pixels, const QRect& r) {
    QImage img(r.size(), QImage::Format_RGBA8888_Premultiplied);
    if (r.isEmpty())
        return img;
    std::uint8_t* const bits = img.bits();  // taken here, once: from several threads at once a detach would race
    const qsizetype stride = img.bytesPerLine();
    const QRect painted = r.intersected(pixels.paintArea());
    const int firstRow = TiledImage::tileOf(r.top()), firstColumn = TiledImage::tileOf(r.left());
    const int lastColumn = TiledImage::tileOf(r.right());
    WorkerPool::shared().run(TiledImage::tileOf(r.bottom()) - firstRow + 1, [&](int job) {
        const int ty = firstRow + job;
        for (int tx = firstColumn; tx <= lastColumn; ++tx) {
            const QRect inPicture = TiledImage::tileRect(tx, ty).intersected(r);
            const QRect part = inPicture.intersected(painted);
            const Tile* t = part.isEmpty() ? nullptr : pixels.tile(tx, ty);
            for (int y = inPicture.top(); y <= inPicture.bottom(); ++y) {
                std::uint8_t* dst = bits + qsizetype(y - r.top()) * stride + qsizetype(inPicture.left() - r.left()) * 4;
                if (!t || y < part.top() || y > part.bottom()) {
                    std::memset(dst, 0, std::size_t(inPicture.width()) * 4);
                    continue;
                }
                std::memset(dst, 0, std::size_t(part.left() - inPicture.left()) * 4);
                std::uint8_t* at = dst + qsizetype(part.left() - inPicture.left()) * 4;
                const Channel* src = t->at(part.left() - tx * Tile::kSize, y - ty * Tile::kSize);
                for (int i = 0; i < part.width() * 4; ++i)
                    at[i] = toUnorm8(src[i]);
                std::memset(at + qsizetype(part.width()) * 4, 0, std::size_t(inPicture.right() - part.right()) * 4);
            }
        }
    });
    return img;
}

}

FloatingPreview buildFloatingPreview(const LayerStack& layers, LayerId id, const TiledImage& rest, const TiledImage& part, const QRect& box,
                                     const CanvasBackground& background) {
    FloatingPreview out;
    out.box = box;
    const LayerNode* layer = layers.find(id);
    if (!layer)
        return out;
    const std::vector<std::size_t> place = placeOf(layers.root(), id);
    out.opacity = shownOpacity(layers.root(), place, *layer);
    // Only the rectangle round the tiles the lifted pixels have is made into a picture, and uploaded: under a mask that shows a
    // 1200 px square of a 3000 px layer, a sixth of the box.
    const QRect tiles = part.contentBounds(false).intersected(box);
    out.sourceRect = tiles.isEmpty() ? box : tiles;
    out.source = pictureByTileRows(part, out.sourceRect);

    if (const std::vector<const LayerNode*> later = laterNodes(layers.root(), place); !later.empty()) {
        const TiledImage flat = Compositor::flatten(later, layers.size());
        if (!flat.isEmpty())
            out.above = pictureByTileRows(flat, flat.rect());
    }

    // The picture below: a copy of the tree with the layer reduced to `rest` and everything painted after it removed. The layer and the
    // folders it is in are without their styles: the graphics card draws the lifted pixels plain, and a shadow of the rest alone would
    // be no layer's.
    LayerStack tree = layers;
    for (std::size_t depth = 0; LayerNode* folder : foldersOn(tree.root(), place)) {
        folder->children.resize(place[depth++] + 1);
        folder->props.styles = {};
    }
    LayerNode& left = *tree.find(id);
    left.pixels = rest;
    left.props.styles = {};
    out.below = QImage(tree.size(), QImage::Format_RGBA8888_Premultiplied);
    writeFirstInBands(out.below);
    Compositor::renderDisplay(tree, QRect(QPoint(0, 0), tree.size()), background, &out.below);
    return out;
}

}
