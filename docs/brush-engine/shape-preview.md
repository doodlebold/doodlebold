# ShapePreview.cpp: a Quick Shape while it changes

The named values in `src/core/paint/ShapePreview.cpp`: what they are, what they do, and how they were chosen. The values themselves
are in the code.

> **Terms:** see the [index](README.md#terms). "Px" are pixels of the canvas at full size.

A big Quick Shape takes the brush up to a second to paint. While it changes, the canvas shows the stroke's own look instead, moved
with its points. When the shape rests, the brush paints it, and nothing of this is left in the picture, the undo step or the file.

## How it works

1. **`StrokeRibbon::lifted`** compares the layer with the stroke and without it, along the path it was painted on. What the brush laid
   at each place (`laidOn`) is kept as a straight ribbon: along it is along the path, and across it is across the stroke.
2. **`StrokeRibbon::laidAlong`** bends the ribbon along the moved points and makes the layer's tiles from it. The layer then goes
   through the compositor as ever, so masks, clipping, blend modes, layer styles and the layers above all show.
3. **`Edges`** works out how wide the stroke is at each place of the new path, from its points' pressure, so its edge is as crisp as
   the brush's own.

`StrokeController::showAlong` puts those tiles on the layer and `takeShownOff` takes them off again. No timelapse frame is recorded
in between.

**The Pixel Pen has no ribbon.** Every pixel of its line counts, so `showAlong` paints the path with the pen itself (`showPainted`), and
what shows is what stays. On a 3000 px canvas a frame took 0.5 to 4 ms for shapes of 300 px, and 3 to 33 ms for ones of 2800 px, at 1 to
500 px and painted in the background as the canvas does.

### What the brush laid

On a clear or see-through layer, the change in opacity says it. Over solid paint it can't, so `laidOn` goes by the tool:

- **Pencil:** how far the colour went toward the brush's.
- **Brush and Marker**, which pick up what they go over: the density the pressure gives, and never less than the colour's change needs.
- **Water Color**, which melts what it goes over into its own paint: all that is there is its.
- **Eraser**, and painting with the transparent colour: how much opacity is gone.

### Paper and blot maps

Their pictures are fixed to the canvas, so they can't move with the stroke. `StrokeRibbon::Paper` reads off the painted stroke how much
the picture let through, by how dark it was there, how far out from the path, and how hard the pen pressed. The ribbon is kept as if
nothing had been held back, and the picture is laid over it afresh where the stroke now is.

### What differs from the brush

The shape at rest is always the brush's. These change a little as it rests:

- **The mixing tools over paint** show the colours they picked up where the stroke was, not where it is.
- **Scattered brush shapes** throw their stamps anew at each painting.
- **Where a stroke crosses its own start,** the overlap keeps the look it had.

## Edges

### `kEdgeRoom`

**What it is.** 2 px past a round tip's own radius that its smoothed edge reaches. It bounds the ribbon's width.

### `kEdgeSteps`, `kEdgeLeastStep`

**What they do.** The edges are worked out at 16 places in the brush's radius along the path, and never closer than 1 px apart; between
them they go straight. So the work goes with the path's length in brush widths, not in pixels.

### `kInsideEdge`

**What it is.** 1 px inside its edge a round tip's paint is whole. The ribbon holds this paint from there out, and the edge itself is drawn
afresh, so a stroke lifted from a rounded edge doesn't get a second one.

### `kEdgeInset`

**What it is.** The middle of a round tip's smoothed edge lies 0.16 px inside its radius.

**How it was chosen.** Measured as the summed coverage across straight strokes of 6 to 200 px at three pressures. The Pencil, Brush and Eraser
came out about 0.32 px narrower than twice the radius at every size; the Marker 0.5 px. Without it a 10 px Pencil line was 15.5 levels off
the brush, with it 8.9, and a 100 px one went from 1.8 to 0.9.

### `kSoftEdges`

**What it is.** For each edge Shape, the softest first, where a round tip's paint starts to thin and where it ends, in its radii.

**How it was chosen.** Measured across straight strokes of the Pencil, Brush, Marker, Water Color and Eraser at 40 and 200 px, at full
pressure. The softest paints out to 1.3 times its radius with every one of them. 3t² − 2t³ between the two ends is within 0.06 of the
softest. The firmer Shapes fade over a few pixels, and there the Marker stays whole further out than the rest.

**What was tried.** Without it the stroke was cut off at its radius, which left a faint rim: the mean difference from the brush went from
3.5 to 1.5 levels with a soft 100 px Pencil, and from 22 to 8.5 with a soft Brush over paint.

### `kSameWay`, `kCornerSeenTo`

**What they do.** Round a corner sharper than 60 degrees (`kSameWay` is its cosine), each side of the shape keeps to its own tips, and the
ribbon by the corner holds no more than its own tip lays there. The other side is looked for up to 4 tip radii along the path.

**Why.** By a corner, the ribbon would pick up the other side's paint, which lies across it another way once the corner's angle
changes. A soft triangle made half as wide again went from 6.8 to 3.3 levels off the brush. With the other side looked for within 1 radius,
stray marks were left by its corners.

## The path

### `kFlatness`

**What it is.** The bent path is made of straight pieces that lie at most 0.05 px from it. A brush wide for its curve magnifies the angle
between two pieces at its edge, which shows as a ragged edge when they are longer.

### `kSteadiedOver`

**What it does.** A drawn stroke's direction, to read straight across it, is taken over a quarter of the brush's radius either way, so a
trembling hand doesn't fan the look out. Chosen by eye; the new path keeps its own directions, so corners stay corners.

## The ribbon's size

### `kTexelsInRadius`, `kMostTexels`

**What they do.** Zoomed out, one of the ribbon's texels covers more than a pixel, as long as 8 are left in the brush's radius. A ribbon that
would have more than 16 million texels (64 MB) is made coarser too.

**What it gives.** With a 500 px brush on 3000 × 3000 px, a frame takes about 5 ms at a quarter of full size, and 15 to 19 ms at full size, or 20 to 23 ms on
the softest edge Shape.

## Telling the paint apart

### `kTellable`

**What it is.** 0.02: where a selection lets less of the stroke through, or the layer has less room for it, what the brush laid isn't worked
out from the change. Dividing by so little would blow rounding up into paint.

### `kColoursApart`

**What it is.** 0.01, the square of a tenth of a channel's range: closer to the paint under it than this, the brush's colour can't say how much
of it was laid, and the pressure's density is used.

### `kDarks`, `kOuts`, `kPressures`

**What they are.** The table that `StrokeRibbon::Paper` reads off the stroke has 32 steps of the picture's darkness, 8 from the path out to the
stroke's edge, and 8 of pressure. Steps that no pixel fell in take the nearest one's.

**What was tried.** Without the steps outward, a firm Pencil on Rough paper was 12.9 levels off the brush, and with them 6.7. A blot map
moved along with its stroke, not read this way, was 105 off, and is now 14.

### `kPaperTellable`

**What it is.** A quarter: where the paper or blot map lets less through, what shows is too little to tell the paint by, and the ribbon takes it
as whole there.
