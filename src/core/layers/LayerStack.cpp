#include "core/layers/LayerStack.h"

#include <QSet>

#include <algorithm>
#include <array>
#include <memory>
#include <vector>
#include <ranges>

namespace doodlebold {

void bakeMask(LayerNode& node) {
    const SelectionMask* mask = node.activeMask();
    if (!mask || node.isFolder())
        return;
    const TileMap tiles = node.pixels.tiles();  // copy: writableTile() changes the map
    const QRect area = mask->area();
    std::array<std::uint16_t, Tile::kSize> row{};
    for (const auto& [coord, tile] : tiles) {
        if (!tile)
            continue;
        // Under a mask tile wholly shown the pixels stay as they are (a channel times kOne is itself), and under none, wholly
        // hidden, they go: only the tiles under the mask's edge are worked out, which the Move tool's drag start waits for.
        if (area.contains(coord.pixelRect())) {
            const SelectionTile* covering = mask->tile(coord.x, coord.y);
            if (!covering) {
                node.pixels.setTile(coord.x, coord.y, nullptr);
                continue;
            }
            if (SelectionMask::isFull(covering))
                continue;
        }
        Tile* t = node.pixels.writableTile(coord.x, coord.y);
        for (int y = 0; y < Tile::kSize; ++y) {
            mask->storedRow(coord.y * Tile::kSize + y, coord.x * Tile::kSize, Tile::kSize, row.data());  // past the canvas too
            for (int x = 0; x < Tile::kSize; ++x) {
                const unsigned m = row[static_cast<std::size_t>(x)];
                Channel* p = t->at(x, y);
                for (int c = 0; c < 4; ++c)
                    p[c] = static_cast<Channel>(mulChannel(p[c], int(m)));
            }
        }
    }
    node.pixels.squeeze();
    node.mask.reset();
}

namespace {

// Where in a rect lies past the canvas: up to four strips round it.
std::vector<QRect> pastCanvasParts(const QRect& r, const QRect& canvas) {
    if (canvas.contains(r))
        return {};
    if (!r.intersects(canvas))
        return {r};
    std::vector<QRect> parts;
    if (r.top() < canvas.top())
        parts.emplace_back(QPoint(r.left(), r.top()), QPoint(r.right(), canvas.top() - 1));
    if (r.bottom() > canvas.bottom())
        parts.emplace_back(QPoint(r.left(), canvas.bottom() + 1), QPoint(r.right(), r.bottom()));
    const int top = std::max(r.top(), canvas.top()), bottom = std::min(r.bottom(), canvas.bottom());
    if (r.left() < canvas.left())
        parts.emplace_back(QPoint(r.left(), top), QPoint(canvas.left() - 1, bottom));
    if (r.right() > canvas.right())
        parts.emplace_back(QPoint(canvas.right() + 1, top), QPoint(r.right(), bottom));
    return parts;
}

// The bounds of the pixels with any coverage past the canvas: only the tiles not wholly on it are looked at.
QRect pixelsPastCanvas(const TiledImage& pixels, const QRect& canvas) {
    QRect bounds;
    for (const auto& [coord, t] : pixels.tiles()) {
        const QRect tr = coord.pixelRect();
        if (!t || canvas.contains(tr))
            continue;
        int x0 = Tile::kSize, y0 = Tile::kSize, x1 = -1, y1 = -1;
        for (int y = 0; y < Tile::kSize; ++y)
            for (int x = 0; x < Tile::kSize; ++x)
                if (t->at(x, y)[3] && !canvas.contains(tr.left() + x, tr.top() + y)) {
                    x0 = std::min(x0, x), x1 = std::max(x1, x);
                    y0 = std::min(y0, y), y1 = std::max(y1, y);
                }
        if (x1 >= 0)
            bounds |= QRect(QPoint(tr.left() + x0, tr.top() + y0), QPoint(tr.left() + x1, tr.top() + y1));
    }
    return bounds;
}

LayerNode* findIn(LayerNode& n, LayerId id, LayerNode** parent) {
    for (LayerNode& c : n.children) {
        if (c.props.id == id) {
            if (parent)
                *parent = &n;
            return &c;
        }
        if (c.isFolder())
            if (LayerNode* r = findIn(c, id, parent))
                return r;
    }
    return nullptr;
}

void collectDisplay(const LayerNode& folder, bool includeCollapsed, std::vector<const LayerNode*>& out) {
    for (const auto& it : std::views::reverse(folder.children)) {
        out.push_back(&it);
        if (it.isFolder() && (includeCollapsed || it.props.expanded))
            collectDisplay(it, includeCollapsed, out);
    }
}

void forEachIn(const LayerNode& n, const std::function<void(const LayerNode&)>& f) {
    for (const LayerNode& c : n.children) {
        f(c);
        if (c.isFolder())
            forEachIn(c, f);
    }
}

}

QRect paintPastCanvas(const LayerNode& node, const QSize& canvas) {
    if (!node.isFolder())
        return pixelsPastCanvas(node.pixels, QRect(QPoint(0, 0), canvas));
    QRect bounds;
    for (const LayerNode& child : node.children)
        bounds |= paintPastCanvas(child, canvas);
    return bounds;
}

namespace {

QRect paintedBounds(const LayerNode& node) {
    if (!node.isFolder())
        return node.pixels.contentBounds(true);
    QRect bounds;
    for (const LayerNode& child : node.children)
        bounds |= paintedBounds(child);
    return bounds;
}

// Shows the tiles a layer, or the layers in a folder, paint in outside `near`.
void showPaintedTilesOutside(SelectionMask& mask, const LayerNode& node, const QRect& near) {
    if (node.isFolder()) {
        for (const LayerNode& child : node.children)
            showPaintedTilesOutside(mask, child, near);
        return;
    }
    for (const auto& [c, t] : node.pixels.tiles())
        if (t && !near.contains(c.pixelRect()))
            mask.fillRect(c.pixelRect(), SelectionMask::kOne);
}

}

void showPaintPastCanvas(SelectionMask& mask, const LayerNode& node) {
    const QRect canvas = mask.rect();
    if (paintPastCanvas(node, canvas.size()).isEmpty())
        return;
    // The off-canvas part of the whole painted box: a move carries the box, and where its paint is on the canvas alone the mask
    // beside it past the canvas shows too, as the mask on the canvas does. As far as a move goes over every tile of its box
    // (TiledImage::kNearCanvas); farther, the tiles painted alone, so paint left far apart costs its own tiles and not the room
    // between (a layer whose paint lies at two corners of its reach would otherwise make a mask of every tile between).
    const QRect near =
        canvas.adjusted(-TiledImage::kNearCanvas, -TiledImage::kNearCanvas, TiledImage::kNearCanvas, TiledImage::kNearCanvas);
    for (const QRect& part : pastCanvasParts(paintedBounds(node).intersected(near), canvas))
        mask.fillRect(part, SelectionMask::kOne);
    showPaintedTilesOutside(mask, node, near);
    mask.squeeze();
}

namespace {

// A pixel's values in a tile: premultiplied red, green, blue and alpha.
constexpr std::size_t kTileChannels = Tile::kValues / (Tile::kSize * Tile::kSize);

// Whether the tile at `coord` holds a value, in any channel, outside `canvas`.
bool tileHoldsPastCanvas(const Tile& t, TileCoord coord, const QRect& canvas) {
    const QRect tr = coord.pixelRect();
    for (int y = 0; y < Tile::kSize; ++y)
        for (int x = 0; x < Tile::kSize; ++x) {
            const Channel* p = t.at(x, y);
            if (!canvas.contains(tr.left() + x, tr.top() + y) && std::any_of(p, p + kTileChannels, [](Channel v) { return v != 0; }))
                return true;
        }
    return false;
}

// Only the tiles not wholly on the canvas are looked at.
bool reachesPastCanvas(const TileCoord& coord, const TilePtr& t, const QRect& canvas) {
    return t && !canvas.contains(coord.pixelRect()) && tileHoldsPastCanvas(*t, coord, canvas);
}

bool pixelsHoldPastCanvas(const TiledImage& pixels, const QRect& canvas) {
    return std::ranges::any_of(pixels.tiles(), [&](const auto& entry) { return reachesPastCanvas(entry.first, entry.second, canvas); });
}

void cropPixels(TiledImage& pixels, const QRect& canvas) {
    std::vector<TileCoord> cut;  // gathered first: setTile changes the list
    for (const auto& [coord, t] : pixels.tiles())
        if (reachesPastCanvas(coord, t, canvas))
            cut.push_back(coord);
    for (const TileCoord c : cut) {
        const QRect tr = c.pixelRect();
        const QRect on = tr.intersected(canvas);
        if (on.isEmpty()) {
            pixels.setTile(c.x, c.y, nullptr);
            continue;
        }
        const Tile& from = *pixels.tile(c.x, c.y);
        auto kept = std::make_shared<Tile>();
        const int x0 = on.left() - tr.left();
        for (int y = on.top() - tr.top(); y <= on.bottom() - tr.top(); ++y)
            std::copy_n(from.at(x0, y), std::size_t(on.width()) * kTileChannels, kept->at(x0, y));
        const bool empty = std::ranges::all_of(kept->px, [](Channel v) { return v == 0; });
        pixels.setTile(c.x, c.y, empty ? nullptr : TilePtr(std::move(kept)));
    }
}

void cropMask(SelectionMask& mask) {
    if (!mask.holdsOffCanvas())
        return;
    SelectionMask on = mask.onCanvas();
    on.keepOffCanvas();  // still a layer's mask, which keeps what is moved past the canvas from here on
    mask = std::move(on);
}

}

bool holdsPastCanvas(const std::vector<LayerNode>& nodes, const QSize& canvas) {
    const QRect area(QPoint(0, 0), canvas);
    return std::ranges::any_of(nodes, [&](const LayerNode& n) {
        return !n.isText() &&
               (pixelsHoldPastCanvas(n.pixels, area) || (n.mask && n.mask->holdsOffCanvas()) || holdsPastCanvas(n.children, canvas));
    });
}

void cropToCanvas(std::vector<LayerNode>& nodes, const QSize& canvas) {
    const QRect area(QPoint(0, 0), canvas);
    for (LayerNode& n : nodes) {
        // A text layer's pixels aren't drawn again from its text as the file opens, and a move finds the layer by them: cropped
        // wholly away, it could never be moved back. It is kept whole, mask and all; text is small.
        if (n.isText())
            continue;
        cropPixels(n.pixels, area);
        if (n.mask)
            cropMask(*n.mask);
        cropToCanvas(n.children, canvas);
    }
}

LayerStack::LayerStack(const QSize& size) : m_size(size) {
    m_root.props.kind = LayerKind::Folder;
    m_root.props.mode = BlendMode::PassThrough;
}

LayerNode* LayerStack::find(LayerId id) {
    if (id == kNoLayer)
        return nullptr;
    return findIn(m_root, id, nullptr);
}

const LayerNode* LayerStack::find(LayerId id) const {
    return const_cast<LayerStack*>(this)->find(id);
}

LayerNode* LayerStack::parentOf(LayerId id) {
    LayerNode* parent = nullptr;
    return findIn(m_root, id, &parent) ? parent : nullptr;
}

const LayerNode* LayerStack::parentOf(LayerId id) const {
    return const_cast<LayerStack*>(this)->parentOf(id);
}

int LayerStack::indexOf(LayerId id) const {
    const LayerNode* p = parentOf(id);
    if (!p)
        return -1;
    for (std::size_t i = 0; i < p->children.size(); ++i)
        if (p->children[i].props.id == id)
            return static_cast<int>(i);
    return -1;
}

int LayerStack::depthOf(LayerId id) const {
    int depth = -1;
    for (const LayerNode* p = parentOf(id); p; p = p == &m_root ? nullptr : parentOf(p->props.id))
        ++depth;
    return depth;
}

int LayerStack::folderLevels(const LayerNode& node) {
    if (!node.isFolder())
        return 0;
    int deepest = 0;
    for (const LayerNode& c : node.children)
        deepest = std::max(deepest, folderLevels(c));
    return deepest + 1;
}

bool LayerStack::isAncestor(LayerId ancestor, LayerId id) const {
    for (const LayerNode* p = parentOf(id); p && p != &m_root; p = parentOf(p->props.id))
        if (p->props.id == ancestor)
            return true;
    return false;
}

LayerNode LayerStack::makeRaster(const QString& name) {
    LayerNode n;
    n.props.id = allocateId();
    n.props.kind = LayerKind::Raster;
    n.props.name = name;
    n.pixels = TiledImage(m_size);
    return n;
}

LayerNode LayerStack::makeFolder(const QString& name) {
    LayerNode n;
    n.props.id = allocateId();
    n.props.kind = LayerKind::Folder;
    n.props.name = name;
    n.props.mode = BlendMode::Normal;
    return n;
}

LayerNode LayerStack::makeText(const QString& name, TextContent content) {
    LayerNode n;
    n.props.id = allocateId();
    n.props.kind = LayerKind::Text;
    n.props.name = name;
    n.pixels = TiledImage(m_size);
    n.text = std::move(content);
    return n;
}

LayerId LayerStack::insert(LayerNode node, LayerId parent, int index) {
    LayerNode* p = parent == kNoLayer ? &m_root : find(parent);
    if (!p || !p->isFolder())
        p = &m_root;
    if (node.props.id == kNoLayer)
        node.props.id = allocateId();
    m_nextId = std::max(m_nextId, node.props.id.value() + 1);
    const int n = static_cast<int>(p->children.size());
    const int at = (index < 0 || index > n) ? n : index;
    const LayerId id = node.props.id;
    p->children.insert(p->children.begin() + at, std::move(node));
    return id;
}

LayerNode LayerStack::take(LayerId id) {
    LayerNode* p = parentOf(id);
    if (!p)
        return {};
    auto it = std::ranges::find_if(p->children, [id](const LayerNode& c) { return c.props.id == id; });
    LayerNode out = std::move(*it);
    p->children.erase(it);
    return out;
}

bool LayerStack::move(LayerId id, LayerId parent, int index) {
    if (!find(id) || id == parent || (parent != kNoLayer && isAncestor(id, parent)))
        return false;
    const LayerNode* target = parent == kNoLayer ? &m_root : find(parent);
    if (!target || !target->isFolder())
        return false;
    insert(take(id), parent, index);
    return true;
}

std::vector<const LayerNode*> LayerStack::displayOrder(bool includeCollapsedChildren) const {
    std::vector<const LayerNode*> out;
    collectDisplay(m_root, includeCollapsedChildren, out);
    return out;
}

LayerId LayerStack::below(LayerId id) const {
    const auto order = displayOrder();
    for (std::size_t i = 0; i + 1 < order.size(); ++i)
        if (order[i]->props.id == id)
            return order[i + 1]->props.id;
    return kNoLayer;
}

LayerId LayerStack::above(LayerId id) const {
    const auto order = displayOrder();
    for (std::size_t i = 1; i < order.size(); ++i)
        if (order[i]->props.id == id)
            return order[i - 1]->props.id;
    return kNoLayer;
}

void LayerStack::forEach(const std::function<void(const LayerNode&)>& f) const {
    forEachIn(m_root, f);
}

int LayerStack::layerCount() const {
    int n = 0;
    forEach([&n](const LayerNode&) { ++n; });
    return n;
}

QString LayerStack::nextLayerName() const {
    QSet<QString> used;
    forEach([&used](const LayerNode& n) { used.insert(n.props.name); });
    for (int i = 1;; ++i) {
        const QString name = layerName(i);
        if (!used.contains(name))
            return name;
    }
}

QString LayerStack::layerName(int number) {
    return QStringLiteral("Layer%1").arg(number);
}

QString LayerStack::nextTextName() const {
    QSet<QString> used;
    forEach([&used](const LayerNode& n) { used.insert(n.props.name); });
    for (int i = 1;; ++i) {
        const QString name = QStringLiteral("Text%1").arg(i);
        if (!used.contains(name))
            return name;
    }
}

QString LayerStack::nextFolderName() const {
    QSet<QString> used;
    forEach([&used](const LayerNode& n) { used.insert(n.props.name); });
    for (int i = 1;; ++i) {
        const QString name = QStringLiteral("Folder%1").arg(i);
        if (!used.contains(name))
            return name;
    }
}

}
