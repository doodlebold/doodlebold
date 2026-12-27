# LayerStyles.h, StylePlanes.cpp, StyleRender.cpp: the Layer Styles

The named values of the Layer Styles: what they are, what they do, and how they were chosen. The values themselves are in the
code.

> **Terms:** see the [index](README.md#terms). "Px" are pixels of the canvas at full size, unless an entry says otherwise. "The
> design" is the Layer Styles dialog as approved on 2026-12-23.

## How a style is drawn

1. **`LayerStyles`** (`src/core/layers/LayerStyles.h`) holds a layer's settings. Copies of a layer share them (`LayerStylesRef`).
2. **`shapeOf`** (`StylePlanes.cpp`) works out from the paint how much of each pixel the painted shape covers. That isn't how
   solid the paint is: half-transparent paint has a full shape.
3. **`makeTiles`** turns the shape into planes, one number a pixel for each style: how much of it lies there. `patternTile` makes
   the pattern, in colour.
4. **`prepare`** (`StyleRender.cpp`) does this for every tile a picture needs, before the picture is composited, and keeps the
   tiles in a `StyleCache`.
5. **`layPattern`** and **`lay`** put the colours on, each style in its own blend mode. Bottom to top: Drop Shadow, Outer Glow,
   the stroke outside the shape, the paint with its pattern, Inner Glow, Inner Shadow, the stroke inside the shape, Bevel &
   Emboss.

A pixel comes out the same whichever tiles are made with it and on any number of threads (`StyleRender.TilesAloneOrTogether`):
sums are whole numbers, and distances are taken from the pixel itself.

`tests/fixtures/style-pixels/checksums.txt` holds what small pictures of every style have to look like, to the bit, on every system
(`StylePixels.SameAsTheSavedOnes`). Write it again only for a change to a style's looks that was agreed to after seeing a picture;
`tests/unit/test_style_pixels.cpp` says how. A change that isn't meant to alter a style's looks must leave it as it is.

## Settings and ranges (`LayerStyles.h`)

A value outside its range is brought into it wherever styles are set (`LayerStyles::clamped`). The reader of a file drops the
style instead, so a layer holding such a value could never be saved. A range must never be narrowed: files that hold the values
cut off would lose those styles.

| Value | Unit | What it bounds | Why |
| --- | --- | --- | --- |
| `kMostPercent` | % | Opacity, Spread and Choke | The whole. |
| `kMostAngle` | degrees, either way | Where the light comes from, counterclockwise from the right | Half a turn each way names every direction. |
| `kMostAltitude` | degrees above the canvas | The bevel's light | Straight above. |
| `kMostDistance` | px | How far a shadow falls | The design's. With `kMostSize` it bounds how far round a tile paint is read, and so what a frame costs. |
| `kMostSize` | px | How far a soft edge or a bevel reaches | As above. |
| `kLeastStroke`, `kMostStroke` | px | The stroke's width | The design's. A stroke of nothing is one switched off. |
| `kLeastDepth`, `kMostDepth` | % | The bevel's steepness | The design's. 100 % is a slope of 45 degrees. |
| `kMostSoften` | px | The blur of the bevel's light and dark | The design's. |
| `kLeastPatternScale`, `kMostPatternScale` | % | The pattern's size | The design's. Never 0, as the scale is divided by. |
| `kMostPatternOffset` | px, either way | How far a layer's moves have carried its pattern | Past any canvas and its moves, and still exact as a `float`. |
| `kDefaultLight` | degrees | The Global Light of a new canvas, and each style's own angle at first | From the top left, where the light in a picture is mostly drawn from. |

The start values, in the members of `LayerStyles`, are the design's.

### `PatternPicture::kMaxSide`

**What it does.** In pixels: the longest side of a pattern kept in the canvas and its file. A larger picture is scaled down to it.

**How it was chosen.** It is what an import into Resources keeps (`BrushResourceLibrary::kMaxImportSide`), so a picture chosen
there is kept as it is. One takes at most 4 MiB. The reader takes no larger one, so it must not be lowered.

## The shape (`StylePlanes.cpp`)

### `kShapeReach`

**What it does.** In px: how far round a pixel the most and the least solid paint are looked for. They tell a painted edge from
thin paint.

**How it was chosen.** From anywhere in a rim this wide both its ends are seen, so no paper shows between soft paint and its
shadow. At 8 px, a rim of 12 px let 8 % of the paper through (`StyleRender.NoRimAtASoftEdge` holds rims of 1, 4 and 12 px). Every
style but a pattern alone reads this much further round each tile, so more would cost every one of them. Under a wider fade, as an
airbrush makes, the shadow begins at the fade's faint outer part, as a thin ring. That was looked at and kept.

### `kEdgeWidth`

**What it does.** In px: paint that fades from solid to nothing over this width or less is an edge, and what lies under the layer
shows through it as through an antialiased one. Slower fades are edges by degrees, and an even wash is none.

**How it was chosen.** A little more than `kShapeReach`, so that the change from one to the other begins past the rims that are
seen whole.

### `kFaintPaint`

**What it does.** A share of solid paint: paint above it has a full shape, fainter paint a share of one.

**Why this value.** Specks and an eraser's last traces, which can't be seen, get no stroke of their own, and a soft brush's stroke
lies near the paint that shows.

### `kThinPaint`

**What it does.** A share of the most solid paint within `kShapeReach`. Where even the thinnest paint near a pixel is this solid
or more, there is no edge.

**Why this value.** A wash that only varies keeps a whole shape, and its shadow doesn't show through its thinner places.

### `kHalf`

**What it does.** In a channel's 16-bit steps: the least coverage that counts as inside the shape, just over half. The edge that
the stroke, the spread and the bevel measure from runs where coverage crosses half.

## Soft edges and distances (`StylePlanes.cpp`)

### `kBoxes`

**What it does.** How many box blurs, one after another, soften a shadow, a glow or a bevel.

**How it was chosen.** Three soften an edge to what a bell curve of the same width makes of it, within 1 % of full
coverage at every pixel. Unlike a bell curve they end, so a style never reaches past its size. A box costs the same at any size, and
its sums are whole numbers.

### `kEdgeMargin`, `kDistanceMargin`

**What they do.** In pixels of the picture drawn: what is read past a distance. `kEdgeMargin` is the last pixel, partly covered,
or the neighbour a slope is taken from. `kDistanceMargin` is all that `distances` needs past the width it is asked about: the
pixel partly within the width, the nearest one past the edge, and that one's own neighbours, which say where between them the edge
runs.

**How they were chosen.** They are counted, not tuned. With less, a tile would read outside its paint
(`StyleRender.StylesReadWhatTheySay`).

### `kSteps` (`inSteps`)

**What it does.** Steps to a pixel that a distance is rounded to.

**How it was chosen.** Too fine to see, and a power of two, so that adding whole pixels to it as a `float` is exact. A distance is
then the same however far down a block it was carried.

### `kNone` (`distances`)

**What it does.** In pixels: stands for "no edge between this pixel and its neighbour".

**How it was chosen.** Any number over 1 would do, as an edge between two neighbours is never further than that.

## The bevel (`StylePlanes.cpp`)

### `kSmoothBevel`, `kChiselSoftBevel`

**What they do.** Shares of the width over which a bevel's height rises: how far that height is softened. Chisel Hard isn't
softened.

**Why these values.** Smooth rounds the whole slope, Chisel Soft only its ridges.

### `kLeastHeadroom`

**What it does.** A share of full light. A side lit straight on is made as light as the highlight gets, by dividing by what light
can add over a flat surface. This keeps that division finite when the light stands straight above and can add nothing.

**How it was chosen.** Small enough not to show: with the light 60 degrees up it dims the highlight by less than 1 %.

### `kDarkestSlope`

**What it does.** A share of full light, added to a flat surface's own light to make what a dark side is divided by.

**How it was chosen.** So that a slope of 45 degrees facing away from the light at its start height, 30 degrees up, is just fully
dark.

## Zoomed out

### `styles::kMostReducedLevel` (`StylePlanes.h`)

**What it does.** The smallest picture the canvas is drawn from while a style shows, as a level: 2^level times smaller. The
graphics card shrinks it further. The Navigator and the tabs' icons keep to it too.

**How it was chosen.** Styles of a few px are drawn too roughly in smaller pictures. The first version was compared with the full
picture shrunk, in levels, the mean and the largest in brackets:

| Styles | 1/2 | 1/4 | 1/8 | 1/16 |
| --- | --- | --- | --- | --- |
| Drop Shadow | 0.5 (10) | 1.1 (21) | 2.6 (37) | 4.6 (46) |
| All seven | 2.4 (143) | 5.9 (130) | 10.0 (128) | 13.0 (85) |

As built, with edges found between the pixels, half size differs by 0.47 at most on average for any one style, and 29 at a single
pixel (`StylesOnCanvas.HalfSizeLooksTheSame`).

### `kHalfSizeTooFineFrom` (`CanvasView::drawsMipmaps`)

**What it does.** A zoom, as a share of full size. From here out, a canvas with styles uses mipmaps even when Options ›
Performance is at Fast.

**How it was chosen.** Fast leaves mipmaps out because the picture drawn is never much finer than the screen. With styles it stays
at half size, so from here two or more of its pixels fall on one of the screen's, and thin lines would flicker as the view moves.

## Making and keeping the tiles

`kT` and `kOne` are a tile's side and full coverage (`Tile::kSize`, `kChannelOne`) under short names, and `kTurn` is a whole turn in
degrees.

### `kCellPixels` (`StyleRender.cpp`)

**What it does.** In pixels of the picture drawn: tiles this near each other are made in one job.

**How it was chosen.** What they read round them is read and softened once for all of them. A wider cell makes fewer, larger jobs,
and would leave a stroke's few tiles to one core.

### `StyleCache::kCanvasLimit` (`StyleRender.h`)

**What it does.** In bytes: the most style tiles kept for a canvas. Those drawn longest ago go first. A picture that needs more is
drawn all the same.

**How it was chosen.** All seven styles at their start values took 339 MiB for a painted canvas of 8000 × 6000, about 30 KB a tile
of 64 px on average. At that, it holds what a 1920 × 1080 screen shows about four times over. A tile where every one of them and a
pattern show takes 72 KB, and a screen full of those fits between once and twice. Painting gains nothing from more. Measured with a
500 px brush on 8000 × 6000 at 100 % and 4 cores, all seven styles took 7.1 ms a frame (median) with 32 and with 64 MiB, and 6.8 with
256. More helps only when the whole canvas is drawn again with no style changed: 61 ms with 512 MiB, 250 with 64.

### `kTilesAtOnce`, `kPartsLimit` (`Compositor.cpp`)

**What they do.** A picture made once, such as an export, is made in parts of `kTilesAtOnce` tiles. `kPartsLimit`, in bytes, is
what is kept from one part to the next.

**How they were chosen.** All of a part's style tiles are there at once, up to 88 KB each with the pattern, so a large export
would otherwise hold them for the whole canvas. A part is large enough to keep every core busy, and the limit is for its edge,
which the next part reads again.

### `kMix` (`StyleCache::KeyHash`)

**What it does.** Spreads the cache's keys, which are small numbers, over the whole range of a hash. It is the golden ratio's
bits, the usual choice.

### The three quick modes (`Quick`)

**What they do.** Normal, Multiply and Screen, the modes the styles start in, are laid by loops of their own: one colour, a
coverage a pixel, no division. The other modes go through `blend::blendSpan`. Both give the same picture
(`StyleRender.QuickModesMatchTheGeneral`).

**What they save.** A 500 px brush on 8000 × 6000 at 100 %, all seven styles, 4 cores: the first version, which sent every style
through the general blend, took 19.7 ms a frame (median), and most of it was blending. As built it takes 7.8.

## While a layer is dragged

Making the styles again at each step of a move or a transform would hold the drag back. What is dragged is made into one picture with its
styles, once, and each step carries that (`TransformSession::withStyles`, `bakeMovedStyles`). That took 7 to 29 ms with a shadow and 22 to
95 ms with six styles on paint 500 to 1500 px across, and 364 ms with six on a whole 3000 × 3000 canvas (RTX 4070 SUPER's machine, once
at the start).

- A move shows what it leaves.
- A resize, turn, Deform or Warp carries the styles with the picture, so a shadow turns with it and a stroke widens. They are drawn afresh
  when the drag pauses or ends.
- They go without until then where the processor draws a resize, turn, Deform or Warp (a layer in a folder with a mask on), where a mask
  stays while its layer moves or moves alone, where only a selected part moves and the processor draws it, and, among several layers moved together, where layers are clipped to a styled one.

### `kStyledCells` (`src/ui/FloatingLayerRenderer.cpp`)

**What it does.** 1 cell more on each side of a warp's grid, for what the styles draw round the box.

**Why.** The default grid's cell is a third of the box, more than styles reach at ordinary sizes, and each one more makes the shader's
array of points longer (169 points with one). What reaches farther is cut off there until the drag pauses.

## The dialog (`src/ui/LayerStylesDialog.cpp`, `src/ui/PatternList.cpp`)

Sizes are in px at UI size 100 % and grow with it. All are the design's.

| Value | What it is | Why |
| --- | --- | --- |
| `kWideControl` | A control's width, for a style with one card of settings | The sliders line up. |
| `kNarrowControl` | The same for Bevel & Emboss | Its two cards stand side by side in the same width. |
| `kSwatchWidth` | The colour button beside a blend mode | |
| `kPreviewWidth`, `kPreviewHeight`, `kPreviewSquare` | The Preview box, and the square in it that the styles are drawn on | Room round the square for a shadow and a glow at their start values. |
| `kPreviewGround` | The Preview box's ground, a colour | A middle grey, on which a light glow and a dark shadow both show. It is part of a picture, so it doesn't follow the theme. |
| `kPreviewInk` | The square's colour | Lighter than the ground, so that the darks inside it show, and not white, so that the lights do. |
| `kThumbnail` | A picture in the pattern list | As in the brush panel's lists. |
| `kHeight` | The closed pattern list | Its picture with `kSpace1` above and below. |

`kImportIndex`, `kNameRole` and `kKindRole` in `PatternList.cpp` are places in the list and its data, not tuned.
