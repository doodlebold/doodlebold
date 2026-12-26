# DabTip.cpp: the mixing tools' dabs

The named values in `src/core/stroke/DabTipEvents.inc` and `src/core/stroke/DabTipValues.inc`: what they are, what they do, and
how they were chosen. The values themselves are in the code.

> **Terms:** "the reference" is the painting program Doodlebold's brushes are fitted to; "levels" are 8-bit levels of 255
> unless an entry says otherwise. See the [index](README.md#terms).

## Contents

- [Marker](#marker)
- [Dabs](#dabs)
- [Blot maps](#blot-maps)
- [The Brush's grid and edges](#the-brushs-grid-and-edges)
- [The Brush laid in groups](#the-brush-laid-in-groups)
- [Water Color laid in groups](#water-color-laid-in-groups)

## Marker

### `kMarkerEdgeShiftSmall`, `kMarkerEdgeSmallRadius`, `kMarkerEdgeLargeRadius`, `kMarkerEdgeFullRadius`, `kMarkerEdgeBlur`

**How the reference's Marker lays a group.** It lays a group through one mask:

- Each pixel its stamps reach takes their shares together, each its opacity times its cover, taking its share of what's left, in
  whole numbers (kMaskOne, shared with the direct lay).
- A pixel's top is the highest of the stamps' that ever reached it and never falls.
- The pixel moves toward the colour the group carries, at an alpha of the higher of its top and its own, by the mask: over paint
  a faint group tints it, over nothing a click reaches Density times Density.

**What they do.** They set the Marker's soft Shapes' edge. Each stamp's profile is read kMarkerEdgeShiftSmall / Large px further
in (the earlier kMarkerEdgeShift in RebuiltStroke.cpp sets the 5th Shape's outline, which these Shapes don't take), and blurred
by kMarkerEdgeBlur px: the profile's edge around its half point is read as wide as its own width and the blur together (the root
of the sum of their squares), as the Brush's dab is.

- **kMarkerEdgeShiftSmall / Large:** the shift at a nominal radius of kMarkerEdgeSmallRadius and at kMarkerEdgeLargeRadius and
  above, straight between.
- **Below kMarkerEdgeFullRadius** the shift and the blur shrink with the radius.

**Why.** On the reference's C (Size 35 / 50 / 100 / 200, starting settings, pen pressure as recorded) ours lay the 2nd to 4th
Shapes' edges out by a fixed amount at every size, 0.85 / 0.5 / 0.3 px at half the line's top on the 2nd / 3rd / 4th, and steeper
at their foot than the reference's; the 1st Shape's 0.3 px out at 35 px and 0.9 px in at 200 px.

**How they were chosen.**

- **The smallest radii:** on the C the Marker's size follows pressure (0.48 to 0.78), so at 35 px its stamps run from about that
  radius up and the fit covers them; the reference wasn't measured on smaller ones. Held whole there, a 4 px line on the 2nd
  Shape lost its top (its half band 10,421 -> 895 px) and grew a faint halo (8,213 -> 25,568), the blur far wider than the
  stamp's own edge; shrinking from 17.5 px instead moved the 35 px C (2nd Shape 1.18 -> 1.56).
- **The shifts,** fitted with the blur at Sharpness 50 on the four sizes: the 2nd Shape's best 0.9 / 0.85 / 0.6 / 0.3 px at 35 /
  50 / 100 / 200 px with a 1 px blur, the 3rd's 0.8 / 0.95 / 0.75 / 0.3, the 4th's 0.45 / 0.5 / 0.6 / 0.45 with 0.5 px (blur 0.5
  / 1.0 / 1.5 tried with each: on the 4th 1.0 laid the small sizes 1 px too wide, the stamps' faint parts adding up along the
  line).
- **The 1st Shape:** 0.2 / 0.12 at the small end (35 px 0.46 / 0.87, 50 px 0.58 / 0.54) and -0.8 / -1.1 at the large (200 px
  1.81 / 1.63).
- **Rejected:** widening the edge in proportion to the size in place of the blur (1.1 / 1.2 times) laid the large sizes far too
  wide (+2.5 px at 200 px), the faint parts of the many stamps across the line adding up.

The four Shapes on the C at Sharpness 50, before -> after:

| Shape | 35 px | 50 px | 100 px | 200 px |
| --- | --- | --- | --- | --- |
| 1st | 1.83 -> 0.46 | 0.73 -> 0.58 | 1.44 -> 1.04 | 2.52 -> 1.63 |
| 2nd | 6.06 -> 1.18 | 4.28 -> 1.11 | 2.29 -> 1.11 | 1.57 -> 1.40 |
| 3rd | 3.70 -> 1.06 | 3.95 -> 0.98 | 1.95 -> 0.58 | 0.98 -> 0.73 |
| 4th | 2.73 -> 0.66 | 2.32 -> 0.50 | 1.85 -> 0.74 | 1.10 -> 0.65 |

The Marker's 35 readings went 5.970 -> 5.938: two better (its blot maps' ramps on the 1st and 3rd Shapes), none worse.

### `kMarkerBlendingCurve`

**What it does.** The Marker's own Blending curve, in place of the shared one (`kBlendingCurve`, 1.6, which the Brush's dabs and
Water Color use). Its brush colour falls away faster with Blending, and what it carries follows what's under it sooner: the
reference's Marker keeps far more of what's under it than the shared curve gives.

**How it was chosen.** The power of what Blending leaves, at each Blending, straight between the points, held below the first and
above the last. Above 50 it was refitted when the Marker's Blending stopped following pressure (its colour's share followed the
ceiling instead; since then a lighter touch counts as a higher Blending, `kMarkerBlendingByTouch`). From 0 to 60 one power, the first
point's, was fitted afterwards (below). With Blending pressure on, a light touch reads the curve at its higher Blending.

The readings are the reference's Marker at a painter's own settings on a blot map, Blending changed alone. They are 250 pen events
20 px apart along a level line, all at 1.0 or all at 0.3, with Blending pressure on and off. The lines are over black, for the brush
colour's blue at x 1000 to 5000, and over grey (128), for the ground's share of the colour.

- **How each point was fitted:** the power whose four lines over black come closest with Blending pressure on (the Marker's start).
  Where two powers are within 2 levels there, the one closer on all four lines was taken.
- **Blending pressure on and off pull apart a little:** off, the lines want a power about 0.1 lower.

**Now, refitted with `kMarkerLetGo` and `kMarkerBlendingByTouch` (below):**

| Blending | 60 % | 70 % | 75 % | 85 % | 95 % |
| --- | --- | --- | --- | --- | --- |
| Power | 1.85 | 1.8 | 1.75 | 1.75 | 1.7 |

**As first fitted, with Persistence as a plain power:**

| Blending | 60 % | 70 % | 75 % | 85 % | 95 % |
| --- | --- | --- | --- | --- | --- |
| Power | 1.95 | 1.9 | 1.85 | 1.8 | 1.7 |
| Levels off, the 10 readings with Blending pressure on | 28 | 17 | 16 | 9 | 5 |
| Levels off, all 20 | 75 | 61 | 41 | 21 | 8 |
| Most apart over grey, ground's share | 5 % | 5 % | 4 % | 2 % | 1 % |

- **Tried at each:**
  - 60: 1.2 to 2.3;
  - 70: 1.2 to 2.3;
  - 75: 1.6 to 2.2;
  - 85: 1.4 to 3.3;
  - 95: 1.0 to 7.0.
- **The curve before the refit:** 2.6 / 2.7 / 3.3 / 7.0 at 60 / 70 / 85 / 95, fitted on the reference's plain C stroke over the field
  while Blending followed pressure. It was 485 / 555 / 570 / 364 / 73 levels off these lines at 60 / 70 / 75 / 85 / 95.
  - It was fitted with the carry's keep per stamp, whose power rises evenly to 1.3 times at 100 % (`kMarkerKeepFasterAt100`). That
    is unchanged.
- **The transparent colour** reads this curve as a colour does (rebuilt-stroke.md, "How the Marker lays paint").
- **Above 95:** the reference lays almost nothing, and nothing at all from 99 (no pixel changes over black or grey). Held at 1.7 the
  curve does the same: at 98 about 2.4 million pixels change, by 1 level at most, and at 99 and 100 none, as in the reference.
**Below 60: one power, 1.95, held from the first point.** The Marker went through the shared curve up to Blending 50, and its lines
there were 8 to 16 levels brighter than the reference's. The shared curve was set by the Brush (white at Blending 50 over red lays a
third of the brush colour, `MixingRules.BlendingFiftyGivesAThird`), not by a Marker reading. Blending 51 to 59, once
straight from 1.6 to 1.95, is now 1.95 too. The reference's lines at Blending 0, 10, 25, 40 and 50 are the same eight
as above (full and 0.3, Blending pressure on and off, over black and grey).

- **How it was fitted:** the one power closest on all eight lines at 25, 40 and 50 together, summed over black and over grey. It
  isn't the rule above (closest with Blending pressure on), as that doesn't hold below 50. There the lines with Blending pressure
  on are left too blue by something else: at Blending 0, where no power changes anything, their light line is 117 against 104 to
  105 at the end. With that rule the power would climb to cover it, from 2.05 at 50 to 3 or more at 10, and the lines without
  Blending pressure would move away from the reference's.

  | Power at 25, 40 and 50 | Levels off over black, 60 readings | % off over grey, 60 readings |
  | --- | --- | --- |
  | 1.6 (the shared curve) | 615 | 406 |
  | 1.8 | 364 | 239 |
  | 1.9 | 265 | 180 |
  | 1.95 | 245 | 179 |
  | 2.0 | 259 | 184 |
  | 2.05 | 269 | 190 |

- **How close each Blending lands with 1.95.** Levels off over black are the blue at x 1000 to 5000, all eight lines; over grey, the
  ground's share:

  | Blending | 0 | 10 | 25 | 40 | 50 |
  | --- | --- | --- | --- | --- | --- |
  | Levels off over black, the shared curve | 113 | 138 | 176 | 213 | 226 |
  | Levels off over black, 1.95 | 113 | 113 | 102 | 73 | 70 |
  | % off over grey, the shared curve | 78 | 90 | 117 | 138 | 151 |
  | % off over grey, 1.95 | 78 | 76 | 70 | 54 | 55 |

- **At Blending 50, blue over black at x 1000 to 5000:**

  | Line | The reference's | Shared curve | 1.95 |
  | --- | --- | --- | --- |
  | full, Blending pressure on | 51 / 84 / 100 / 107 / 111 | 67 / 100 / 112 / 117 / 119 | 56 / 87 / 100 / 107 / 110 |
  | 0.3, Blending pressure on | 21 / 39 / 49 / 53 / 55 | 37 / 57 / 65 / 68 / 70 | 29 / 47 / 55 / 58 / 59 |
  | full, Blending pressure off | 77 / 96 / 106 / 110 / 112 | 87 / 107 / 115 / 118 / 120 | 73 / 94 / 104 / 108 / 110 |
  | 0.3, Blending pressure off | 83 / 101 / 107 / 109 / 109 | 93 / 110 / 114 / 115 / 115 | 79 / 99 / 103 / 105 / 105 |

- **What's left:** the 0.3 line with Blending pressure on still carries too much of the brush colour at every Blending below 60,
  more the lower it goes: 4 to 8 levels at 50, and at Blending 0, 87 / 111 / 116 / 117 / 117 against 57 / 90 / 101 / 104 / 105.
  That was the colour's share following the dabs' ceiling, fitted at 75. `kMarkerBlendingByTouch` replaced it: the light line at
  Blending 0 now ends at 105, the reference's.
- **Blending 60 and above were unchanged then:** their points were the same, and the saved Marker cases at 75 kept their checksums.

**The refit with `kMarkerLetGo`.** Letting go as the square of -ln Persistence builds the brush colour more slowly at middle
Persistence, so the full lines from Blending 40 to 85 ended 3 to 6 levels dark at the painter's Persistence. The point at 60 also sets
everything below 60, and with Blending pressure on a light touch reads the curve at its higher Blending (`kMarkerBlendingByTouch`), so
lowering the points lightens the light lines at low Blending too. The points at 60 to 85 and that power were refitted as one, on all 80
of the reference's lines (Blending 0 to 95; full and 0.3; Blending pressure on and off; over black and grey).

| Blending | 0 | 10 | 25 | 40 | 50 | 60 | 70 | 75 | 85 | 95 | all |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Levels / % off, the old points | 14 / 12 | 13 / 11 | 20 / 14 | 43 / 35 | 81 / 56 | 103 / 65 | 93 / 59 | 64 / 41 | 34 / 21 | 2 / 2 | 467 / 316 |
| Levels / % off, refitted | 16 / 13 | 22 / 18 | 25 / 17 | 19 / 14 | 26 / 18 | 38 / 20 | 22 / 18 | 20 / 13 | 7 / 5 | 3 / 5 | 198 / 141 |

- **Tried:** all four points lowered by 0.05 to 0.2 together (0.1 best, 259 / 172 with the old power); per-point variants; a fuller
  curve with points added below 60 (268 to 382 / 199 to 283); 85 at 1.8 (34 levels off there) and 1.75 (7); and with the points at
  1.85 / 1.8 / 1.75 / 1.75, `kMarkerBlendingByTouch` at 0.57, 0.62 and 0.67 (238 / 198 / 338 levels in all).

### `kMarkerSpacingDiameter`

**What it does.** How many of its stamps stand for one of the reference's, by size. The reference spaces its Marker stamps
further apart, as a share of their size, the smaller they are, so a pixel of a narrow Marker takes fewer whole steps. The count is
kMarkerStampsPerOldStamp times (diameter / kMarkerSpacingDiameter) to the power -kMarkerSpacingPower, levelled off at
kMarkerSpacingLeast of it at large sizes.

**How it was chosen.**

- **The 1st Shape's diameter and the power** were fitted to the reference's 40 px case and the 20 lines at 200 px together:

  | Diameter and power | 40 px case, within | Lines, within (levels) |
  | --- | --- | --- |
  | 85 px and 0.9 | 0.009 of the reference's 0.715, 0.409 and 0.132 | 0.47 |
  | 100 px and 0.7 | 0.010 | 0.97 |
  | 85 px and 1.0 | 0.019 | 0.36 |
  | 100 px and 0.5 | 0.026 | 1.29 |

- **The floor:** the ring test (426 px) holds from 0 to 0.35 and fails at 0.5 (0.027 a step). The Marker's readings are the same
  from 0 to 0.35, as none reaches the sizes it acts at (from about 500 px).

### `kMarkerKeepPerStamp`

**What it does.** How much of Persistence a Marker stamp's mix counts for in what the Marker carries, now that its brush colour
goes into the carry. A stamp counts by its weight: stamps that went closer than their spacing count for the distance they cover.

At a lift the stabilizer catches up in dabs a pixel or so apart, each one stamp of weight about 0.08. Counted whole, they took the
colour toward the brush colour over the last few pixels, and the last stamp laid it over the end of the stroke. Over black, a full
line at Blending 75 ended 8 levels brighter than its body.

Counted by weight, over the 12 recorded strokes the lift's step (the brightest of the last 200 px against 350 to 550 px back) is 2.0 on
average and at most 4. The reference's is 2.2 and 5; it was 2.9 and 6 before. Each stroke is within a level of the reference's.

**How it was chosen.** Fitted on the Marker's readings (its readings, the flat red line, the C stroke and the field):

- their mean 14.15 levels off at 0.08, against 15.94 before the reorder;
- 0.06 13.43 and 0.07 13.57, but the flat red line at 400 px 12.7 and 8.6 there, 4.7 here;
- 0.03 16.09, 0.5 26.37, and a whole stamp's worth (1) leaves it 48.8 and 71.6 off.

### `kMarkerLetGo`

**What it does.** How fast what the Marker carries lets go, by Persistence. For each stamp a dab brings (counted as
`kMarkerKeepPerStamp`
counts them, with the faster letting go above Blending 50 and the group powers), it keeps exp(−kMarkerLetGo × (ln Persistence)²) of
what it carries, in place of Persistence to the power of those stamps. Persistence 0 forgets at once and 100 never lets go, as before.
Between them, memory now grows with Persistence as fast as the reference's.

**Why.** With Persistence as a plain power, memory grew far too slowly with it. Over a line from blue paint onto red, blue's share at
x 5400 as a share of its share 500 px before the edge, at Blending 75:

| Persistence | 50 | a painter's own | 80 | 90 |
| --- | --- | --- | --- | --- |
| The reference's | 4 % | 34 % | 71 % | 93 % |
| As a power | 11 % | 27 % | 47 % | 69 % |
| kMarkerLetGo | 4 % | 34 % | 68 % | 92 % |

The brush colour builds as slowly as what's under is kept. At the Marker's starting Persistence 80 and Blending 50, over black, the
reference's full line reaches blue 78 at x 5000 (of 148). As a power it reached 100, and now 76.

**How it was chosen.**

- **Readings:** the reference's Marker at a painter's own settings on a blot map, the full line (250 events 20 px apart, all at 1.0)
  over blue (40, 80, 210) for x < 3000 and red (210, 40, 40) beyond. Persistence 0, 50 and 100 at Blending 25, 50 and 75; Persistence
  a painter's own, 80 and 90 at 75 (and 80 and 90 at 50); at 50 and the painter's also events 100 px apart and the line at 0.3. Plus
  the full lines over black at the painter's, 80 and 90.
- **Measure:** blue's share of the colour at eleven places along the line (least squares of the brush colour, the blue and the red),
  and blue over black at x 1000 to 5000.

| -ln Persistence to the power | % off, the 5 lines over the edge from the painter's to 90 | Levels off, the 6 lines over black |
| --- | --- | --- |
| 1 (Persistence as a power, before) | 926 | 415 |
| 1.5 | 311 | 164 |
| 2, scale 2.204 (taken) | 44 | 51 |

- **Each power was tried over a range of scales** (0.75 to 1.05 times one that meets the plain power at a middle Persistence).
- **On all 20 lines over the edge** the square is 449 % off, against 1446 as a power. It is off most on the sparse and light lines
  at Persistence 50, where it forgets too soon. 1.5 was closer there (394 % on the 16 lines without 80 and 90, against 411), and far
  off at 80 and 90.
- **Persistence 100** keeps the first dab's colour for good in both programs: nearly the ground alone, 95 to 100 % of it at Blending 25
  to 75 in the reference's, 98 to 100 % in ours.
- **What it moved:** the Marker's Blending curve was fitted with Persistence as a power, so its full lines from Blending 40 to 85 at
  the painter's Persistence built up a few levels too slowly with this alone. The curve was refitted on top of it
  (`kMarkerBlendingCurve`).


### `kMarkerSoftShapeKeep`

**What it does.** With a blot map on the 1st to 4th Shapes, a Marker stamp counts for this share of itself in what the Marker carries
(1st to 4th: 0.45 / 0.47 / 0.55 / 0.75). So the softer Shapes let go of what they carry more slowly and build up less of the brush
colour, as the reference's do. The 5th Shape, a brush shape, a bristle map and the Marker without a map are unchanged.

**Why.** The reference's Shapes build up more colour Shape by Shape: over black at Blending 75, the full line's blue at x 5000 is 23 /
31 / 37 / 47 / 58 on the 1st to 5th. Ours, with each Shape's own window (`kMarkerSoftBlotFoot`) and whole stamps, gave 30 / 40 / 44 /
48 / 57 before `kMarkerLetGo`.

**How it was chosen.** On those lines, the full line's blue at x 5000, and the light line's (0.3). First fitted before `kMarkerLetGo`,
then again on top of it and the refitted Blending curve:

| Weights, 1st to 4th | Fitted on | Full | Light |
| --- | --- | --- | --- |
| whole stamps | before | 30 / 40 / 44 / 48 | 11 / 15 / 17 / 19 |
| 0.6 / 0.7 / 0.8 / 1 | before | 26 / 36 / 41 / 48 | 10 / 14 / 16 / 18 |
| 0.45 / 0.55 / 0.7 / 1 | before | 22 / 33 / 41 / 50 | 9 / 13 / 16 / 19 |
| 0.45 / 0.55 / 0.7 / 1 | now | 23 / 34 / 43 / 53 | 8 / 12 / 15 / 18 |
| 0.45 / 0.45 / 0.5 / 0.7 | now | 23 / 30 / 36 / 47 | 8 / 11 / 14 / 17 |
| 0.45 / 0.47 / 0.55 / 0.75 (taken) | now | 23 / 31 / 38 / 48 | 8 / 11 / 14 / 17 |
| The reference's | | 23 / 31 / 37 / 47 | 7 / 10 / 13 / 17 |

A recorded stroke agrees. On the 2nd Shape over the field, the body of a painter's stroke over the red goes from (109, 64, 139),
with `kMarkerLetGo` alone, to (78, 71, 170), against the reference's (79, 70, 168).

### `kMarkerEventSpacing`

**What it does.** Laid in groups, the Marker's stamps lie as far apart as the reference's, as a share of their diameter by Shape
(1st to 5th). On the 1st to 4th Shapes the diameter is the soft profile's reach.

**How it was chosen.** Matched to the reference's stamp counts on the C at Stabilizer 3:

- the 1st at 50 px: 646 stamps against 646;
- the 2nd to 4th at 200 px: 350 / 583 / 957 against 350 / 583 / 958 (without the profile, 0.205 / 0.0939 / 0.0563 / 0.0343 gave
  the same counts);
- the 5th keeps kMarkerSpacing's 2.35 %, which the reference's counts at 689 / 1500 / 4000 px are exactly (406 / 186 / 70
  against 406 / 187 / 70).

### `kMarkerRecentFollow`

**What it does.** How far the stamps recent events brought follow each new event's count. Below the Shape's most, a group holds
that many, rounded down, so a run of events with few stamps keeps the groups small a while, as the reference's.

**How it was chosen.** Fitted to the reference's group counts (above):

| Follow | 0.2 | 0.3 | 0.5 | 1.0 | Notes |
| --- | --- | --- | --- | --- | --- |
| 4000 px | 70 | 70 | 70 | 56 | |
| 1500 px | 82 | 79 | 77 | 57 | (70, 73) |
| 50 px | 280 | 270 | 266 | 262 | (264) |

Rounded to the nearest instead, 4000 px never comes to one stamp a group.

### `kMostBlotRowStamps`

**What it does.** The Marker with a blot map, on every Shape, lays a band's rows eight pixels at a time (`layBlotMarkerRow`), and keeps
each of the band's stamps' numbers in eight lanes for the row. This is how many stamps it keeps room for; a band with more is laid
pixel by pixel.

**How it was chosen.** It is the most stamps a Marker dab can hold, the largest of `kMarkerGroupMost` and
`kMarkerGroupMostAntiRipple` (12), worked out from them, not a number of its own. A Marker dab is one group (`groupStamps`), and a band
holds at most its dab's stamps, so no Marker band is turned down for how many stamps it has. The prototype kept room for 16.

### `kMostBlotSurePixels`

**What it does.** The Marker with a blot map reads, for each pixel of a row it lays, what the map eats there and where a stamp is
sure to lay nothing or all (`StampForm::blotSureRow`). Those numbers depend only on the pixel's place in the map's repeat over the
canvas and on the stroke's Shape, so the stroke keeps them for the whole repeat (`DabPainter::m_blotSure`). A row of the repeat is
filled before the first dab that covers a canvas row it repeats on, and every later dab copies its rows' numbers. Before, each dab
read the map for each of its rows again: on the 2nd Shape, where every dab is one stamp, 9 to 11 % of the samples. Kept, the
painter's Marker on its 2nd Shape takes 4 to 7 % less CPU. This is the largest repeat, in pixels, it keeps; past it each dab reads
the map as before.

**How it was chosen.** For memory, not speed: three floats a pixel, so 4,194,304 px, a repeat 2048 px square, is 48 MB at most for
the stroke. The painter's Pastel map, 256 px at a Scale of 424 %, repeats every 1085 px: 1.2 million px, 14 MB. A row is only
written, and its memory only taken, once a dab covers it.

### `kAllLanes`

**What it does.** A lane mask with all `kWideLanes` lanes set, as `_mm256_movemask_ps` gives it when every lane passes. Where all
eight pixels of a block lay and take the colour the Marker carries, `layBlotMarkerRow` keeps each pixel's numbers and shows the eight
at once (`markerShowEight`, the steps `showMarkerPixel` takes one pixel at a time, to the bit); any other block is shown a pixel at a
time.

**How it was chosen.** It follows from the register's width, eight floats; it is not a tuning.

### `kWhollyCovered`

**What it does.** The Marker with a blot map: what a pixel's whole opacity (`Reach::whole`) is set to once a stamp has covered it
wholly. From then, over paint the pixel takes all of the Marker's colour, at any pressure. Before that, the colour goes toward the Marker's by the pixel's opacity
over its whole opacity: the opacity it would have had if every stamp that reached it had covered it wholly.

**How it was chosen.** A marker, not a tuning: −1 lies below any opacity (0 to 1), so it can't be taken for one. Without it, a pixel
reached first by the soft edge of a stamp and then covered wholly kept its whole opacity a little above its opacity; at light pressure,
where the opacity climbs slowly, the gap stayed, and the Marker's body over paint showed some of the ground (about a third at a
third of full pressure, measured against the dab's top). The reference's blot-map body over paint takes the whole colour at any
pressure. A brush shape keeps no whole opacity: the reference's brush-shape specks let the ground through below full pressure (61 %
at 0.4), so their share stays the opacity over the dab's top.

### `kMarkerKeepCountPower`

**What it does.** The carry's count of a group's stamps, to this power: a group of n stamps keeps Persistence to
kMarkerKeepPerStamp n^1.1 (with the spacing above), so a fast stroke's full groups let go of a little more each stamp than a slow
stroke's groups of one or two. The slow strokes don't move.

**How it was chosen.** Fitted on the 36 Marker readings and the kept Pastel fits over the field:

| Power | 1 | 1.1 | 1.15 | 1.2 | The build before |
| --- | --- | --- | --- | --- | --- |
| The 36 readings | 8.57 | 8.20 | 8.15 | 8.14 | |
| The Pastel at Blending 85 % | 6.14 | 3.03 | 4.82 | 7.04 | 2.69 |
| The Marker's plain C at 50 px | 8.98 | 5.73 | 4.28 | 3.35 | 4.47 |

- 1.1 keeps every kept Pastel fit within 0.35 of the build before or better.
- A rate raised for every group instead (1.5 times) mends the flat red at 400 px but loses the slow strokes' colour (marker/cross
  10.6 -> 24.4).

### `kMostMarkerCover`

**What it does.** How far a whole Marker stamp moves a pixel's colour toward the dab's paint over paint: its paint laid counts as
if its cover were at most this, -ln(1 - 0.999) = 6.9, not kSolidDensity's 12.

**How it was chosen.** Against the reference's Marker over flat paint the value is nearly flat from 0.5 to 1.0, a lower cap
bringing the colour over paint closer and the colour past it further off: no test settles 0.999.

### `kPickUpPastOuter`

**What it does.** The Marker picks up once a dab, from places on a grid over all its stamps (`averageOverMask`). A place counts
when some stamp touches it: its distance (`maths::hypot`, rounded to float) is inside the stamp's outer end and the stamp's mark
there is more than nothing. The stamps are tried in order until one touches. A stamp whose squared distance from the place, worked
out in double, is at least (outer end + `kPickUpPastOuter`)² is passed over without its distance. `hypot`'s distance there
rounds to at least the outer end, which the test counts as outside, so the same places count as before, and the pixels are the
same to the bit.

**Why this value.** It has to be more than double's rounding of the squared distance, about 1e-11 px at 100000 px; any margin
above that passes over the same places. 1/1024 px matches `kSolidMargin`. On the 150 px Round Bristle Marker each place had tried
5.2 stamps, most of them far away, so the pickup's time on the stroke's thread fell from about 420 to 195 ms for a 2 s stroke
across 15000 px (2026-12-09).

## Dabs

### `kStampsPerDab`

**What it does.** By edge, from the softest: a fast event's stamps mix in dabs of at most this many, but the Brush's (below). It
binds only on an event of more stamps: the recorded C stroke on a 3000 px canvas splits at 50 and 200 px, from 600 px not (but
Water Color's 5th Shape at 600).

**How it was chosen.**

- **Water Color:** the 5th Shape's 4 is fitted to the reference's quick line (4 to 6 fit alike) and its 3rd's 8 is in the best
  band (8 and up). Its readings, on the 5th Shape, score 5.02 to 5.10 levels from 2 to 8.
- **Blur and Smudge** paint the same at every value from 1 stamp a dab to a whole event (Blur within 0.1 of a level, Smudge
  exactly), so the values aren't theirs.
- **The Marker's readings** (5th Shape, where it splits 1 of 33 events of the quick line) score 17.96 from 2 to 8.
- **Untuned:** no reading reaches Water Color's 1st, 2nd and 4th Shapes or the Marker's 1st to 4th. There, halving or doubling a
  Shape's value moves the C stroke at 50 and 200 px by 1.2 to 2.4 levels on average for Water Color and up to 24 for the Marker;
  halving costs Water Color 13 to 30 % more time at 200 px and doubling saves up to 12 %.

### `kAlongRatioSteps`, `kAlongKneeShape`, `kWholeAlongShape`

**What they do.** The outline along the path (alongTable): kept at this many places out from a stamp's centre, worked out from as
many steps each along the line through the place, and kept for ramps that differ by 1 / kAlongRatioSteps of the radius.

- A straight pass gives each pixel the stamp's side profile up to kAlongKneeShape, and further in its -ln(1 - shape) goes on
  rising as steeply as it does there, so no stamp's outline along the path has a sharp ring that a start or an end would show.
- From kWholeAlongShape the pixel counts as whole, as one a stamp's core covers did before (kept).

**How they were chosen.**

- **The knee:** lower fits the reference's donut better (its three Shapes' levels off, added up):

  | Knee | 0.93 | 0.95 | 0.999 |
  | --- | --- | --- | --- |
  | Levels off, added up | 10.79 | 11.13 | 11.61 |

  But from 0.92 down a straight line's end ripples (0.75 of a level at 0.92, 1.1 at 0.9) and its side dips (252 at 0.9); 0.95 is
  inside the band with neither, 0.93 to 0.999. An earlier cut at 0.999 showed rings in its frames; the finished line shows
  none at 0.999 now.
- **The whole:** from 0.99 to 0.9999 the soft Shapes at 1500 px move by 3 levels at most and the donut by 0.04, so 0.995 is a
  middle choice of speed: 0.99 paints 1 to 7 % faster, 0.999 and up 0 to 6 % slower. At 0.95 the side turns solid out to 120 px
  from the path (255 for 247).
- **The table's three sizes:** against the reference's donut and the Brush's readings, 128 places score worse and 512 within
  0.005 of a level; twice the steps moves the donut by 1 in 65535 at most and no score; ratios kept to 1/256 score within 0.006
  of a level of exact ones, and 128 worse.

### `kEmptyAlpha`

**What it does.** A pixel fainter than this counts as empty when picked up: alpha 2 of 255 is empty, 3 is paint, as the
reference's Brush has it. Below Blur Pressure the Brush tests the average of its pickup against it, so a wash at alpha 3 counts as
empty there when any of the pickup lies off it.

**How it was chosen.** Fitted to the reference's drag-out readings: dragged out of red at alpha 1 and 2 the Brush lays within 0.2
of a level of the reference, and any value from 515/65535 to 770/65535 fits.

### `kRowsPerJob`

**What it does.** A dab laid on the workers is cut into bands of this many rows of a tile, one job each, so a dab over a few tiles
still keeps every worker busy. Bands are used by the Brush's round dabs (`layOnWorkers`, the grids), and by the event-laid
Marker's tiles (`layEvent`) while an event reaches few tiles (`kMarkerBandsUpToTilesPerThread`). A Marker tile that one mask and
top cover whole stays one job. Each pixel reads and writes only its own values, and a Marker tile's stamps are decided for the
whole tile, so the pixels are the same however the bands are shared.

**How it was chosen.** For the Brush, 16 is older than these notes, and no reason was recorded. For the Marker it was timed on
2026-12-08 against 4, 8 and 32. The test was stroke 6 crossing 15000 px, `--live`, with the Round Bristle Marker at 150 px,
about 14 tiles an event, bands on every event. Main and each band height were taken in turns on a quiet machine, two runs each.
The figures are how far the ink is behind the pen, as a median:

| Rows a band | 15 threads | 4 threads | CPU s, 15 threads |
| --- | --- | --- | --- |
| One job a tile (before) | 1,241 / 1,252 ms | 1,428 / 1,396 ms | 17.1 |
| 4 | 303 / 302 ms | 1,275 / 1,277 ms | 20.8 |
| 8 | 338 / 429 ms | 1,262 / 1,232 ms | 20.3 |
| 16 | 365 / 361 ms | 1,262 / 1,245 ms | 19.5 |
| 32 | 559 / 549 ms | 1,305 / 1,288 ms | 18.5 |

- 4 rows is ahead only for the large bristle Markers on many threads.
- 4 rows costs more CPU everywhere, and on 2 threads it is 6 to 9 % further behind than one job a tile was.
- So the Marker shares the Brush's 16.

### `kMarkerBandsUpToTilesPerThread`

**What it does.** The event-laid Marker cuts its tiles into bands of `kRowsPerJob` rows only while an event reaches at most this
many tiles for each of the pool's threads. With more tiles, the tiles alone keep the workers busy: each is one job, which decides
its stamps itself, as before bands. An event that isn't laid on the workers is never cut.

**How it was chosen.** On 2026-12-08, a build that timed every tile job and every 16 rows within it modelled how much bands
would shorten each event's wait for its slowest tile. The test was stroke 6 crossing 15000 px, with the Round Bristle Marker at
150 to 1000 px and the plain Marker at 500 and 1500 px, on 4, 8 and 15 threads. The saving depends on tiles per thread, and is
about the same at every size:

| Tiles per thread | up to 1 | up to 1.5 | up to 2 | up to 3 | up to 4 | up to 6 | up to 8 | up to 16 | more |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Wait saved | 34–64 % | 34–51 % | 22–31 % | 11–21 % | 9–14 % | 5–8 % | 3–6 % | 2–3 % | 0–1 % |

- Without a gate, the plain 1500 px Marker on 4 threads fell from 71 to 425 ms behind the pen: there the bands bring work and no
  idle worker to take it.
- 4 and 8 were then timed against each other and against main, two runs each:
  - On 2 threads, the 150 px bristle Marker was level with main at 4 and 0.5 to 2.8 % behind it at 8, using 2 % more CPU.
  - At 300 px on 8 threads, 8 was 1 to 7 % ahead of 4.
  - At 300 px on 4 threads, 4 was 1 to 3 % behind main and 8 level.
  - At 500 px on 15 threads, all three were level.
- 4 keeps every case timed within about 3 % of main and follows the model, so it was kept.

### `kPictureRowsPerJob`

**What it does.** A brush shape's dab (StampTip::pictureStamps) goes to the workers from this many pixels, in bands of
kPictureRowsPerJob rows. Each of its pixels samples the picture once for every stamp over it, a hundred or so at Flat Nib's
Spacing 1, so even a 35 px dab (about 1600 px, under kParallelPixels) is worth sharing. The bands read and write only their own
pixels, so the pixels are the same however they're shared.

**How it was chosen.** Timed on the recorded C with Flat Nib on the Brush at 35 px, 16 cores, replayed whole (0.44 s of it
start-up):

| Pixels and rows | 4096 and 16 (a round dab's) | 1024 and 8 | 512 and 4 | 256 and 2 |
| --- | --- | --- | --- | --- |
| Time | 1.35 s | 0.86 s | 0.76 s | 0.69 s |

On 2 and 4 cores, 512 and 4 and 256 and 2 are the same. In the stroke view bench, done after the lift: 491 to 567 ms -> 40 to
46 ms.

### `kBehindDabWidthShare`

**What it does.** When behind, a dab takes as many stamps as its spacing fits into this share of their diameter along the way, or
its usual count where that is more: 10 stamps at the Brush's and Water Color's 5 % spacing, which raises the Brush's 1st, 3rd,
4th and 5th Shapes and Water Color's 3rd, 4th and 5th.

**How it was chosen.** Measured on 2026-11-13 on the 5th Shape, its look rechecked on the others on 2026-11-15. A trade-off: on 2
cores 0.25 keeps a behind stroke closer to one that kept up and shows the paint in shorter steps, for about 0.1 s more to finish
at 3000 px on the 5th Shape (the others not timed); 1.0 drags the colour further.

### `kLeastCountedShare`

**What it does.** With a texture a mixing stroke's passes are counted ([stroke-passes.md](stroke-passes.md)), a circle for each stamp. Stamps
closer than this share of their width, 0.05, are counted as one circle for all of them.

**Why.** Stamps can be far closer than that, and each circle writes to every row it crosses. A pass is then made of 20 circles, so along a
line a pixel's count is at most 0.05 out.

### `kPassRounding`, `sparePasses`

**What they do.** A straight line's count at a pixel can come to one circle more than its width holds. `sparePasses` takes that circle off,
with 0.001 of a pass for the rounding of each stamp to a 65536th, so a line that crosses a pixel once never counts as more than one pass and
is laid as it was.

### `kFallRate`

**What it does.** Pressure per px travelled: while the pen eases off, the most a pixel's paint counts as holding (`mixMemory`) comes
down toward `fallMemory`, by the share of this rate the pressure falls at, and all the way from this rate up. Only the Brush sets a
`fallMemory` (`kBrushFallMemory` in `RebuiltStroke.cpp`).

**How it was chosen.** Fitted to the reference's ramp over a field; how closely isn't recorded.

### `kNearlySolid`

**What it does.** The most a stamp's opacity, or the alpha of the paint it carries, counts as when its coat is worked out (`coatOf`), so its
density, -ln(1 - opacity), stays a number: 13.8, over a full coat's 8 either way.

## Blot maps

### `kBrushBlotBodyFrom`, `kBrushBlotBodyTo`

**What they do.** The Brush's 1st to 4th Shapes with a blot map: from Strength kBrushBlotBodyFrom the picture reaches into the
body, wholly from kBrushBlotBodyTo, a smoothstep between.

**How they were chosen.**

- The reference's blot-mix readings at Mess 26 % (Pastel, the slow ramp at 200 px) keep the outline-only rule (11.2 to 14.7
  levels; the body rule took them to 16 to 21).
- Its C at Strength 50 keeps the body rule (Blots and Fine Blots at 35 / 100 / 400 px, Shape 1 / 3: 40.9 / 35.4 -> 31.7 / 28.1
  levels, painted pixels -16 / -11 % -> -2 / -2 %).

### `kBrushBlotCutShape`

**What it does.** The Shape whose blot cut the Brush's softer Shapes take, counted from 0: the 5th.

**How it was chosen.** A held-out check showed the reference's cut as sharp at Shape 1 as at Shape 3 on a light blot map, only
the whole stroke's edge softer. On the pack's Brush over Blots and Blots&Noise at Shapes 1 and 3 (20 cases):

| Cut | Each Shape's own | The 3rd's | The 4th's | The 5th's |
| --- | --- | --- | --- | --- |
| Levels | 17.4 | 18.5 | 17.0 | 16.5 |

### `kWaterBlotTone`

**What it does.** Water Color's 5th Shape with a blot map takes the Brush's outline (StampForm::BlotWindow::BrushFifth), each
stamp laying this much paint inside it.

**How it was chosen.**

- **First fit,** on the reference's C, Blots at 35 / 100 px and Strength 50 / 100:

  | Tone | 0.3 | 0.2 | 0.15 |
  | --- | --- | --- | --- |
  | Levels off | 15.0 | 5.4 | 10.4 |

  Fine Blots at 100 px: 5.6 at 0.2. The stamp tools' rule with its skirt (before): 37.0; without the skirt, 40.4 (it laid too
  few pixels, 33 to 44 % under).
- **Refitted on the reference's own maps,** with its skirt kept: the pack's Water Color C over Blots and Blots&Noise at Shape 5
  (35 / 100 / 400 px, Strength 35 / 50 / 100) and its straight lines (samples 25 / 100 / 200 px apart):

  | Tone | The C (levels) | The lines |
  | --- | --- | --- |
  | 0.2 | 19.8 | 35.7, 15.7, 13.3 |
  | 0.35 | 13.1 | 18.3, 9.8, 10.6 |
  | 0.5 | 18.3 | 5.8, 18.6, 20.9 |

### `kWaterBlotBySamples`, `kWaterBlotSamplesAt`

**What they do.** Over a blot map Water Color's tone follows how close its pen samples fall, as its plain line's does. With n the
pen samples a stamp's diameter spans, the 5th Shape's blot tone is kWaterBlotTone times 1 + kWaterBlotBySamples (n -
kWaterBlotSamplesAt).

**How they were chosen.** The reference's tone falls with the samples' spacing (100 px, pressure 0.7):

| Samples apart | 25 px | 50 px | 100 px | 200 px |
| --- | --- | --- | --- | --- |
| 5th Shape | 0.48 | 0.41 | 0.36 | 0.34 |
| 3rd Shape | 0.49 | 0.43 | 0.34 | 0.31 |

| Slope, at | 0, 0.9 | 0.13, 0.9 | 0.2, 1.3 | 0.25, 1.2 |
| --- | --- | --- | --- | --- |
| The lines' centres, levels off | 11.4 | 9.1 | 8.3 | 8.3 |
| The pack's C at Shape 5 | 13.1 | 11.1 | 10.5 | 10.3 |

0.3 at 1.3 gave 8.7 / 10.8.

### `kWaterSoftBlotFloor`, `kWaterSoftBlotBySamples`

**What they do.** Water Color's 1st to 4th Shapes, laid in groups, take each stamp's dab times min(1, kWaterSoftBlotFloor +
kWaterSoftBlotBySamples n).

**How they were chosen.**

| Setting | 1 | (0.7, 0.2) | (0.4, 0.45) | (0.2, 0.6) | (0, 0.8) |
| --- | --- | --- | --- | --- | --- |
| The lines at 100 and 200 px (levels) | 14.7 + 23.2 | 13.1 + 17.5 | 12.2 + 11.1 | 11.6 + 9.8 | 11.5 + 13.6 |
| The pack's C at Shape 3 | 15.7 | 13.2 | 11.8 | 12.9 | 17.0 |

The 1st Shape keeps the dab whole: with it the pack's C at Shape 1 went 12.7 -> 24.7 levels (no line case reaches that Shape).

## The Brush's grid and edges

**Where it's used.** The Brush and Water Color lay on the grid only in the transparent colour or with Preserve Opacity, and with no
brush shape or bristle map; in a colour of their own they're laid in groups, and with a shape or map per pixel. The Marker lays by
events or per pixel, on no grid. Checked on 2026-12-24 by counting, over 549 strokes and every brush-pixel case. The tests that
compare the grid with the per-pixel model (`DabPainterGrid`) paint in those two ways and check with `DabPainter::waysLaid` that the
grid was used.

**At the canvas's edge.** A pixel is read between the grid points around it. On most canvas sizes the last pixels before the right and
bottom edge lie between a point on the canvas and one just past it, so a dab cut at the edge lays that one too (`stripsPastEdge`,
`DabTipGrids.inc`). Under such a point the melt reads the edge's pixel again. A tile wholly past the edge gets a record of the stroke
for its points, never a tile of the layer.

Without those points the last pixels (1, 3 or 7, by the points' spacing) got too little: on 2026-12-24, up to 72 levels less than
12 px further in at full pressure and the 5th Shape. A wide Water Color's melt carried that inwards too, up to 10 levels past those
pixels in the 1500 px brush-pixel cases. With them, and full pressure, tips of 700, 1500 and 3500 px stay within 1.3 levels of the
per-pixel model in the last 16 px (`CanvasEdgeStaysClose`, `WideEdgeStrokeStaysOnIt`). They cost no time that could be measured.

### `kGridTwoFrom`, `kGridFourFrom`, `kGridEightFrom`, `kGridTwo`, `kGridFour`, `kGridEight`

**What they do.** How far apart the Brush's grid points are, by the tip's diameter:

- a pixel apart below kGridTwoFrom, so a small tip paints exactly as the per-pixel model does;
- then kGridTwo;
- kGridFour from kGridFourFrom;
- and kGridEight from kGridEightFrom.

**How they were chosen.** Measured on the fast strokes:

- below 500 px a pixel apart keeps up;
- at 500 px two apart is back within a few ms of the lift, and at 1000 px four apart, with the look as close as at 4000 px;
- from 3000 px eight apart looks as four apart did at 4000 px, and saves a fifth of the time there.

### `kSharpCells`

**What it does.** A stamp's edge that rises over fewer cells than this is worked out per pixel.

**How it was chosen.** Measured on 2026-11-13 and rechecked on 2026-11-15:

- at 4 the Brush's flecks at its sharp edges stay under 3 levels from its per-pixel model on the reference set;
- 3 lets them to 3.8;
- 5 takes them to 1.3 for 12 to 15 % more exact marks (up to 29 % on the soft Shapes).

The 5th Shape's flecks over paint (3.6 levels at 4000 px, more on other strokes) come from elsewhere: no value from 3 to 5 moves
them.

### `kSkirtWholeSpare`

**What it does.** In px: a band counts as inside a skirt, and inside a stamp's whole outline, only this far within them. The
skirt's share is above none however its table's last entries round (it falls to exactly none only at its reach), and no pixel's
distance, rounded, crosses an edge its band's corners are inside; so every pixel there has its outline raised whole, as markOver
finds pixel by pixel.

**How it was chosen.** 0 to 2 px paint the reference set the same: it costs only the bands it sends to the per-pixel raise.

### `kMostSkirtedBand`

**What it does.** The most stamps over a band whose distances dabMark keeps for skirtAt to take again, on the stack: past it
skirtAt takes them itself. With 2 · DabTip's kMostSkirtNeighbours it also sizes markSkirtedEdges' deep spans, which need 15 or
more (at 12 pixels move).

**How it was chosen.** A dab holds at most stampsPerDabWhenBehind stamps, 10 for the Brush's 5th Shape; 64 leaves room for any
refit of the spacing. The reference set's dabs hold at most 10 band stamps and 16 around; past this room the marks are slower,
not different.

### `kSkirtCutRampCells`

**What it does.** In cells: where a skirt is cut inside the stroke, deep inside a stamp around the dab that isn't one of its
neighbours, the cut is a ramp this wide, centred on the neighbours' outlines, so the grid reads it and no pixel there is worked
out per pixel.

**How it was chosen.** It's the narrowest ramp the grid carries within its margin, kSharpCells, and must stay equal to it:
narrower, the grid misreads it; wider moves more paint for no gain. Tried on stroke 2 at 4000 px (a throwaway trial), all at the
same speed:

| Ramp | 2 cells | 4 cells | 8 cells |
| --- | --- | --- | --- |
| Pixels moved over white | 676 k, by up to 6 levels | 1.11 M, by up to 6 | 1.75 M, by up to 8 |

### `kSharpOutsideCells`

**What it does.** In cells: the band where a stamp's sharp edge is worked out per pixel reaches this far outside it.

**How it was chosen.** Proved on 2026-11-13 at both ends and rechecked on 2026-11-15:

- widening it moves no pixel on the reference set or at full pressure, and none by more than 5 in 65535 at light pressure (the
  Brush's soft Shapes at 500 px);
- at 1 a few move by under half a level;
- at 0, flecks of up to 32 levels.

### `kSmoothRimCells`

**What it does.** A stamp whose outline ramps over at least this many cells, its blur or its eased ramp, changes it smoothly
enough at that scale to read it between grid points: the soft Shapes'. Narrower outlines are worked out per pixel.

**How it was chosen.** Measured on 2026-11-13: from 1 to 16 cells no pixel moves past half a level; above 8 the per-pixel
outlines' work climbs (2.4 times at 16).

### `kSeriesUpTo`, `kSeriesTerms`, `kExpFloor`

**What they do.** expm1 for 0 or less, in plain float steps the same in one lane as in four, so the soft Shapes' read-back can
work out four pixels at once and give each what one at a time would.

- Near 0 it's the series to x^kSeriesTerms / kSeriesTerms!, each term the last times x / n.
- Further out, exp(x) - 1: exp by its power of 2 and Cephes's polynomial on what's left.
- From kExpFloor on, -1.

**How they were chosen.** The soft Shapes' pixels come out with it within 0.01 of an 8-bit level of expm1's. With the series
below 0.15 to 0.35, laneExpm1 stays within 3 float steps and 0.006 of a 16-bit level of expm1; 7 to 12 terms give the same bits
for every float below kSeriesUpTo, 6 don't, and 8 is one past the fewest.

### `kCoverStep`

**What it does.** 1 - e^-density from a table, as stage 1's CoverageTable is: steps of kCoverStep to kCoverTop, read between
them. The Brush's plate takes it at each pixel its mark is worked out at, where expm1 was a fifth of the stroke's time; a run's or
a whole tile's one value keeps expm1.

**How it was chosen.** It's within 1.9e-6 of the exact, a sixteenth of a mask's step; past kCoverTop it changes by under 1.1e-7,
so the last value stands.

## The Brush laid in groups

### `kBrushGroupSpacing`

**What it does.** The Brush laid in groups: its stamps go as far apart as the reference's, as a share of their diameter, by
Shape.

**How it was chosen.** On the C at 200 px and Stabilizer 3:

| Shape | 1st | 2nd | 3rd | 4th | 5th, with Anti-Ripple |
| --- | --- | --- | --- | --- | --- |
| Our stamps | 176 | 360 | 622 | 1008 | 659 |
| The reference's | 175 | 360 | 622 | 1008 | 657 |

With Anti-Ripple off the reference's 5th lays 1398 there, so its spacing is the 5th's times 657 / 1398.

### `kBrushPlateEdgeEnd`, `kBrushPlateEdgeWidth`

**What they do.** In px. On the 5th Shape with Anti-Ripple each group's mask is the dab Brush's mark with its neighbours' skirts,
which lays the reference's straight lines across to their last rows (0.80 levels at 50 and 200 px, pressure 0.34 and 0.6; the
reference's own dab, stamp by stamp, 5.4, its edge falling short of the reference's). It's cut at an edge kBrushPlateEdgeWidth
wide that ends kBrushPlateEdgeEnd past each stamp's radius, over the group's stamps, those kept before it and those it waits for.

**How they were chosen.**

- The reference's click keeps 0.127 of its centre at exactly the radius at 50 and 200 px (this gives 0.141), and its lines lose
  about half the row half a pixel inside the radius, at both sizes.
- Without the cut the skirt reaches about a pixel further, the full-pressure ramp's last row 0.888 against 0.677 (brush/ramp
  3.74 against 1.72).
- Ending 0 and 0.5 px past it: the lines 0.87 and 0.57 levels against 0.65.

### `kBrushPlateEdgeWidthSoftest`

**What it does.** Below Sharpness 50 the plate's edge widens inward, its end kept, to this many px at Sharpness 0, straight with
the rim's share: the reference's lower Sharpness pulls the plate's solid core in and widens its soft edge by as much. Only Water
Color reads it.

**How it was chosen.** Fitted on the reference's lines at 8 / 20 / 165 px and Sharpness 0 / 50 / 100:

- **The edges:** 4.53 -> 2.85 levels with the Marker's shift below. 1.6 / 2.0 / 2.5 / 3.0, with the narrowing above 50 tried
  too, gave 3.77 / 4.52 / 6.84 / 8.89 on the Brush's alone.
- **From 50 up** it stays kBrushPlateEdgeWidth, as fitted. Narrowing it toward Sharpness 100 (0.4 px) made the small sizes too
  hard there (8 px 0.86 against the reference's 0.36), and pushing the end out with size (to bring the reference's faint outer
  row at 165 px) cost the Brush's readings (2.56 -> 2.60).
- **The readings:** the Brush's 47, most at its starting Sharpness 50, don't move; Water Color's, at 0, gain.
- **Water Color's C:** on the reference's Water C its 5th Shape at Sharpness 0 and 35 / 50 / 100 / 200 px fits 1.3 better: 4.60 /
  2.84 / 2.67 / 2.39 levels at 1.6, 4.09 / 2.61 / 2.58 / 2.34 at 1.3. But Water Color starts at Sharpness 0, and its readings
  there went 15 worse, by up to 0.27 (water/stripes-cross, watercolor-two, the ramps), so it stays.
- **Above 50** the reference's edge is a little harder at 100 than at 50 and ours the same, but ours at 50 is already as hard as
  the reference's at 100 (its faint fringe at 35 px 25,580 against 28,497 / 27,179). A harder edge at 100 cost 2.90 -> 3.03 to
  3.36 over the four sizes, and a tail or an edge ending further out at 50 (as the Brush's) brought the fringe count to the
  reference's and the differences up, 3.00 -> 3.01 to 3.90.

### `kBrushPlateEndBySharpness`, `kBrushPlateWidthBySharpness`, `kBrushPlateTailKnee`, `kBrushPlateTailBySharpness`, `kBrushPlatePullIn`, `kBrushPlateSmallFrom`, `kBrushPlateSmallTo`

**What they do.** The Brush's plate edge by Sharpness. The reference lays a wider line at Sharpness 100 than at 50 and a softer,
longer edge toward 0:

- its edge ends kBrushPlateEndBySharpness px past the radius;
- its straight part is kBrushPlateWidthBySharpness px wide;
- below kBrushPlateTailKnee of whole it falls to none over kBrushPlateTailBySharpness px in place of its straight line, a faint
  tail (the earlier edge had none: the C's faint fringe was half the reference's).

They're straight between the three Sharpnesses. Stamps under kBrushPlateSmallTo px in radius have it kBrushPlatePullIn px further
in, straight from none there to all of it at kBrushPlateSmallFrom: on the C at 20 px the reference's line is no wider than the
earlier edge's, while from 35 px up it's 0.25 to 0.3 px wider a side at Sharpness 0 and 100; its lines at 8 and 20 px agree.

**How they were chosen.** Fitted on the reference's C (20 to 400 px, Sharpness 0 / 50 / 100, pen pressure as recorded) and its
straight lines (8 / 20 / 165 px at pressure 0.8) together. Levels on average from the reference's, before -> after:

| Measure | Before -> after |
| --- | --- |
| The C's 18 cases | 2.89 -> 1.38 |
| The C at 20 px | 5.24 -> 3.29 |
| The C at 35 px | 4.65 -> 1.48 |
| The C at 400 px | 0.97 -> 0.81 |
| The lines' 13 rows | 2.85 -> 2.16 |

- 0.28 / 0.20 / 0.35 px with tails of 1.0 / 0.6 / 0.4 and no pull-in fitted the C from 35 px up best (0.99) but took its 20 px
  to 9.78 and the lines to 6.06.
- At Sharpness 50, the Brush's start, the C chose. 0.17 px with a tail of 0.5 gave the C at 35 / 50 / 100 px 1.78 / 1.27 / 0.87
  against 1.22 / 0.92 / 0.80, its faint fringe at 35 px 3,645 against 4,251 (the reference's 6,071), but the 165 px line's last
  rows 1.26 against 3.62, that line being 0.17 px a side wider than the reference's (its integral across). Pulling the end in
  0.12 px from 50 to 75 px radius won the line back (0.58) but cost the C at 200 px (0.75 -> 0.90).
- Water Color keeps the earlier edge: with this one its 34 readings went 4.29 -> 4.52 and its lines' last rows, already past the
  reference's, further out.

### `kBrushDabBlurBySharpness`, `kBrushDabHalfAt`, `kBrushDabEdgeWidth`, `kBrushDabBlurShift`

**What they do.** The Brush's 1st to 4th Shapes at small sizes. The reference's dab edge is about as wide as ours, a share of the
radius, with a fixed blur added as a blur adds, sqrt(w^2 + b^2), b kBrushDabBlurBySharpness px (read off the C's edge widths at 35
and 50 px, the same for every Shape within 0.2 px). So a dab is:

- read about its half point (kBrushDabHalfAt of the radius), stretched to that width;
- its edge kBrushDabEdgeWidth of the radius wide (the C's 0.8 to 0.2 span at 35 px over the radius);
- and moved out by kBrushDabBlurShift times what the blur widened it, which puts its line's half-covered row back where the
  reference's is.

**How they were chosen.** On the C at 35 and 50 px, Sharpness 0 / 50 / 100, levels from the reference's:

| Shape | 1st | 2nd | 3rd | 4th (with 100 and 400 px) |
| --- | --- | --- | --- | --- |
| Before -> after | 1.64 -> 0.94 | 1.52 -> 0.96 | 1.80 -> 1.16 | 1.68 -> 1.38 |

A straight added width (w + b) fitted the 4th at 35 px but softened the 1st and 2nd past the reference's.

### `kBrushGroupShareScale`, `kBrushGroupBlendingCurve`

**What they do.** The Brush laid in groups mixes in the reference's order:

1. its pickup;
2. the brush colour mixed into it by its share;
3. what it carries moving toward that mix by the carry step;
4. and it lays what it carries.

The share is kBrushGroupShareScale times the dab Brush's fade in above Blur Pressure (colourFadeIn), with Blending's curve to
kBrushGroupBlendingCurve in place of kBlendingCurve, so Blending 50 % lays 0.20 of Blending 0's brush colour where the dab Brush
lays 0.33.

**How they were chosen.** Fitted where only the share and the pickup act: the reference's quick line over the field on the 5th
Shape at Persistence 0 and at Blending 0, as it is and slowed six times, within 2.07 levels on average.

| Scale / curve | 1.6 / 2.2 | 1.7 / 2.2 | 1.8 / 2.3 | 1.7 / 2.5 | The dab Brush's 1 / 1.6 |
| --- | --- | --- | --- | --- | --- |
| Levels | 2.24 | 2.39 | 3.24 | 3.30 | 13.19 |

### `kBrushCarryStepPower`

**What it does.** The carry step: one stamp keeps 1 - (1 - Persistence) to this power of what it carried (0.82 at Persistence
50 %), a group of n stamps that to the n, as if each had stepped; the first group takes its mix as it is.

The dab Brush's carry eases in over the first stamps (kSettleStamps) and lets go sooner the firmer the pressure
(kBrushFirmLetGo); the reference's step depends on Persistence and the group's count alone, so the groups take neither.

**How it was chosen.** Fitted with the share above on the reference's pair of strokes at the starting settings: 2.74 levels on
average, all six of those quick lines 2.00.

| Power | 1 | 2 | 2.75 | 3 | 5 |
| --- | --- | --- | --- | --- | --- |
| Levels | 4.67 | 3.25 | 2.97 | 3.33 | 16.84 |

### `kBrushGroupFollow`

**What it does.** Laid in groups, the Brush and Water Color group their stamps as the reference's, as its workings were read:

- An event that lays no stamp doesn't count.
- The groups' size follows the average of the stamps recent events brought, by kBrushGroupFollow an event, but moves only when
  that average is more than a whole stamp from it, then to the nearest, starting at one.
- On the 5th Shape with Anti-Ripple the last stamps wait as the plate's look-ahead (skirtNeighbours), so stamps pool across
  events, and what's beyond goes out in groups of the size, the last smaller, the size growing by one a group while more wait.
- The end lays the rest as one group.

**How it was chosen.** Fitted on the reference's group counts: the C at 50 / 200 / 689 / 1500 / 4000 px on the 5th Shape and at
200 px on the 1st to 4th, for both tools, and the over-paint reading's quick line as it is and slowed.

- The groups are 2.0 % from the reference's on average (rounded down as before, 7.6 %).
- 0.15 / 0.35 / 0.5 gave 9.1 / 4.0 / 5.3 % before the remainder, 4.5 / 3.3 / 5.2 % with it.
- Water's quick line: 59 groups (21 single, 23 of 7) against 63 (23, 24); the C at 1500 px 56 against 53 (the Brush 57 against
  57).
- The look-ahead is the plate's own skirtNeighbours (kBrushSkirtNeighbours, 3), not fitted for the groups: on the same counts 2 /
  4 stamps gave 5.1 / 4.7 % against 3's 4.8 % before the size was updated ahead of the event's stamps, and 4 gave 3.1 % against
  3's 3.0 % after.

### `kGroupsAheadMostPixels`

**What it does.** A group's mask reads only its stamps, never the layer, so the groups an event brings are all cut before any
lays, and their masks are worked out together: every tile of every group is a job of one run of the workers. Each group then
picks up and lays in turn, as before. A batch takes the event's groups in order while their areas (width times height) come to at
most kGroupsAheadMostPixels, 256 K px, and always at least one. A group alone works out its mask with its pickup, as it always
has. The pixels are the same whatever the cap and however many workers there are: the masks are the same numbers, worked out
earlier.

**Why there is a cap.** Each pixel of a mask worked out ahead holds 4 bytes until its group lays, and the event's first group
shows later by the time the rest of its batch takes. A large group keeps the workers busy by itself, and worked out ahead its mask
is read again by its pickup in a run of its own, so batching it costs more than it saves.

**How it was chosen.** Per event on the recorded stroke crossing 15000 px:

| Brush | Groups an event | Area an event, median | Largest |
| --- | --- | --- | --- |
| 20 px | 57.6 | 58 K px | 119 K px |
| 50 px | 15.6 | 109 K px | 229 K px |
| 150 px | 5.6 | 325 K px | 685 K px |
| 500 px | 2.0 | 1.15 M px | 2.5 M px |

256 K px takes the whole of every event up to 50 px, 150 px events in two or three batches, and leaves alone a group of 500 px and
up. Caps timed against each other in turns, on the recorded stroke, as time behind the pen (median, 2 or 3 pairs):

| | 1 M px | 256 K px |
| --- | --- | --- |
| Brush 150 px, 4 threads | 6.8 ms | 6.5 ms |
| Brush 150 px, 16 threads | 4.2 ms | 4.6 ms |
| Water Color 150 px, 16 threads | 6.8 ms | 7.2 ms |
| Brush 500 px, 4 threads | 1084 ms | 1083 ms |
| Brush 500 px, 16 threads | 8.6 ms | 19.8 ms |

4 M px against 1 M px: the Brush at 500 px 1116 against 1120 ms on 4 threads, 11.6 against 8.3 ms on 16. And the brush-pixel
grid cases at 600 px on 4 cores (`--time`, median of 6, in turns):

| | No batches | 1 M px | 256 K px | One group a batch |
| --- | --- | --- | --- | --- |
| Brush with Paper Grain | 294 ms | 307 ms | 294 ms | 295 ms |
| Water Color with Paper Grain | 551 ms | 628 ms | 566 ms | 584 ms |

The Brush at 500 px on 16 threads spreads widely: without the batches it was 9 to 58 ms behind across runs, and 256 K px against
no batches came to 7.5 against 12.0 ms. So 1 M px is better in no case beyond that spread, and slower than no batches at 600 px on
4 cores; 256 K px is slower than no batches in no case timed, so it's taken.

### `kBrushGroupFullFrom`, `kBrushGroupLeastShare`

**What they do.** No group, the end's flush included, holds more than the Shape's most, and its smallest stamp shrinks that toward
kBrushGroupLeastShare of it below kBrushGroupFullFrom px across, straight: the workings' "below a few tens of pixels it falls
toward about half". The half is the workings'.

**How they were chosen.** The size was fitted on the same group counts; the largest that keeps 2.0 % is taken:

| Size | 20 px | 25 px | 30 px | 40 px | 60 px |
| --- | --- | --- | --- | --- | --- |
| From the reference's | 2.0 % | 2.0 % | 2.0 % | 2.8 % | 6.6 % |

Without the limit, 1.9 %, but the quick lines' end went out as one group of 12 or 13 stamps; with it none holds more than 8, as
the reference's.

## Water Color laid in groups

### `kWaterPickUpReachSmall`, `kWaterPickUpSmallRadius`, `kWaterPickUpLargeRadius`

**What they do.** Water Color's pickup also counts the bare paper beside and ahead of its mask, out to this many of its stamps'
radii, as nothing, as the reference's workings were read: so a firm line settles short of full, more so the larger the share of
fresh bare paper a group sees. Only bare paper past the mask counts, so over a field nothing changes (the over-paint reading 1.62
either way). Below a nominal radius of kWaterPickUpLargeRadius it takes kWaterPickUpReachSmall, from kWaterPickUpSmallRadius,
straight between.

**How they were chosen.**

- **The reach:** lines at pressure 0.6 / 0.9, 50 / 200 px, and the 36 Water readings:

  | Reach | Without | 1.15 | 1.2 | 1.25 |
  | --- | --- | --- | --- | --- |
  | The lines (levels) | 2.65 | 1.93 | 1.96 | 2.50 |
  | The 36 Water readings | 5.07 | 4.63 | 4.58 | 4.79 |

  At 1.2 the 5th Shape gives 0.337 / 0.772 / 0.392 / 0.819 against 0.337 / 0.771 / 0.392 / 0.832. Counting what's past the mask
  whatever it holds, the over-paint reading went to 3.21.
- **By Shape, 1st to 5th:** on the 3rd and 4th, 1.5. The reference's C (35 to 200 px, starting settings, pen pressure as
  recorded) lays those Shapes 4 % and 2 to 3 % lighter than ours did all across the line, the 2nd Shape 4 %, the 1st and 5th
  3 %. Its quick line at 200 px (the quick-line readings) lays the 3rd 6 % and the 4th 13 % lighter, the 2nd as ours and the 1st
  13 % darker.
- **The 3rd and 4th Shapes:** counting more bare paper lightens only where the line meets bare paper, so the readings over paint
  don't move. No other reading moves:

  | Reach | 1.4 | 1.5 | 1.6 | 2.0 | Before |
  | --- | --- | --- | --- | --- | --- |
  | The C, 3rd Shape (levels) | 2.52 | 2.07 | 1.80 | 1.75 | 3.81 |
  | The C, 4th Shape | 2.20 | 2.38 | 2.68 | 3.36 | 3.20 |
  | The quick-line reading, 3rd Shape | 1.16 | 1.18 | 2.79 | 5.23 | 6.61 |
  | The quick-line reading, 4th Shape | 9.51 | 7.14 | 5.83 | 3.69 | 16.11 |

- **The other Shapes stay 1.2.** The 2nd Shape gains on the C only from 1.6 (3.35 -> 2.57), where its quick-line reading goes
  1.42 -> 4.29; the 1st's dab reaches past 1.4 radii, so it doesn't move; on the 5th, 1.4 cost the readings on its lines and
  ramps (4.32 -> 5.61).
- **Small radii:** at 35 px the reference's 4th Shape lays as ours did (one scale fitting it 0.998, against 0.965 to 0.981 from
  50 px), and 1.5 took it from 3.67 to 4.66 levels.

### `kWaterDilutionPower`, `kWaterNearOpaque`, `kWaterShareScale`, `kWaterBlendingCurve`, `kWaterFadePower`, `kWaterThickShare`

**What they do.** Water Color laid in groups mixes in the reference's order, as its workings were read:

1. its pickup over the mask, bare pixels as nothing (as the brush colour at Dilution 0);
2. Dilution moves that toward a stand-in, its own colour made opaque where it holds any paint (kWaterNearOpaque), else the brush
   colour, by (1 - Dilution) to kWaterDilutionPower;
3. the brush colour goes in at that opacity by its share, kWaterShareScale times (1 - Blending) to kWaterBlendingCurve times the
   pressure past Blur Pressure to kWaterFadePower, less over thick paint, by up to kWaterThickShare times what it picked up's
   opacity times Blending;
4. what it carries steps toward that by the Brush's carry step;
5. and each pixel moves toward the blur of what's there (kWaterMeltRadii) moved toward what it carries by the pressure past Blur
   Pressure, by the group's mask.

**How they were chosen.**

- **kWaterDilutionPower:** on bare paper a click carries (1 - Dilution)^1.43 = 0.60 at the starting 30 %, and its stamp makes up
  the rest of the reference's click (kWaterStampShare). The 1st Shape's click (0.571 of the Brush's, whose centre is 0.955) needs
  at least 0.55 of it. Lines at pressure 0.6 / 0.9, 50 / 200 px: 3.70 levels; at power 1 (0.70) 6.15, its line at 0.9 building
  too far (0.847 against 0.771 at 50 px). (Fitted with the carry counted as the group's count to 0.5 and its size rounded to the
  nearest; with the Brush's, below, 3.49.)
- **kWaterNearOpaque:** what it picks up counts as its own colour made opaque from this opacity, so its colour carried off the
  field onto bare paper stays that colour, as the reference's C and drag-out do:

  | Opacity | 0.99 | 0.5 | 0.2 | 0.05 |
  | --- | --- | --- | --- | --- |
  | The 36 Water readings | 11.02 | 9.56 | 9.12 | 9.08 |

  c5-watercolor-200-plain 33.7 -> 11.8, drag-out 19.0 -> 9.9.
- **kWaterShareScale, kWaterBlendingCurve, kWaterFadePower:** fitted on the reference's quick line over the field on the 5th
  Shape at its starting settings, Blending 0, Persistence 0 and Dilution 0, as it is and slowed six times (the over-paint
  reading): 1.92 levels on average (the build before, 4.21).
  - The fade-in makes the share rise with pressure, as the reference's ramps over the field do:

    | Fade power (scale) | 0 (0.64) | 1 (1.067) | 1.3 | 1.5 (1.377) | 2 (1.778) |
    | --- | --- | --- | --- | --- | --- |
    | The over-paint reading | 2.00 | 1.84 | 1.92 | 1.97 | 2.08 |
    | The readings | 6.72 | 5.24 | 5.04 | 5.14 | 5.72 |

  - The scale and curve at power 0:

    | Scale / curve | 0.6 / 2.4 | 0.6 / 2.8 | 0.68 / 3.2 | 0.76 / 3.2 | 0.64 / 3.0 |
    | --- | --- | --- | --- | --- | --- |
    | Levels | 2.76 | 2.19 | 2.40 | 4.65 | 2.00 |

  - Blending without pressure, or falling with it, was worse (the over-paint reading 4.56 and 14.5 at their best).
  - These were fitted with the carry counted as the group's count to 0.5 and the group's size rounded to the nearest; with the
    Brush's rules for both, the reference's own, the over-paint reading is 1.57 and the readings 5.09.
- **kWaterThickShare:** the reference's "by up to half"; not fitted.
