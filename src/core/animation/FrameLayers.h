#pragma once

#include "core/layers/LayerStack.h"

#include <memory>
#include <vector>

namespace doodlebold {

using FrameNodes = std::vector<LayerNode>;
// A frame's layers held in memory: whoever holds one keeps them there while using them (a composite, an export worker, the file
// writer), so they never vanish under it.
using FrameLease = std::shared_ptr<const FrameNodes>;

// The layers of a frame away from the playhead, bottom → top: one value that never changes, shared by every copy of the
// document's state (Document::apply's, the undo steps', export's and saving's). Undo steps hold whole states, so a frame's tiles
// can only leave memory if every copy lets go of them at once: they all hold this one handle. An edit to such a frame makes a
// new handle and leaves this one as it was.
class FrameLayers {
public:
    // A handle holding `nodes`; none for no layers (a frame without layers has a null handle).
    static std::shared_ptr<const FrameLayers> make(FrameNodes nodes);

    FrameLayers(const FrameLayers&) = delete;
    FrameLayers& operator=(const FrameLayers&) = delete;

    // The layers, held in memory while the lease lives.
    FrameLease read() const;

    // What is known of the layers without reading them.
    bool holds(LayerId id) const;      // a layer or folder of them, at any depth
    int nodeCount() const { return static_cast<int>(m_ids.size()); }  // their layers and folders, at any depth
    bool hasDrawing() const { return m_hasDrawing; }

private:
    struct Key {};  // only make() makes one

public:
    FrameLayers(Key, FrameNodes nodes);

private:
    FrameLease m_nodes;
    std::vector<LayerId> m_ids;  // sorted
    bool m_hasDrawing = false;
};

using FrameHandle = std::shared_ptr<const FrameLayers>;

// Whether a layer, or anything inside a folder, has pixels.
bool layerHasDrawing(const LayerNode& n);
// Whether two lists of layers are the same: the same settings, masks and text, and the same tiles by address (tiles are
// shared until painted, so a layer loaded from a handle and not painted since still has the handle's own).
bool sameLayers(const FrameNodes& a, const std::vector<const LayerNode*>& b);

}
