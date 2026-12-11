#include "core/document/Projection.h"

#include "core/layers/Compositor.h"

#include <algorithm>
#include <map>
#include <thread>
#include <utility>
#include <vector>

namespace doodlebold {

Projection::Projection(const QSize& size, const CanvasBackground& background) : m_size(size), m_background(background) {
    invalidate(rect());
}

Projection::~Projection() {
    waitForScale();
}

Projection& Projection::operator=(Projection&& other) noexcept {
    waitForScale();
    other.waitForScale();
    m_size = other.m_size;
    m_background = std::move(other.m_background);
    m_image = std::move(other.m_image);
    m_dirty = std::move(other.m_dirty);
    m_reduced = std::move(other.m_reduced);
    m_blocksLayer = other.m_blocksLayer;
    m_blocksLevel = other.m_blocksLevel;
    m_blocks = std::move(other.m_blocks);
    m_blocksSinceFrame = std::move(other.m_blocksSinceFrame);
    return *this;
}

void Projection::waitForScale() {
    if (!m_scale.valid())
        return;
    m_scale.wait();
    m_scale = {};
}

std::shared_future<QImage> Projection::scaledInBackground(const LayerStack& layers, const QSize& size) {
    const QImage& whole = image(layers);  // waits for an earlier scale if it has tiles to recomposite
    waitForScale();
    std::promise<QImage> scaled;
    m_scale = scaled.get_future().share();
    // Where the pixels are, not the QImage: a copy of it would share them, and the next write would copy all of them first.
    std::thread([bits = whole.constBits(), whole = whole.size(), bytesPerLine = whole.bytesPerLine(), format = whole.format(), size,
                 scaled = std::move(scaled)]() mutable {
        const QImage view(bits, whole.width(), whole.height(), bytesPerLine, format);
        scaled.set_value(view.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation));
    }).detach();
    return m_scale;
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
                                              !m_blocks.empty() && m_blocksLevel == level ? &override : nullptr);
    return reduced.image;
}

void Projection::setStrokeBlocks(LayerId layer, int level, std::unordered_map<TileCoord, std::vector<float>, TileCoordHash> blocks) {
    if (layer != m_blocksLayer || level != m_blocksLevel) {
        // The level that showed the old blocks shows its layer's tiles there again.
        if (const auto shown = m_reduced.find(m_blocksLevel); shown != m_reduced.end() && !shown->second.allDirty)
            for (const auto& [coord, block] : m_blocks)
                shown->second.dirty.insert(coord);
        m_blocks.clear();
        m_blocksSinceFrame.clear();
    }
    m_blocksLayer = layer;
    m_blocksLevel = level;
    const auto shown = m_reduced.find(level);
    for (auto& [coord, block] : blocks) {
        if (shown != m_reduced.end() && !shown->second.allDirty)
            shown->second.dirty.insert(coord);
        m_blocks[coord] = std::move(block);
        m_blocksSinceFrame.insert(coord);
    }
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
    for (const TileCoord c : m_blocksSinceFrame)
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx)
                if (const TileCoord n{c.x + dx, c.y + dy};
                    m_blocks.contains(n) && n.pixelRect().intersects(rect()) && wanted.insert(n).second)
                    area |= n.pixelRect();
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
    waitForScale();
    m_image = image;
    m_image.detach();  // recompositing writes from several threads: the pixels must not be shared with `image`
    m_dirty.clear();
}

void Projection::release() {
    waitForScale();
    m_image = QImage();
    m_reduced.clear();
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
    if (!tiles.empty()) {
        waitForScale();
        Compositor::renderDisplayTiles(layers, tiles, m_background, &m_image);
    }
    return m_image;
}

bool Projection::catchUpSome(const LayerStack& layers, std::size_t most) {
    if (m_image.isNull() && !m_size.isEmpty())
        m_image = QImage(m_size, QImage::Format_RGBA8888_Premultiplied);
    std::vector<QPoint> tiles;
    tiles.reserve(std::min(most, m_dirty.size()));
    for (auto it = m_dirty.begin(); it != m_dirty.end() && tiles.size() < most;) {
        tiles.emplace_back(it->x, it->y);
        it = m_dirty.erase(it);
    }
    if (!tiles.empty()) {
        waitForScale();
        Compositor::renderDisplayTiles(layers, tiles, m_background, &m_image);
    }
    return !m_dirty.empty();
}

namespace {

QRect nodeBounds(const LayerNode& n) {
    if (!n.isFolder())
        return n.pixels.contentBounds();
    QRect r;
    for (const LayerNode& c : n.children)
        r |= nodeBounds(c);
    return r;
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
           a.maskEnabled == b.maskEnabled && a.paper == b.paper;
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
    QRect r;
    for (const auto& [id, p] : pa) {
        const auto it = pb.find(id);
        if (it == pb.end()) {
            r |= nodeBounds(*p.node);
            continue;
        }
        const Placement& q = it->second;
        const bool moved = p.parent != q.parent || p.keptRank != q.keptRank || p.base != q.base;
        if (!sameLook(p.node->props, q.node->props) || moved)
            r |= nodeBounds(*p.node) | nodeBounds(*q.node);
        else if (!p.node->isFolder())
            r |= changedTiles(p.node->pixels.tiles(), q.node->pixels.tiles());
        if (const QRect m = changedMask(*p.node, *q.node); !m.isEmpty())
            r |= m.intersected(nodeBounds(*p.node) | nodeBounds(*q.node));
    }
    for (const auto& [id, q] : pb)
        if (!pa.contains(id))
            r |= nodeBounds(*q.node);
    return r.intersected(QRect(QPoint(0, 0), before.size()));
}

}
