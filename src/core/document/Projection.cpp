#include "core/document/Projection.h"

#include "core/layers/Compositor.h"

#include <algorithm>
#include <map>
#include <vector>

namespace doodlebold {

Projection::Projection(const QSize& size, const CanvasBackground& background) : m_size(size), m_background(background) {
    invalidate(rect());
}

void Projection::setBackground(const CanvasBackground& background) {
    if (background == m_background)
        return;
    m_background = background;
    invalidate(rect());
}

void Projection::invalidate(const QRect& rect) {
    const QRect c = rect.intersected(this->rect());
    if (c.isEmpty())
        return;
    for (int ty = c.top() / Tile::kSize; ty <= c.bottom() / Tile::kSize; ++ty)
        for (int tx = c.left() / Tile::kSize; tx <= c.right() / Tile::kSize; ++tx) {
            m_dirty.insert(TileCoord{tx, ty});
            for (auto& [level, reduced] : m_reduced)
                if (!reduced.allDirty)
                    reduced.dirty.insert(TileCoord{tx, ty});
        }
}

const QImage& Projection::reducedImage(const LayerStack& layers, int level, const QRect& area) {
    Reduced& reduced = m_reduced[level];
    if (reduced.image.isNull()) {
        const int block = 1 << level;
        reduced.image =
            QImage((m_size.width() + block - 1) / block, (m_size.height() + block - 1) / block, QImage::Format_RGBA8888_Premultiplied);
        reduced.allDirty = true;
    }
    if (reduced.allDirty) {
        for (int ty = 0; ty * Tile::kSize < m_size.height(); ++ty)
            for (int tx = 0; tx * Tile::kSize < m_size.width(); ++tx)
                reduced.dirty.insert(TileCoord{tx, ty});
        reduced.allDirty = false;
    }
    std::vector<QPoint> tiles;
    for (auto it = reduced.dirty.begin(); it != reduced.dirty.end();) {
        if (area.isValid() && !area.intersects(it->pixelRect())) {
            ++it;
            continue;
        }
        tiles.emplace_back(it->x, it->y);
        it = reduced.dirty.erase(it);
    }
    const Compositor::ReducedOverride override{m_blocksLayer, &m_blocks};
    if (!tiles.empty())
        Compositor::renderDisplayTilesReduced(layers, tiles, m_background, level, &reduced.image,
                                              !m_blocks.empty() && m_blocksLevel == level ? &override : nullptr, &m_styles);
    return reduced.image;
}

namespace {

template <typename Visit> void forTilesIn(const QRect& r, const Visit& visit) {
    if (r.isEmpty())
        return;
    for (int ty = r.top() / Tile::kSize; ty <= r.bottom() / Tile::kSize; ++ty)
        for (int tx = r.left() / Tile::kSize; tx <= r.right() / Tile::kSize; ++tx)
            visit(TileCoord{tx, ty});
}

}

void Projection::dirtyRoundBlock(int level, TileCoord coord) {
    const auto shown = m_reduced.find(level);
    if (shown == m_reduced.end() || shown->second.allDirty)
        return;
    if (m_blocksReach.isNull())
        shown->second.dirty.insert(coord);
    else
        forTilesIn(coord.pixelRect().marginsAdded(m_blocksReach) & rect(), [&](TileCoord c) { shown->second.dirty.insert(c); });
}

void Projection::setStrokeBlocks(LayerId layer, int level, std::unordered_map<TileCoord, std::vector<float>, TileCoordHash> blocks,
                                 const QMargins& reach) {
    if (layer != m_blocksLayer || level != m_blocksLevel) {
        // The level that showed the old blocks shows its layer's tiles there again.
        for (const auto& [coord, block] : m_blocks)
            dirtyRoundBlock(m_blocksLevel, coord);
        m_blocks.clear();
        m_blocksSinceFrame.clear();
    }
    m_blocksLayer = layer;
    m_blocksLevel = level;
    m_blocksReach = reach;
    for (auto& [coord, block] : blocks) {
        dirtyRoundBlock(level, coord);
        m_blocks[coord] = std::move(block);
        m_blocksSinceFrame.insert(coord);
    }
}

void Projection::dropStrokeBlocks(LayerId layer, const QRect& rect) {
    if (m_blocks.empty() || layer != m_blocksLayer)
        return;
    forTilesIn(rect & this->rect(), [&](TileCoord coord) {
        m_blocks.erase(coord);
        m_blocksSinceFrame.erase(coord);
    });
}

void Projection::clearStrokeBlocks() {
    m_blocks.clear();
    m_blocksSinceFrame.clear();
}

namespace {

// Tile c of the canvas from the image reduced by 2^level, enlarged smoothly: the reduced pixels round it, one more all round
// so its edges mix with the right neighbours, scaled up and cut to the tile.
QImage enlargedTile(const QImage& reduced, int level, TileCoord c, const QRect& canvas) {
    const int f = 1 << level;
    const QRect r = c.pixelRect() & canvas;
    const QRect source = QRect(QPoint(r.left() / f - 1, r.top() / f - 1), QPoint(r.right() / f + 1, r.bottom() / f + 1)) & reduced.rect();
    const QImage big = reduced.copy(source).scaled(source.size() * f, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    return big.copy(r.translated(-source.topLeft() * f)).convertToFormat(QImage::Format_RGBA8888_Premultiplied);
}

}

std::unordered_map<TileCoord, QImage, TileCoordHash> Projection::takeStrokeFrameTiles(const LayerStack& layers) {
    std::unordered_map<TileCoord, QImage, TileCoordHash> out;
    if (m_blocks.empty() || m_blocksLevel <= 0 || m_blocksSinceFrame.empty())
        return out;
    // An enlarged tile's edge reads its neighbours' reduced pixels, so a stroke tile next to a changed one changes too.
    std::unordered_set<TileCoord, TileCoordHash> wanted;
    QRect area;
    const auto want = [&](TileCoord n) {
        if (n.pixelRect().intersects(rect()) && wanted.insert(n).second)
            area |= n.pixelRect();
    };
    for (const TileCoord c : m_blocksSinceFrame) {
        if (!m_blocksReach.isNull())
            forTilesIn(c.pixelRect().marginsAdded(m_blocksReach) & rect(), want);
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx)
                if (const TileCoord n{c.x + dx, c.y + dy}; m_blocks.contains(n))
                    want(n);
    }
    m_blocksSinceFrame.clear();
    if (wanted.empty())
        return out;
    const QImage& reduced = reducedImage(layers, m_blocksLevel, area.adjusted(-Tile::kSize, -Tile::kSize, Tile::kSize, Tile::kSize));
    for (const TileCoord c : wanted)
        out.emplace(c, enlargedTile(reduced, m_blocksLevel, c, rect()));
    return out;
}

void Projection::assign(const QImage& image) {
    if (image.size() != m_size || image.format() != QImage::Format_RGBA8888_Premultiplied)
        return;
    // The pixels stay shared with `image` until one of the two is written. Every writer takes them once, on its own thread, before
    // its workers start (Compositor's `out->bits()`), and that is where the copy is made, by whichever side writes first. A Move
    // dropped without a pause never writes here, so it never pays the copy: 14 ms of a pickup on a 3000 x 3000 canvas.
    m_image = image;
    m_dirty.clear();
}

void Projection::release() {
    m_image = QImage();
    m_reduced.clear();
    m_styles.clear();
    invalidate(rect());
}

const QImage& Projection::image(const LayerStack& layers, const QRect& area) {
    if (m_image.isNull() && !m_size.isEmpty())
        m_image = QImage(m_size, QImage::Format_RGBA8888_Premultiplied);  // every tile is dirty since construction or release()
    if (m_dirty.empty())
        return m_image;
    std::vector<QPoint> tiles;
    tiles.reserve(area.isValid() ? 0 : m_dirty.size());
    for (auto it = m_dirty.begin(); it != m_dirty.end();) {
        if (area.isValid() && !area.intersects(it->pixelRect())) {
            ++it;
            continue;
        }
        tiles.emplace_back(it->x, it->y);
        it = m_dirty.erase(it);
    }
    if (!tiles.empty())
        Compositor::renderDisplayTiles(layers, tiles, m_background, &m_image, &m_styles);
    return m_image;
}

namespace {

// Everything the layer shows in, its styles too.
QRect nodeBounds(const LayerNode& n) {
    QRect r;
    if (!n.isFolder())
        r = n.pixels.contentBounds();
    for (const LayerNode& c : n.children)
        r |= nodeBounds(c);
    return r.isEmpty() || !n.props.styles.shows() ? r : r.marginsAdded(n.props.styles->reach());
}

struct Placement {
    const LayerNode* node = nullptr;
    LayerId parent;
    LayerId base;   // the layer it clips onto (Compositor's compositeChildren), or none
    int keptRank = 0;  // its place among the siblings both trees keep in this folder (rankKeptSiblings)
};

using Placements = std::map<LayerId, Placement>;

// A clipping layer clips onto the nearest layer below it that doesn't clip, or onto the first layer of its folder; that first
// layer itself is drawn as an ordinary one.
void collectPlacements(const LayerNode& folder, Placements& out) {
    LayerId base;
    for (std::size_t i = 0; i < folder.children.size(); ++i) {
        const LayerNode& c = folder.children[i];
        const bool clips = c.props.clipping && i > 0;
        out[c.props.id] = {&c, folder.props.id, clips ? base : kNoLayer, 0};
        if (!clips)
            base = c.props.id;
        if (c.isFolder())
            collectPlacements(c, out);
    }
}

// Counts only the siblings the other tree has in the same folder, so a layer put in, taken out or moved away below a layer leaves
// its rank as it was: the layers around it are drawn in the same order.
void rankKeptSiblings(const LayerNode& folder, const Placements& other, Placements& mine) {
    int rank = 0;
    for (const LayerNode& c : folder.children) {
        const auto it = other.find(c.props.id);
        if (it != other.end() && it->second.parent == folder.props.id)
            mine[c.props.id].keptRank = rank++;
        if (c.isFolder())
            rankKeptSiblings(c, other, mine);
    }
}

// Properties that change the composite (renaming, locking or folding a folder does not; the paper does).
bool sameLook(const LayerProps& a, const LayerProps& b) {
    return a.mode == b.mode && a.opacity == b.opacity && a.visible == b.visible && a.clipping == b.clipping &&
           a.maskEnabled == b.maskEnabled && a.paper == b.paper && a.styles == b.styles;
}

QRect changedMask(const LayerNode& a, const LayerNode& b) {
    if (!a.mask && !b.mask)
        return {};
    if (a.mask && b.mask)
        return a.mask->differingArea(&*b.mask);
    const SelectionMask& only = a.mask ? *a.mask : *b.mask;
    return only.rect();
}

QRect changedTiles(const TileMap& a, const TileMap& b) {
    if (&a == &b)  // one list shared by both trees: nothing was written to the layer
        return {};
    QRect r;
    for (const auto& [coord, tile] : a) {
        const auto it = b.find(coord);
        if (it == b.end() || it->second != tile)
            r |= coord.pixelRect();
    }
    for (const auto& [coord, tile] : b)
        if (!a.contains(coord))
            r |= coord.pixelRect();
    return r;
}

}

QRect changedArea(const LayerStack& before, const LayerStack& after) {
    Placements pa, pb;
    collectPlacements(before.root(), pa);
    collectPlacements(after.root(), pb);
    rankKeptSiblings(before.root(), pb, pa);
    rankKeptSiblings(after.root(), pa, pb);
    const bool styled = styles::anyShown(before.root().children) || styles::anyShown(after.root().children);
    // What changes on the canvas with `area` of a layer, or of what is in the folder `id`, for the styles there.
    const auto reached = [&](const LayerStack& stack, LayerId id, const QRect& area) {
        return styled ? styles::reached(stack, id, area) : area;
    };
    QRect r;
    for (const auto& [id, p] : pa) {
        const auto it = pb.find(id);
        if (it == pb.end()) {
            r |= reached(before, p.parent, nodeBounds(*p.node));
            continue;
        }
        const Placement& q = it->second;
        const bool moved = p.parent != q.parent || p.keptRank != q.keptRank || p.base != q.base;
        if (!sameLook(p.node->props, q.node->props) || moved)
            r |= reached(before, p.parent, nodeBounds(*p.node)) | reached(after, q.parent, nodeBounds(*q.node));
        else if (!p.node->isFolder())
            r |= reached(after, id, changedTiles(p.node->pixels.tiles(), q.node->pixels.tiles()));
        if (const QRect m = changedMask(*p.node, *q.node); !m.isEmpty())
            r |= reached(after, q.parent, reached(after, id, m).intersected(nodeBounds(*p.node) | nodeBounds(*q.node)));
    }
    for (const auto& [id, q] : pb)
        if (!pa.contains(id))
            r |= reached(after, q.parent, nodeBounds(*q.node));
    return r.intersected(QRect(QPoint(0, 0), before.size()));
}

}
