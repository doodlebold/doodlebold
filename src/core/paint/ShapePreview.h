#pragma once

#include "core/brush/BrushSettings.h"
#include "core/input/InputSample.h"
#include "core/raster/TiledImage.h"
#include "core/stroke/StrokeMerge.h"

#include <QColor>

#include <cstdint>
#include <memory>
#include <vector>

namespace doodlebold {

class SelectionMask;

// What a stroke's paint needs to know of the layer it goes on.
struct StrokePlace {
    const TiledImage* layer = nullptr;  // without the stroke
    LayMode mode = LayMode::Over;
    const SelectionMask* selection = nullptr;
};

// A stroke's own look, taken off the layer where the brush painted it and laid out straight, to be laid along other paths: what a
// Quick Shape shows while it changes, until the brush paints it at rest. docs/brush-engine/shape-preview.md explains its values.
class StrokeRibbon {
public:
    // The stroke `painted` holds, painted along `path`. Where the layer can't say what the stroke laid, as outside the selection, it's
    // the brush's colour at the density the pressure gives. `texel` is how many pixels each of its own covers (texelFor).
    static StrokeRibbon lifted(const BrushSettings& settings, const QColor& colour, const std::vector<InputSample>& path,
                               const TiledImage& painted, const StrokePlace& place, int texel);

    // The tiles that change, with the stroke bent along `path` in place of the brush painting it. `path` has the samples of the path
    // it was lifted from, moved: each point's pressure gives its width, and the look goes by how far along it is.
    TileMap laidAlong(const std::vector<InputSample>& path, const StrokePlace& place, int texel) const;

    // How coarse a ribbon may be for a view 2^level zoomed out: no finer than it shows, while a stroke that thin keeps its shape.
    static int texelFor(const BrushSettings& settings, int level);

private:
    struct Texel {
        std::uint8_t c[4];  // premultiplied RGBA
    };
    explicit StrokeRibbon(const BrushSettings& settings) : m_settings(settings.clamped()) {}
    class Paper;
    bool sample(double along, float across, float out[4]) const;

    BrushSettings m_settings;
    int m_texel = 1;
    int m_width = 0, m_height = 0;  // texels
    double m_length = 0.0;  // px, of the path it was lifted from
    std::shared_ptr<Paper> m_paper;  // with a texture or a blot map: the texels are then as if the paper kept nothing back
    std::vector<Texel> m_texels;  // 8 bits are enough for what shows only until the brush paints
};

}
