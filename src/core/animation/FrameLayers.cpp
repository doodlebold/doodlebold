#include "core/animation/FrameLayers.h"

#include <algorithm>

namespace doodlebold {

namespace {

void collectIds(const LayerNode& n, std::vector<LayerId>& out) {
    out.push_back(n.props.id);
    for (const LayerNode& c : n.children)
        collectIds(c, out);
}

bool sameImage(const TiledImage& a, const TiledImage& b) {
    return a.size() == b.size() && a.tiles() == b.tiles();
}

bool sameLayer(const LayerNode& a, const LayerNode& b) {
    if (!(a.props == b.props) || !sameImage(a.pixels, b.pixels) || a.mask != b.mask || a.text != b.text ||
        a.children.size() != b.children.size())
        return false;
    return std::ranges::equal(a.children, b.children, sameLayer);
}

}

bool layerHasDrawing(const LayerNode& n) {
    if (n.isFolder())
        return std::ranges::any_of(n.children, [](const LayerNode& c) { return layerHasDrawing(c); });
    return !n.pixels.isEmpty();
}

bool sameLayers(const FrameNodes& a, const std::vector<const LayerNode*>& b) {
    return std::ranges::equal(a, b, [](const LayerNode& x, const LayerNode* y) { return sameLayer(x, *y); });
}

std::shared_ptr<const FrameLayers> FrameLayers::make(FrameNodes nodes) {
    if (nodes.empty())
        return nullptr;
    return std::make_shared<const FrameLayers>(Key{}, std::move(nodes));
}

FrameLayers::FrameLayers(Key, FrameNodes nodes) : m_nodes(std::make_shared<const FrameNodes>(std::move(nodes))) {
    for (const LayerNode& n : *m_nodes)
        collectIds(n, m_ids);
    std::ranges::sort(m_ids);
    m_hasDrawing = std::ranges::any_of(*m_nodes, [](const LayerNode& n) { return layerHasDrawing(n); });
}

FrameLease FrameLayers::read() const {
    return m_nodes;
}

bool FrameLayers::holds(LayerId id) const {
    return std::ranges::binary_search(m_ids, id);
}

}
