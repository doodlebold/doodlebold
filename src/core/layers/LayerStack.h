#pragma once

#include "core/text/TextContent.h"

#include "core/layers/BlendMode.h"
#include "core/layers/LayerId.h"
#include "core/layers/LayerPaper.h"
#include "core/layers/LayerStyles.h"
#include "core/raster/TiledImage.h"
#include "core/selection/SelectionMask.h"

#include <QSize>
#include <QString>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

namespace doodlebold {

enum class LayerKind : std::uint8_t {
    Raster,
    Folder,
    Text
};

// Characters, as the eye sees them (text::characterCount): the longest name a layer takes when it is renamed (the Layers panel's
// editor) or duplicated ("<name> copy"), as asked on 2026-12-16. Names already longer, and names read from files, stay until they
// are renamed.
inline constexpr int kMaxLayerNameLength = 25;

struct LayerProps {
    LayerId id = kNoLayer;
    LayerKind kind = LayerKind::Raster;
    QString name;
    BlendMode mode = BlendMode::Normal;
    int opacity = 100;
    bool visible = true;
    bool clipping = false;
    bool preserveOpacity = false;
    bool locked = false;
    bool expanded = true;
    bool maskEnabled = true;       // the layer mask is applied (the toggle beside the mask thumbnail); no mask: unused
    bool maskLinked = true;        // the mask moves with the layer (the link button below the toggle); no mask: unused
    LayerPaper paper;
    LayerStylesRef styles;

    float opacityFraction() const { return static_cast<float>(std::clamp(opacity, 0, 100)) / 100.0f; }

    bool operator==(const LayerProps&) const = default;
};

// Value type: copying a node copies its tile pointers (copy-on-write), so a copy of the tree is a cheap undo snapshot. Children
// are ordered bottom → top.
struct LayerNode {
    LayerProps props;
    TiledImage pixels;
    std::vector<LayerNode> children;
    // The layer mask: a coverage per pixel (0 hides, kOne shows). It multiplies the layer's opacity.
    std::optional<SelectionMask> mask;
    std::optional<TextContent> text;

    const SelectionMask* activeMask() const { return mask && props.maskEnabled ? &*mask : nullptr; }

    bool isFolder() const { return props.kind == LayerKind::Folder; }
    bool isText() const { return props.kind == LayerKind::Text; }
};

// Multiplies an active mask into the layer's pixels and removes it (exact for modes that mix linearly, approximate for
// Fill-semantics ones). Used where an operation moves pixels and the mask cannot move along (Move, Transform). Pixels past the
// canvas take the mask's value there, which is 0 where the mask has never been.
void bakeMask(LayerNode& node);
// The bounds of what a layer, or the layers in a folder, paint past the canvas: empty when they paint on it alone.
QRect paintPastCanvas(const LayerNode& node, const QSize& canvas);
// A mask that comes into being (New Layer Mask without a selection, a pasted mask holding nothing past the canvas, a mask in a
// file from before masks kept that part) shows the paint its layer, `node`, has past the canvas, as such paint showed when a mask
// ended at the canvas, over the off-canvas part of all the layer's painted box (farther than TiledImage::kNearCanvas from the
// canvas, the tiles painted alone). Past the canvas a mask's values are what its moves carried there, and 0, hidden, where it has
// never been.
void showPaintPastCanvas(SelectionMask& mask, const LayerNode& node);
// Whether any of the layers, at any depth, or any of their masks holds a value past the canvas (any channel, not only alpha), text
// layers apart (cropToCanvas keeps them whole).
bool holdsPastCanvas(const std::vector<LayerNode>& nodes, const QSize& canvas);
// Clears everything past the canvas from the layers' pixels and masks, at any depth: Save and Save As of a .doodle keep only what
// lies on the canvas (decided 2026-12-18). Tiles wholly past it go, and those its edge cuts keep their part on it. A tile, or a mask,
// holding nothing past it is left as it is, the same one, so a canvas with nothing past it is written exactly as before. Text
// layers are kept whole, pixels and mask.
void cropToCanvas(std::vector<LayerNode>& nodes, const QSize& canvas);

// Layer tree of one document. The root is an implicit folder (id kNoLayer) that is never drawn as a layer. Pointers and
// references into the tree are invalidated by any structural change.
class LayerStack {
public:
    // Folders inside folders go this deep, in the program and in the .doodle and PSD files it opens.
    static constexpr int kMaxFolderLevels = 10;

    LayerStack() = default;
    explicit LayerStack(const QSize& size);

    QSize size() const { return m_size; }
    void setSize(const QSize& size) { m_size = size; }
    const LayerNode& root() const { return m_root; }
    LayerNode& root() { return m_root; }
    bool isEmpty() const { return m_root.children.empty(); }

    LayerNode* find(LayerId id);
    const LayerNode* find(LayerId id) const;
    LayerNode* parentOf(LayerId id);
    const LayerNode* parentOf(LayerId id) const;
    int indexOf(LayerId id) const;
    int depthOf(LayerId id) const;
    bool isAncestor(LayerId ancestor, LayerId id) const;
    // Whether `levels` more levels of folders fit inside `parent` (kNoLayer: the top level).
    bool hasRoomForFolders(LayerId parent, int levels = 1) const { return depthOf(parent) + 1 + levels <= kMaxFolderLevels; }
    // How many levels of folders `node` is: 0 for a layer, 1 for a folder of layers, and so on.
    static int folderLevels(const LayerNode& node);

    LayerId allocateId() { return LayerId(m_nextId++); }
    // The id the next allocateId() hands out. A file reader restores it together with the ids it reads, so layers made
    std::uint32_t nextIdValue() const { return m_nextId; }
    void setNextIdValue(std::uint32_t next) { m_nextId = next; }
    LayerNode makeRaster(const QString& name);
    LayerNode makeFolder(const QString& name);
    LayerNode makeText(const QString& name, TextContent content);  // pixels not drawn yet: see layer_ops::addTextLayer

    LayerId insert(LayerNode node, LayerId parent, int index);
    LayerNode take(LayerId id);
    // Moves `id` into folder `parent` at `index` (index in the parent after removal). False if the move is invalid (unknown
    // layer, parent is not a folder, or parent is inside `id`).
    bool move(LayerId id, LayerId parent, int index);

    std::vector<const LayerNode*> displayOrder(bool includeCollapsedChildren = true) const;
    LayerId below(LayerId id) const;
    LayerId above(LayerId id) const;
    void forEach(const std::function<void(const LayerNode&)>& f) const;
    int layerCount() const;
    QString nextLayerName() const;
    static QString layerName(int number);  // the default name of the layer numbered so: "Layer1", "Layer2" …
    QString nextFolderName() const;
    QString nextTextName() const;

private:
    QSize m_size;
    LayerNode m_root;
    std::uint32_t m_nextId = 1;
};

}
