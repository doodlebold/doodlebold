# StrokeMerge.cpp and StrokeMerge.h: laying a stroke on the layer

The named values in `src/core/stroke/StrokeMerge.cpp` and `src/core/stroke/StrokeMerge.h`: what they are, what they do, and how
they were chosen. The values themselves are in the code.

> **Terms:** "the reference" is the painting program Doodlebold's brushes are fitted to; "levels" are 8-bit levels of 255
> unless an entry says otherwise. See the [index](README.md#terms).

## Edges through the paper

### `kSoftEdgeBar`, `kSoftEdgeBarPower`, `kSoftEdgeRise`

**What they do.** A soft Shape's edge breaks into the paper's tops, as the reference's does. Where its outline covers a share S
of a pixel, the paper takes paint only where its own share there is above a bar, kSoftEdgeBar times (1 - S) to the power
kSoftEdgeBarPower, and above the bar its share counts from it to 1, to the power kSoftEdgeRise.

- So a faint rim reaches only the paper's highest tops, and where the outline is whole the bar is 0 and the coat shows the
  paper's grain as a share of itself.
- A lower Intensity narrows the broken band by raising the paper's shares, not the bar, and a share of 1 always lands, so at
  Intensity 0 a soft line is its plain self (the soft ramp at Intensity 50: 22.8 levels off, floor 12.0; with the bar scaled by
  Intensity, 35.2).

**How they were chosen.** Fitted to the reference's soft Pencil (the soft ramp: 18.3 levels of 8 bits off, against its plain
floor of 12.0). Neighbours:

| Tried | Levels off |
| --- | --- |
| A bar of 1.0 / 1.2 | 21.0 / 19.1 |
| A power of 0.35 / 0.5 | 21.5 / 26.2 |
| A rise of 0.5 / 0.7 | 21.0 / 20.8 |

### `kHardEdgeBarDepth`

**What it does.** A hard Shape's edge breaks into the paper's tops too, as the reference's does: where its outline covers S < 1,
the thinned coat keeps clamp(1 + (share - bar) / kHardEdgeBarWidth) of itself, bar = kHardEdgeBarDepth times the soft edge's.

**How it was chosen.** Fitted to the reference's hard Pencil and Eraser against the margin (each case within its plain floor + 2
levels of 8 bits). The depth and width lie on a ridge, depth about 0.85 over width:

- 1.25 and 0.4 leave the most room, the Pencil's C at 200 px 2.39 against 2.53;
- 1.2 and 0.35, 1.3 and 0.45 alike;
- 1.0 and 0.3: the full-pressure ramp 4.30 against 3.96.

### `kSoftEdgeHardFade`

**What it does.** On the 2nd to 4th Shapes, the hard edge's thinning in their blend fades out below a bar
StrokePaint::softHardDepth times the soft one, over this much of the paper's share, as a hard edge's does below its own, so no
haze is left past the clumps.

**How it was chosen.** Fitted to the second round's readings with the Shapes' depths (RebuiltStroke's kSoftEdgeHardDepth):

- the 2nd Shape 19.68 levels of 8 bits off (20.18 with its haze), its total error 38 % lower;
- the 4th 14.42 (15.20).

A width of 0.8 left a haze; 0.2 was worse on both.

## Mixing tools' coats

### `kCoatLeastRise`, `kCoatWholeAlpha`

**What they do.** They guard the step where a mixing tool's alpha says how much of a pixel it coated:

- **kCoatLeastRise:** a rise of alpha under this (about 6.5 levels of 16 bits) is rounding on a pixel whose colour alone
  changed, not a coat.
- **kCoatWholeAlpha:** over paint at this or more (about 65 levels below whole), the gap left, 1 - a0, is so small that a
  rounding step in either alpha moves the coat (a1 - a0) / (1 - a0) by a lot.

Both go the paper's share instead.

**How they were chosen.** Guards on the arithmetic, not fitted: the readings are the same to the hundredth for a least rise of
1e-5 to 1e-2 and a whole alpha of 0.99 to never (above 1). At 0.9, the Brush's two-stroke reading goes from 5.07 to 5.45 levels
of 8 bits.

### `uncoatedDensity`, `uncoatedTop`, `edgeBarDepth`, `edgeBarWidth`

**What they do.** The Brush (thinsCoat), where its alpha can't say how much it coated (over paint already whole):

- **uncoatedDensity, uncoatedTop:** a whole coat through the paper, its painted tile going uncoatedTop · (1 - exp(-uncoatedDensity
  · share)) of its way; 0 keeps the paper's share.
- **edgeBarDepth, edgeBarWidth:** on its edge, where its outline covers less than all of a pixel, the paper's tops alone take it,
  as a hard stamp's edge: a bar edgeBarDepth times the soft edge's, faded over edgeBarWidth; 0 for none.

### `kAtOnce`

**What it does.** A mixing tool's painted tile is laid back through the paper this many pixels at a time: the eight floats an AVX2
register holds. Each lane takes the same steps as one pixel does alone (`mixingWayThroughPaper`), so the pixels are the same to the last
bit (`StrokeMerge.WaysTogetherAsAlone`).

**How it was chosen.** The painting files are built for AVX2 already. Against four at a time, a scribble with the Brush at 120 and
200 px takes 7 to 8 % less time, the Marker's and Water Color's up to 2 % less.

### `wayAfterPasses`, `countsMixingPasses`

**What they do.** A mixing tool's stroke goes on filling the texture each time it goes over a pixel, as separate strokes do. With n passes
([stroke-passes.md](stroke-passes.md)), w the way one pass goes through the paper and c what one pass covers, the pixel goes

(1 - (1 - w · c)^n) / (1 - (1 - c)^n)

of its way: what n separate strokes would lay, over what the painted tile holds. For a full coat that is 1 - (1 - w)^n. Where the Brush reads
its way from the alpha, which has the passes' density summed already, it takes as many passes as they make full coats. A pixel gone over once
keeps its way to the bit.

`countsMixingPasses` is on for the Brush, the Marker and Water Color with a texture on their whole coat. It is off where the paper is taken
dab by dab (their softer Shapes without a form), for a brush shape stamped once a stroke, for the Eraser, and for the transparent colour,
which goes the Eraser's way.

**How it was chosen (2026-12-23).** Worked out, not tuned. Before, a pixel stopped once the stroke's own paint there was whole, however often
the stroke went on over it, while separate strokes went on; the reference goes on in one stroke too. Sixteen passes at 30.5 px over Paper
Grain, Blending 0, the average coverage in %, one stroke and separate ones:

| | Before | One stroke | Separate |
| --- | --- | --- | --- |
| Water Color, texture and blot map | 59.0 | 94.4 | 94.3 |
| The same at Density 60 | 56.8 | 88.6 | 83.4 |
| The same at Density 30 | 50.3 | 71.7 | 66.7 |
| Brush, texture and blot map, Density 60 | 81.8 | 89.7 | 86.5 |
| Brush over a painted layer, texture, Density 30 | 81.6 | 92.5 | 92.7 |

- **Tried:** counting every pass as a full coat. Water Color at Density 30 then came to 76.3 %.
- **What is left with thin paint:** one stroke fills somewhat faster than separate ones. It picks up its own plain copy, which is fuller than
  what shows through the paper, and c leaves out that a blot map lays less in its thin places. Picking up what shows would change single
  strokes too.

### `kShowsNothing`

**What it does.** Of a pixel's way: under half a 16-bit level of whole paint, a stroke lays nothing, so more passes lay nothing either. Without
it a texture's black spots, whose share is 0 but for the rounding of a whole coat's exponential, came to 3 of 65535 levels in 16 passes.

### `kLeastPowerOfTwo`

**What it does.** The least power exp2Near is asked for here: 2 to the -126 is a float's least normal number, and below it the bits it builds
would be no number at all. Nothing shows of what is that small.

## Painting through the paper

A stamp tool that paints with a texture on its whole coat (not dab by dab: `StrokePaint::paperPerDab`) has its coat thinned by the
paper at the merge (`TileShares::cover`). Its coverage c is read as a density, -ln(1 - c), and the paper lets a share s of that
through: 1 - exp(-density · s).

### `kPaperFullDensity` (`StrokeMerge.h`)

**What it does.** The most density one pass of a coat holds against the paper: a full coat keeps the paper's darkest pits open, as
the reference's does. Past it, a pixel the stroke goes over again builds on (`builtThrough`): the coat's density through the paper
(at most this) times the density summed over this, at most once a pass where the stroke counts its passes (`countsPasses`). So the
coat builds as separate strokes would, its opacity and outline thinning each pass as they thin one stroke, and never past the coat
itself.

**How it was chosen.** Fitted to the reference's textured Pencil (ramp-full, ramp-pressure, ramp-density40 on Doodlebold's own plain
coverage): 7.5 to 9 alike. The Pencil's own full pass is about 7.3 at a line's middle (14 to 200 px) and never reaches it.

**Building up past it (2026-12-18).** It used to be a ceiling for the whole stroke: once a pixel's coat counted whole, from the 2nd
pass on, more passes in the same stroke added nothing, while separate strokes kept building. Measured from the outside, the reference
builds up toward solid in one stroke as in separate strokes. A painter's 0.1.52 Pencil (14.4 px, a Noise 02 blot map at 54, Paper Grain at 26)
along one line, the band's mean in %, one stroke:

| Passes | 1 | 2 | 4 | 8 | 16 |
| --- | --- | --- | --- | --- | --- |
| The reference, full pressure | 77.1 | 92.0 | 97.9 | 99.5 | 99.8 |
| Before | 81.5 | 87.4 | 88.6 | 88.8 | 88.8 |
| After | 81.5 | 90.9 | 95.3 | 97.1 | 97.9 |
| The reference, half pressure | 14.0 | 25.4 | 42.3 | 61.9 | 77.3 |
| After (before: the same to 8, then 71.9) | 12.9 | 23.1 | 38.3 | 56.3 | 72.2 |

- One stroke and separate strokes now agree within 0.4 points at full pressure.
- What was left short of the reference's 100 % was mostly the paper's darkest places, where its share was 0 and a coat never took paint.
  Since 2026-12-21 a texture scaled down is averaged ([paper-grain.md](paper-grain.md)), and with a blot map no share is 0
  (blotLeastShare).

### `kPaperSolidDensity` (`StrokeMerge.h`)

**What it does.** With the paper on the whole coat, a pixel takes stamps until its density summed reaches this
(`StampTip::coatBuildsThroughPaper`); without, kSolidDensity's 12 (`StampTip.cpp`), past which more paint shows nothing more.

**How it was chosen.** A share s of the paper is full in 16 bits once this times s reaches ln(2 · 65535) = 11.8, so from 128, shares
from 0.092 up fill. A stroke's single pass lays about 7 at most, so a pixel stops taking stamps only after some 17 passes over it.
With a blot map on too the darker grains go on filling past that, so each pixel has a stop of its own (kPaperFullCoats).

### `kPaperFullCoats`, `isFullThroughPaper`, `shareThroughPaper` (`StrokeMerge.h`)

**What they do.** With a blot map and a texture, a pixel stops taking stamps when its own paint is full: when the density summed and the
passes over it, the two its coat is built by (`builtThrough`), have each brought this many full coats through its share of the paper. The
lightest grains stop after 2 passes, a black spot after far more, so one stroke fills the paper as separate strokes do.
`shareThroughPaper` is the share both the merge and the stop read, so they can't disagree.

**How it was chosen.** Worked out, not tuned: 1.5 coats of kPaperFullDensity are a density of 12, just past the ln(2 · 65535) = 11.8 from
where a coat is within half a 16-bit level of whole. The test `FullGrainsTakeNoMore` holds the merge to it.

**What it replaced (2026-12-22).** All pixels stopped at kPaperSolidDensity, some 17 passes, and the dark grains stayed white however long a
stroke went on: a painter's own scribble gone over four times in one stroke left its lightest pixel at 23 %, in four strokes at 45 %.
Letting every pixel go on longer was 19 to 23 % slower on a place gone over 16 times. With a stop for each it is faster than before
there, since the light grains stop sooner.

### `kPassesUncounted`

**What it does.** The passes of a pixel whose stroke doesn't count them (`countsPasses` off): its coat builds past kPaperFullDensity
with the density summed alone.

**How it was chosen.** Not tuned: infinity, so the bound by passes falls away. A round tip's single pass stays under
kPaperFullDensity (about 7.3 at a line's middle), so only a pixel gone over again builds past it, and a single pass is as it was.

### `countsPasses`, `DensityTile::passes`

**What they do.** A formed stamp tool (a blot map, a brush shape, bristles) can lay more than kPaperFullDensity in one pass where
its picture is dark (that Pencil: up to 13.6). So its stroke counts how many times it has gone over each pixel
(`StampLayer::passOf`), and its coat builds past kPaperFullDensity at most once a pass: the coat's density times the passes. A pass through the
middle counts about 1 (0.9 to 1.0 measured), so the single pass of a formed stroke is as it was: to the bit at 14 px; at 50 px, 5 pixels of
a 300 px line by at most 3 levels, where the count runs up to one stamp's share (its step over its diameter, 0.05) past 1.

### `kBlotFloorPx`, `kWaterBlotFloorPx`, `kMarkerBlotFloor`, `kBlotFloorLeastSize`, `blotLeastShare` (`StrokeMerge.h`), `leastShare`

**What they do.** With a blot map on too, the least share of a coat a texture lets through (`StrokePaint::leastShare`), so the texture's pure
black spots take paint with every pass: 0.28 px over the brush's set size, in px, so a small brush fills them faster than a large one.
Brushes under 5 px take the 5 px share. It is 0, and changes nothing, without a blot map (a brush shape or bristles are none) and while
erasing. The Brush takes the Pencil's; Water Color and the Marker have their own (below). With a texture alone its black spots stay bare for good, in the reference and here.

**How it was chosen (2026-12-22).** Fitted to the reference's density a pass (-ln(1 - coverage)) on Paper Grain's pure black spots at Scale
100 %, under straight lines tilted by 8 px over 300, with a Noise 02 blot map at 53. The reference adds twice as much on a level line exactly
between two pixel rows as on one through the middle of a row; a tilted line crosses every place, as a hand does.

| Size | The reference | 0.28 | 0.002 at every size, before |
| --- | --- | --- | --- |
| 14.4 px | 0.122 | 0.127 | 0.013 |
| 30.5 px | 0.061 | 0.063 | 0.014 |
| 120 px | 0.019 | 0.016 | 0.014 |
| 5 px, not fitted | 0.31 | 0.36 | 0.012 |
| 8 px, not fitted | 0.21 | 0.23 | 0.013 |
| 60 px, not fitted | 0.033 | 0.033 | 0.014 |
| 300 px, not fitted | 0.011 | 0.007 | 0.014 |

- **Tried:** 0.24 to 0.36. From 0.26 to 0.30 the fit is about alike; 0.28 is the middle.
- **A painter's own scribble, not fitted** (30.5 px, Paper Grain at 26): its lightest pixel, 14 % after one time over before, is at 53 %, the
  reference's at 48; four times over in one stroke 95 against 93 %, where it was 23.
- **Under 5 px** the reference isn't measured, and the share would grow until the texture was washed out.
- **At light pressure** the reference goes by the size the pressure gives the dab, not the set one, so black spots still take too little
  there.
- **Before (2026-12-21)** the least share was 0.002 at every size, fitted at 120 px alone.

**The mixing tools' (2026-12-23).** How much of the black spots is covered after one pass and after 16 in one stroke, under the same lines, in
%; before, 0 for all three at every size:

| Size | Brush: the reference | here | Marker: the reference | here | Water Color: the reference | here |
| --- | --- | --- | --- | --- | --- | --- |
| 5 px | 27, 99 | 36, 100 | 27, 99 | 23, 98 | 23, 98 | 21, 91 |
| 14.4 px | 11, 82 | 14, 91 | 13, 85 | 14, 91 | 10, 88 | 10, 81 |
| 30.5 px | 6, 62 | 7, 69 | 10, 81 | 10, 82 | 6, 73 | 5, 64 |
| 120 px | 2, 27 | 2, 25 | 6, 60 | 5, 57 | 2, 35 | 2, 22 |
| 300 px | 1, 16 | 1, 10 | 4, 45 | 3, 37 | 1, 22 | 1, 8 |

- **`kWaterBlotFloorPx`:** the Pencil's 0.28 px over Water Color's thinner coat: 6 deep where the Pencil's is 8, up to 0.8. With 0.28 itself a
  pass covered 14 % at 5 px.
- **`kMarkerBlotFloor`:** over the square root of the size, as the reference's fall less with size than the others'. Fitted at 14.4, 30.5 and
  120 px; the other sizes weren't. With the Pencil's a pass covered 59 % at 5 px and 1.5 % at 300 px.

### `kBlotShareKept` (`StrokeMerge.h`)

**What it does.** A dark grain's share is the least one plus this much of its own, if that is more than its own (`shareThroughPaper`), so the
darkest grains still differ. Grains over 4 times the least share keep their own to the bit.

**How it was chosen.** Fitted with kBlotFloorPx, on greys 1 to 15 of 255 under the same tilted lines: the density a pass there is within 8 % of
the reference's at 14.4 and 30.5 px, and from 18 % under to 8 % over at 120 px. Tried 0.5, 0.75 and 0.9; 0.9 is about as close there, but
moves lighter grains too, up to 10 times the least share, and those already fill faster than the reference's.

## Erasing through the paper

### `kPaperFullDensityErasing`

**What it does.** Erasing through the paper, the coat counts as full from this density.

**How it was chosen.** On the reference's Eraser over solid paint (the C at 35 / 100 / 400 px, Canvas and Paper Grain at Strength
95 and 100):

- 8 left the twelve cases 12.6 to 32.8 levels off, its coat erasing 0.86 to 0.92 on average where the reference's erases 0.81 to
  0.85.
- At 100 px, Canvas / Paper Grain 95:

  | Density | 7 | 6 | 5 | 4 |
  | --- | --- | --- | --- | --- |
  | Levels off | 19.8 / 12.7 | 14.9 / 13.8 | 15.0 / 18.1 | 21.4 / 27.3 |

- At 6 every case is closer: Canvas 13.8 to 22.7, Paper Grain 11.9 to 20.2.
- Canvas alone would take 5 and Paper Grain 7: the curve itself still differs a little.

### `kErasingDensityShare`

**What it does.** Erasing through the paper, where the coat is full, the paper bites by the density the stamps laid at the
pixel, summed, this share of it, at most kPaperFullDensity. Short of full, it bites by that or by what the coat itself says
(kPaperFullDensityErasing), the more.

**How it was chosen.** The reference's Eraser takes more where more of its stamps overlap, at the same paper: at a mid-light paper
0.835 at the C's middle, 0.69 at its edge, where a coat counting as full from kPaperFullDensityErasing took 0.755 across. Fitted
on its Eraser over solid paint, Canvas and Paper Grain at 35 / 100 / 400 px, Strength 95 and 100:

| Share | 0.8 | 0.85 | 0.9 | 0.95 | 1.0 |
| --- | --- | --- | --- | --- | --- |
| Levels on average | 9.77 | 8.02 | 7.63 | 7.68 | 8.10 |

That's against 11.49 before. By the summed density alone everywhere took them to 6.28, but the light end of the texture
readings' Eraser and transparent-colour ramps (Density on pressure) went 2.0 to 3.3 -> 5.8 levels.
