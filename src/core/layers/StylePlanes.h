#pragma once

#include "core/layers/LayerStyles.h"
#include "core/raster/Channel.h"
#include "core/raster/TiledImage.h"

#include <QMargins>
#include <QRect>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

// The shapes of a layer's styles, worked out from how solid its paint is: each a coverage a pixel, in tiles, which StyleRender keeps
// and lays in the styles' colours. The styles at a pixel read the paint out to their reach, whole numbers are summed, and every
// distance is taken from the pixel itself, so a pixel comes out the same whichever block it is made in, on any number of threads.
namespace doodlebold::styles {

// The smallest picture the canvas is shown from while a layer's styles show, as a level: half size (2^1). Smaller ones would draw a
// style of a few px too roughly to tell what it will look like.
inline constexpr int kMostReducedLevel = 1;

// Values over a rectangle of pixels.
template <typename T> struct Grid {
    QRect rect;
    std::vector<T> v;

    Grid() = default;
    explicit Grid(const QRect& r, T value = {})
        : rect(r), v(static_cast<std::size_t>(r.width()) * static_cast<std::size_t>(r.height()), value) {}
    T* row(int y) { return v.data() + static_cast<std::ptrdiff_t>(y - rect.top()) * rect.width(); }
    const T* row(int y) const { return v.data() + static_cast<std::ptrdiff_t>(y - rect.top()) * rect.width(); }
    const T* at(int x, int y) const {
        Q_ASSERT(rect.contains(x, y));
        return row(y) + (x - rect.left());
    }
};
using Coverage = Grid<std::uint16_t>;  // 0 to kChannelOne

enum Plane {
    // Laid before the paint, this order bottom to top. Each is hidden where the paint covers it.
    DropShadowPlane,
    OuterGlowPlane,
    StrokeUnderPlane,  // the stroke's part outside the shape
    // How much of the paint gives way to the stroke over it, so none of its colour shows at the stroke's outer edge.
    PaintHiddenPlane,
    // Laid on the paint, within its own solidity.
    InnerGlowPlane,
    InnerShadowPlane,
    // Laid after the paint.
    StrokeOverPlane,  // the stroke's part inside the shape
    BevelLightPlane,
    BevelDarkPlane,
    kPlanes
};

// One tile's planes, each style's opacity in them; a plane that is 0 all over is left out.
struct StyleTile {
    std::array<std::vector<std::uint16_t>, kPlanes> planes;
    std::int64_t bytes() const;
};
using StyleTilePtr = std::shared_ptr<const StyleTile>;

// What a pixel's styles read of the paint, pixels each way, in a picture 2^level times smaller.
QMargins readsAt(const LayerStyles& styles, int level);

// The styles of the tiles `coords`, which lie near each other, from `paint`: how solid the paint is, the mask included, over their
// rectangle and what they read round it. `paintCovers`: the layer is in Normal mode, so its paint hides what is under it by how solid
// it is. Null for a tile none shows in but the pattern, which patternTile makes. Not for a pattern alone: that reads nothing round its
// tiles, and the paint's edge can't be found without.
std::vector<StyleTilePtr> makeTiles(const LayerStyles& styles, int level, const Coverage& paint, bool paintCovers,
                                    const std::vector<TileCoord>& coords);

// The pattern over a tile, premultiplied RGBA of 8 bits a channel, before its opacity.
std::vector<std::uint8_t> patternTile(const LayerStyles::Pattern& pattern, int level, TileCoord at);

}
