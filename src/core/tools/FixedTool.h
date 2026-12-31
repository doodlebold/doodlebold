#pragma once

#include "core/selection/MagicWand.h"
#include "core/transform/Resample.h"
#include "core/transform/Warp.h"

#include <QString>

#include <array>
#include <cstdint>
#include <optional>

namespace doodlebold {

// The fixed tools (the row above the tray): not tray slots, no brush settings.
enum class FixedTool : std::uint8_t {
    Marquee,
    Lasso,
    MagicWand,
    Move,
    Zoom,
    Rotate,
    Hand,
    Eyedropper,
    Text,
};

inline constexpr std::array<FixedTool, 9> kFixedTools = {FixedTool::Marquee, FixedTool::Lasso, FixedTool::MagicWand,
                                                         FixedTool::Text,    FixedTool::Move,  FixedTool::Zoom,
                                                         FixedTool::Rotate,  FixedTool::Hand,  FixedTool::Eyedropper};

QString fixedToolName(FixedTool t);
QString fixedToolKey(FixedTool t);
std::optional<FixedTool> fixedToolFromKey(const QString& key);
inline bool isSelectionTool(FixedTool t) {
    return t == FixedTool::Marquee || t == FixedTool::Lasso || t == FixedTool::MagicWand;
}

enum class TransformMode {
    Freeform,
    Resize,
    Deform,
    Rotate,
    Warp
};
QString transformModeName(TransformMode m);
QString transformModeKey(TransformMode m);
std::optional<TransformMode> transformModeFromKey(const QString& key);

struct MarqueeOptions {
    bool cutAndMove = true;  // dragging inside the selection moves the selected pixels
    bool moveOutlineOnly = false;  // a drag that moves the selection moves only its outline; the pixels stay
    TransformMode transformMode = TransformMode::Resize;
    int perspective = 0;  // 0 … 100 %
    // Smooth, not blocky, unless chosen: the quickest smooth method while a handle is dragged, a better one for the picture
    // between drags and the result. Saved settings keep what they hold.
    transform::Interpolation dragging = transform::Interpolation::Bilinear;
    transform::Interpolation preview = transform::Interpolation::Bicubic;
    transform::Interpolation final = transform::Interpolation::Bicubic;
    int warpCells = transform::Warp::kDefaultCells;  // Warp: cells along each side of its grid
    bool operator==(const MarqueeOptions&) const = default;
};

enum class LassoMode {
    Freeform,
    Polygonal,
    PolygonalFreeform
};
QString lassoModeKey(LassoMode m);
std::optional<LassoMode> lassoModeFromKey(const QString& key);

struct LassoOptions {
    LassoMode mode = LassoMode::Freeform;
    bool antialias = true;
    bool operator==(const LassoOptions&) const = default;
};

enum class WandSource {
    CurrentLayer,
    MergedImage
};

struct WandToolOptions {
    selection::WandMode mode = selection::WandMode::EnclosedTransparent;
    // Of 255: takes in the shades a brush leaves in one colour, where 0 left specks. Settings saved keep theirs.
    int colourThreshold = 16;
    int transparencyRange = 0;
    int gapTolerance = 0;
    WandSource source = WandSource::CurrentLayer;
    bool antialias = true;
    bool operator==(const WandToolOptions&) const = default;
};

struct TextToolOptions {
    QString font;             // family; empty = the first of the system's list
    double sizePx = 20.0;     // the default
    bool bold = false;
    bool italic = false;
    bool vertical = false;
    bool fitToPixelGrid = false;
    bool operator==(const TextToolOptions&) const = default;
};

struct FixedToolOptions {
    MarqueeOptions marquee;
    LassoOptions lasso;
    WandToolOptions wand;
    TextToolOptions text;
    bool operator==(const FixedToolOptions&) const = default;
    FixedToolOptions clamped() const;
};

}
