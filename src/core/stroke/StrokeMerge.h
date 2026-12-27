#pragma once

#include "core/brush/BrushSettings.h"
#include "core/raster/TiledImage.h"
#include "core/selection/SelectionMask.h"
#include "core/stroke/PaperGrain.h"
#include "core/stroke/StrokeBuffer.h"
#include "core/stroke/StrokePasses.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

// docs/brush-engine/stroke-merge.md says what the named values here are for and how they were chosen.
namespace doodlebold {

// How paint meets what's already on a pixel: laid over it, taking it away, recolouring it with its alpha left alone, or not at
// all (an eraser can't take anything away while alpha is preserved).
enum class LayMode {
    Over,
    Erase,
    KeepAlpha,
    Untouched
};

// std::lround's integer, halves away from 0, without the library call: a float's whole part and what's left over are exact, as is
// comparing that with a half. The same as std::lround for every float of magnitude up to 2^17, which the merge's channels never pass
// (a unit test goes through them all).
inline long roundToNearest(float value) {
    const float size = std::abs(value);
    const long whole = static_cast<long>(size);
    const long rounded = size - static_cast<float>(whole) >= 0.5f ? whole + 1 : whole;
    return value < 0.0f ? -rounded : rounded;
}

// What a stroke's density turns into: a straight colour, 0 to 1 in the tiles' encoding, and the most coverage it can reach.
struct StrokePaint {
    std::array<float, 3> color{0.0f, 0.0f, 0.0f};
    float opacity = 1.0f;
    LayMode mode = LayMode::Over;
    float fullAt = 1.0f;  // the point on 1 - exp(-density) that counts as full coverage: lower keeps soft edges soft
    // The Clone Stamp: in place of the colour, each pixel lays the pixel of this picture that is `sourceOffset` back from it.
    std::shared_ptr<const TiledImage> source{};
    QPoint sourceOffset{};
    // A texture: each pixel shows this share of the stroke, beside a selection's.
    std::shared_ptr<const PaperGrain> grain{};
    // How soft the tip's edge is, for the paper to break it into its tops: 1 the softest Shape, 0 a hard edge or a form.
    float softEdge = 0.0f;
    // On a firmer soft Shape, how far below the soft bar its hard part fades out, times the bar.
    float softHardDepth = 1.0f;
    // A hard Shape's edge, without a form, which the paper breaks into its tops too.
    bool hardEdge = false;
    // A mixing tool's painted tile is a coat the paper thins as a stamp tool's: the Brush. Blur's goes the paper's share of
    // the way, as before.
    bool thinsCoat = false;
    // A mixing tool whose stroke is a whole coat through the paper (the grain's wholeCoat): its painted tile goes the grain's
    // share of its way times this, from `wholeCoatClear` where nothing was under it to `wholeCoatOver` where the layer was whole, by
    // the alpha before. 0 for the others.
    float wholeCoatClear = 0.0f;
    float wholeCoatOver = 0.0f;
    float wholeCoatDensity = 0.0f;  // the whole coat's density against the paper's share (wholeCoatThroughPaper), kept with the grain
    // The Brush (thinsCoat), where its alpha can't say how much it coated: a whole coat through the paper, and on its edge a
    // bar the paper's tops alone take.
    float uncoatedDensity = 0.0f;
    float uncoatedTop = 1.0f;
    float edgeBarDepth = 0.0f;
    float edgeBarWidth = 1.0f;
    // Scratch Prs.: above 0, how deep a light coat's bar into the paper reaches at the lightest touch, kScratchDepth times Scratch Prs.
    // to kScratchPower.
    float scratchDepth = 0.0f;
    // It picks up what's under it as the merge shows it, through the paper (DabPainter::shownAt).
    bool picksUpThroughPaper = false;
    // Trial: the paper is cut into each dab's coverage as it's laid, before its opacity, so the merge adds none.
    bool paperPerDab = false;
    // A formed stamp tool's coat through the paper builds past kPaperFullDensity at most once a pass, its passes counted
    // (DensityTile::passes); without, by the density alone, which a single pass of a round tip keeps under it.
    bool countsPasses = false;
    // The least share of the coat the paper lets through: blotLeastShare with a blot map on too, 0 without one.
    float leastShare = 0.0f;
    // A mixing tool's stroke goes on filling the paper each time it goes over a pixel again, as separate strokes do (wayAfterPasses): its
    // passes are counted (StrokePasses).
    bool countsMixingPasses = false;
};

// How much of a pixel the paint hides. Density here is an average across the pixel, and only `shape` of the pixel holds any
// of it: opacity · shape · min(1, (1 - exp(-density / shape)) / fullAt).
float coverageOf(float density, float shape, float opacity, float fullAt = 1.0f);
// The least density over shape from which coverageOf's min(1, …) is 1, so that coverage is opacity · shape and expm1 needn't be
// worked out: infinite where it never is. In floats, as the merge works it out, and in doubles, as a mixing stroke does.
float fullCoverageFrom(float fullAt);
double fullCoverageFromInDoubles(float fullAt);

// Lays one tile's density on `tile`. A selection tile, if given, scales the coverage pixel by pixel.
void mergeDensityTile(const DensityTile& density, const StrokePaint& paint, Tile& tile, const SelectionTile* selection = nullptr,
                      TileCoord coord = {});

// A tile being worked out afresh from how it was before the stroke.
struct TileMergeJob {
    TileCoord coord;
    const DensityTile* density = nullptr;
    const SelectionTile* selected = nullptr;
    TilePtr before;
    TilePtr fresh;
    // A mixing stroke's tile, painted already: it's shown as it is, within the selection. Without one the tile itself is shown, not
    // a copy: the stroke copies a tile that's shared before it paints on it again.
    TilePtr painted;
    // The tile as it was last merged, if it was and the stroke keeps it: a plain grid's, whose cells changed since are all that is worked
    // out again, or a mixing stroke's through a texture, of which only `changed` is laid back again.
    TilePtr previous{};
    // With `previous`, a mixing stroke's canvas pixels that may have changed since then.
    QRect changed{};
    // Fills in a mixing stroke's outline at each pixel of the tile, for the paper to break its edge (StrokePaint::edgeBarDepth), on the
    // worker that merges the tile; false where the stroke keeps none there. Without one the outline counts as whole.
    std::function<bool(float*)> outlineOf{};
    // Fills in how often the stroke has gone over the tile's pixels, rows `top` to `bottom` of it (StrokePaint::countsMixingPasses).
    std::function<void(int top, int bottom, TilePasses&)> passesOf{};
};

// The most paint density one pass of a coat holds against the paper, as -ln(1 - coverage): a full coat keeps the paper's darkest pits
// open, as the reference's does. Fitted to its textured Pencil (ramp-full, ramp-pressure, ramp-density40 on Doodlebold's own
// plain coverage): 7.5 to 9 alike; the Pencil's own full pass is about 7.3 and never reaches it. Past it a pixel gone over again builds
// on with the density summed (TileShares::builtThrough), as the reference's scribble does.
inline constexpr float kPaperFullDensity = 8.0f;
// Paint over the paper on the whole coat (StampTip::coatBuildsThroughPaper): the density a pixel takes stamps up to. Past
// kPaperFullDensity the coat keeps building with the density summed, so one stroke goes on filling the paper as separate strokes do, and a
// share s of the paper is full in 16 bits once this times s reaches ln(2 · 65535) = 11.8: shares from 0.092 up. With a blot map on too
// each pixel has a stop of its own in its place (isFullThroughPaper).
inline constexpr float kPaperSolidDensity = 128.0f;
// With a blot map on too, the least share of a coat a texture lets through times the brush's size, px: its black spots take paint with every
// pass, the more the smaller the brush, as the reference's do. Fitted to its density a pass there on slightly tilted lines at 14.4, 30.5
// and 120 px: 0.122, 0.061 and 0.019, here 0.127, 0.063 and 0.016 (0.24 to 0.36 tried; 0.26 to 0.30 are about alike). Not fitted, within
// 18 % at 5, 8 and 60 px. With the texture alone they stay bare, as the reference's.
inline constexpr float kBlotFloorPx = 0.28f;
// px: smaller brushes take this size's least share. Under it the reference isn't measured, and the share would wash the texture out.
inline constexpr float kBlotFloorLeastSize = 5.0f;
// Water Color's in place of kBlotFloorPx: its whole coat through the paper is 6 deep where the Pencil's is kPaperFullDensity, 8, and its top
// 0.8, so it takes 1 / (0.75 · 0.8) as much to lay the same density a pass.
inline constexpr float kWaterBlotFloorPx = 0.467f;
// The Marker's, which the reference's spots take less steeply by size: over the size's square root. Fitted to their density a pass at 14.4,
// 30.5 and 120 px.
inline constexpr float kMarkerBlotFloor = 0.037f;
// StrokePaint::leastShare with both pictures, for a tool's brush set to this size, px.
inline float blotLeastShare(ToolType tool, double sizePx) {
    const float size = std::max(static_cast<float>(sizePx), kBlotFloorLeastSize);
    if (tool == ToolType::Marker)
        return kMarkerBlotFloor / std::sqrt(size);
    return (tool == ToolType::WaterColor ? kWaterBlotFloorPx : kBlotFloorPx) / size;
}
// How much of its own share a dark grain keeps on top of the least one, so the darkest grains still differ. Grains whose share is over
// 1 / (1 - this) = 4 times the least take their own alone. Fitted with kBlotFloorPx on greys 1 to 15 of 255; 0.5 to 0.9 tried.
inline constexpr float kBlotShareKept = 0.75f;
// The share of a coat the paper lets through at a pixel, `share` the texture's own there and `least` StrokePaint::leastShare (at 0, the
// texture's own to the bit). The merge thins the coat by it and a pixel stops taking stamps by it (isFullThroughPaper), so the two can't
// disagree.
inline float shareThroughPaper(float share, float least) {
    return std::max(share, least + kBlotShareKept * share);
}
// How many full coats of kPaperFullDensity must have come through the paper at a pixel before more paint shows nothing more there. A
// coat's 8 times this is 12, just past ln(2 · 65535) = 11.8, from where 1 - exp(-density) is 1 in 16 bits; 1.48 is the least that holds.
inline constexpr float kPaperFullCoats = 1.5f;
// With a blot map and a texture, whether a pixel is full: its density summed and its passes, the two the merge builds a coat by
// (TileShares::builtThrough), have both brought kPaperFullCoats through its share of the paper. A dark grain goes on taking stamps long
// after the light ones beside it are full, so one stroke fills the paper as separate strokes do.
inline bool isFullThroughPaper(float density, float passes, float share) {
    return density * share >= kPaperFullCoats * kPaperFullDensity && passes * share >= kPaperFullCoats;
}
// Erasing through the paper, a coat counts as full from this density.
inline constexpr float kPaperFullDensityErasing = 6.0f;
// Erasing through a full coat, the paper bites by this share of the density the stamps laid there, summed.
inline constexpr float kErasingDensityShare = 0.9f;

// How far a mixing tool's painted pixel goes from the one before it through the paper, the paper's share there given, its alpha a0
// before and a1 painted, and the stroke's outline there, and how often it has gone over the pixel. The merge lays a painted tile back by it,
// and the Brush picks up what's under it through it, as it's shown.
float mixingWayThroughPaper(const StrokePaint& paint, float share, float a0, float a1, float outline, PixelPasses passes = {});
// mixingWayThroughPaper for `count` pixels of the tile at `coord` from its pixel `index` on, along a row, with no outline (1): their alphas
// before (`a0`) and painted (`a1`) in, their ways in `ways`. Eight at a time, as the merge lays a tile back, the same floats. `passes`: the
// tile's, or null where they aren't counted.
void mixingWaysThroughPaper(const StrokePaint& paint, TileCoord coord, int index, const float* a0, const float* a1, int count, float* ways,
                            const TilePasses* passes = nullptr);
// A whole coat of `density` through the paper's share: 1 - exp(-density · share), as the merge works it out.
float wholeCoatThroughPaper(float share, float density);

// What a plain grid's tile would reduce to (Compositor::reduceTile) once merged over `before`, without merging it: each pixel's
// coverage as the merge reads it, laid over the pixel as before in floats, and averaged over blocks of 2^level pixels a side, of the
// pixels on a canvas `canvas` in size.
void reduceGridTile(const DensityTile& density, const StrokePaint& paint, const Tile* before, const SelectionTile* selection,
                    TileCoord coord, const QSize& canvas, int level, float* out);

// For tests: what the merge lays on a pixel, Over and Erase, by its four channels at once where the processor has SSE2, or channel by
// channel, to prove the two give the same pixels.
// How far a mixing tool's coat goes through a paper that lets `share` of a coat through, as a share of the coat, its alpha a0 before and
// a1 painted.
float mixingCoatShareForTesting(float a0, float a1, float share);
void overPixelForTesting(Channel* pixel, const std::array<float, 3>& premultiplied, float paintAlpha, float coverage, bool byChannel);
void erasePixelForTesting(Channel* pixel, float coverage, bool byChannel);

// For tests: a tile is worked out again whole from how it was before the stroke, not only what changed of it since it was last merged (a
// plain grid's cells, a mixing stroke's pixels through a texture), to prove the two give the same pixels.
void setMergeRebuildsWhole(bool on);
// For tests: how many tiles were merged since the program started, worked out whole and by what changed alone, to check that each side of
// such a comparison took its own way.
struct MergedTiles {
    std::int64_t whole = 0, changed = 0;
};
MergedTiles mergedTilesForTesting();

// Fills in each job's fresh tile, on the shared workers if there are enough of them. A tile has one worker, so they don't meet.
void mergeTiles(std::vector<TileMergeJob>& jobs, const StrokePaint& paint);

// Lays the stroke over `target` with premultiplied over. Only tiles the stroke touched change.
void mergeStroke(const StrokeBuffer& buffer, const StrokePaint& paint, TiledImage& target);

// The picture while the stroke runs. It's the same conversion as the merge, so lifting the pen changes no pixel.
TiledImage liveFrame(const TiledImage& before, const StrokeBuffer& buffer, const StrokePaint& paint);

}
