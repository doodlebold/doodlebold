#pragma once

#include "core/selection/PixelGrid.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

// The areas a drawing's lines part, for the Magic Wand and the Bucket: worked out from the lines and Close Gaps alone. Whole numbers
// only, and every tie broken by a fixed rule, so the areas are the same on every machine, in every build and on any number of threads.
// The named values are explained in docs/brush-engine/wand-areas.md.
namespace doodlebold::wand_areas {

// 0 … 255 for each pixel of the canvas: how solid it is, or how far its colour is from the clicked one's. Over a limit it is a line.
using LineMap = PixelGrid<std::uint8_t>;

inline constexpr int kMostGap = 100;  // px, Close Gaps: a break in the lines up to this wide counts as closed
inline constexpr int kSpeckReach = 4;  // px from its middle to the line, at most: a speck, or a slit as narrow

// Two areas that touch.
struct Opening {
    int a = 0;
    int b = 0;  // over `a`
    int width2 = 0;  // squared distance from the opening's middle to the line: how wide it is
};

struct WandAreas {
    static constexpr std::int32_t kNone = -1;  // on a line

    int gap = 0;
    int clear2 = 1;  // a pixel at least this far (squared) from every line is clear of any gap
    PixelGrid<std::int32_t> area;  // which area each pixel is in
    PixelGrid<std::uint16_t> distance2;  // squared distance to the nearest line, px, up to a cap; 0 on a line
    std::vector<int> widest2;            // by area: its largest distance2
    std::vector<std::uint8_t> room;      // by area: it holds a place wider than the gap
    std::vector<Opening> openings;       // the widest first

    int count() const { return int(widest2.size()); }
    int width() const { return area.width(); }
    int height() const { return area.height(); }
};

// The squared distance from each pixel to the nearest one over `limit`, px, exact up to cap² and cap² past it. `cap` is at most
// kMostGap + 1.
PixelGrid<std::uint16_t> distanceToLines(const LineMap& lines, int cap, int limit);

// The areas between the lines, which are the pixels over `limit`. Null once `stop` is set, from another thread.
std::unique_ptr<WandAreas> partAreas(const LineMap& lines, int gap, int limit, const std::atomic<bool>& stop);

// The areas with no gap to close, as `out` has room for, row by row: 0 on the lines, 1 where a pixel off them is joined to `pixel`, 2
// where it isn't. What partAreas says with a gap of 0, in a third of the time.
void joinedTo(const LineMap& lines, int limit, std::size_t pixel, std::uint8_t* out);

// Which areas are the one at `area`, by area: itself, and every speck (kSpeckReach) that opens into it and nowhere else, as nothing lies
// past such a pocket for a gap to close off. A speck asked for is the area it opens into.
std::vector<std::uint8_t> withItsPockets(const WandAreas& areas, std::int32_t area);

}
