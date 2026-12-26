# RebuiltStroke.cpp: each tool's tip

The named values in `src/core/stroke/RebuiltStroke.cpp`: what they are, what they do, and how they were chosen. The values
themselves are in the code.

> **Terms:** "the reference" is the painting program Doodlebold's brushes are fitted to; "levels" are 8-bit levels of 255
> unless an entry says otherwise. See the [index](README.md#terms).

## Edges through the paper

### `kSoftEdgeBlend`

**What it does.** The 1st to 4th Shapes' blend through the paper: how far each goes from the hard edge's thinning to the soft
edge's tops, and the bar for its hard part, times the soft bar. The 3rd, with no reading, lies between the 2nd and 4th. The 1st
is the soft edge's alone; the 5th has none.

**How it was chosen.** Fitted to the 2nd and 4th Shapes' soft-ramp readings' measure, the untextured stroke's pixels:

- **2nd:** 10.62 levels of 8 bits off (limit 11.65). Weights 0.35 and 0.45: 10.70 and 10.78. Depth 1.75: 10.63. The 2nd's
  softness against the 1st's, 0.54, with 1.5: 12.08.
- **4th:** 12.82 (limit 10.57). 0.17, its softness's: 13.21. 0.05: 13.19.

## Brush

### `kBrushFullStamp`, `kBrushSkirtNeighbours`

**What they do.** The Brush's 5th Shape lays one rule's stamps, as the reference's readings show them:

- A full stamp lays kBrushFullStamp, whole to its outline.
- Past its outline it lays a skirt (StampTip.cpp), shown only inside the outlines of the kBrushSkirtNeighbours stamps before and
  after it on the path.
- Below full pressure and Density its line has the tone it had.
- A pen's stroke lays its first stamp twice, and a click is one stamp.

**How they were chosen.** The count was fitted to the long line's side: the long line is within half a level from 3 px in; in a
model of the rule, 2 and 4 are 7 and 2.5 off.

## Pencil

### `kPencilDabStrength`

**What it does.** The Pencil's dab on the 1st to 4th Shapes, the reference's: each stamp is its dab, the profile in its paint
(profilePaint). A click is that one stamp as it is.

**How it was chosen.**

- **Strength:** at full pressure and Density, the reference's click there, the same at 50 and 200 px (243.4, 144.1, 88.6 and
  56.2 at the centre).
- **Spacing,** in nominal diameters: fitted to the reference's straight lines at full pressure, 200 px. The firmer the Shape, the
  closer.

## Water Color

### `kWaterMeltFirmPower`

**What it does.** Below full pressure Water Color's melt softens the stroke's own paint with what's under, so its passes settle
toward a ceiling short of full and a circle falls toward its side. The melt is times (1 - firmness) to this power.

**How it was chosen.** Fitted to:

- the reference's pen circle at 0.8: 226 at its centre falling to 158 near its edge (220 to 166);
- with the line gone over 1 to 6 times at 0.6 and 0.8 following: 81, 120, 141, 152, 164 and 162, 204, 220, 229, 235 (83, 120,
  139, 150, 161 and 166, 204, 219, 226, 232).

### `kWaterPenReach`

**What it does.** Each stamp picks up on its own, under its pen sample's last stamp, where the pen is, but no further ahead than
this many of its diameters. So a stroke whose samples fall far apart for its size lays a lighter line, and up to two stamps a
sample changes nothing, as the reference's.

**How it was chosen.** Fitted to the reference's 200 px line with samples 1 to 200 px apart, 0.1 to 20 stamps a sample:

- settling at 221.7 up to two, then 218.2, 211.3, 197.8 and 188.6 (221.7 to 221.6, then 217.8, 214.2, 207.3, 195.5, 189.8;
  192.5 and 182.9 at 0.4, 170.1 with no limit);
- with the full-pressure line at 1000 px following: 221 212 200 195 196 (223 217 209 199 195).

## Marker

### `kMarkerShareLag`

**What it does.** The Marker, fitted to the reference's. The entry covers:

- the stamps over which its brush colour's share follows the touch (`kMarkerBlendingByTouch`), counted as Persistence counts them:
  it rises at once and falls over these 40, so a falling end keeps its colour (20 until round 6);
- and the density share below which a light touch lays nothing, and the scale it fades in over.

Its share once followed its dabs' ceiling to a power (`kMarkerShareByCeiling`, 1.25, last for the transparent colour), and it kept
what it carried over `kMarkerPersistenceStamps` (8) stamps, last read by the transparent colour too. The touch and `kMarkerLetGo`
replaced them.

### `kMarkerBlendingByTouch`

**What it does.** The Marker painting a colour has its Blending not follow pressure. With Blending pressure on, a lighter touch counts
as a higher Blending instead: what Blending leaves, 1 − Blending, is times the pressure's response (with Blending sensitivity,
`pressureResponse`) to this power, and the colour's share is what's left through the Marker's Blending curve (`kMarkerBlendingCurve`).
So a lighter touch keeps more of what's under it, and Blending sensitivity sets how light a touch counts. With Blending pressure off,
pressure leaves its colour alone. Full pressure is untouched. The share follows the touch over kMarkerShareLag stamps, rising at once,
so a falling end keeps its colour. The transparent colour takes it too (below, "How the Marker lays paint").

**Why.** It replaces the colour's share following the dabs' ceiling to a power (`kMarkerColourShareByCeiling`, 0.75, fitted at
Blending 75 only).

- **Below Blending 60 the ceiling left a light touch far too much colour.** At Blending 0 the reference's light line ends at blue 105,
  and the ceiling's at 117.
- **The ceiling comes from Density's pressure,** so Density sensitivity and Min Density moved the colour, which the reference's barely
  follows (Density sensitivity 50 / 100 / 150 at Blending 75: the reference's 20 / 22 / 23 at x 5000, the ceiling's 14 / 23 / 30). It
  read no Blending sensitivity at all, which changes the reference's colour a lot.

**How it was chosen.** The reference's light line with Blending pressure on lands where its line without Blending pressure lands at a
higher Blending: (1 − Blending) times about 0.47 at pressure 0.3, at every Blending from 0 to 75. With Blending sensitivity, 0.3 is
replaced by the pressure's response, and the same power holds.

- **Readings:** the reference's Marker at a painter's own settings on a blot map. The full and 0.3 lines at Blending 0 to 95, with
  Blending pressure on and off, over black and grey. The 16 lines at Blending sensitivity 0 / 50 / 150 / 200 (Blending 75 and 50, full
  and 0.3). The light line with Density pressure off and with Min Density 0 and 100.
- **The power, first fitted:** the one closest on the lines with Blending pressure on, at Blending 0 to 95. Each cell is levels off
  over black / % off over grey, 180 readings each:

  | Power | 0.55 | 0.57 | 0.6 | 0.64 | 0.75 | the ceiling to 0.75 |
  | --- | --- | --- | --- | --- | --- | --- |
  | Off | 195 / 131 | **162 / 113** | 173 / 119 | 252 / 174 | 520 / 354 | 484 / 333 |

- **Now 0.62:** fitted again with the Marker's Blending curve once `kMarkerLetGo` came in (`kMarkerBlendingCurve`), on all 400
  readings: 0.57 gave 238 / 163 there, 0.62 198 / 141, 0.67 338 / 234. The figures below are 0.57's, before that refit.
- **The light line over black, blue at x 1000 to 5000** (the reference's | the ceiling's | 0.57):

  | Blending | The reference's | The ceiling's | 0.57 |
  | --- | --- | --- | --- |
  | 0 | 57 / 90 / 101 / 104 / 105 | 87 / 111 / 116 / 117 / 117 | 65 / 96 / 103 / 105 / 105 |
  | 25 | 38 / 66 / 77 / 82 / 83 | 58 / 83 / 91 / 93 / 94 | 41 / 68 / 77 / 80 / 81 |
  | 50 | 21 / 39 / 49 / 53 / 55 | 29 / 47 / 55 / 58 / 59 | 23 / 41 / 48 / 52 / 53 |
  | 75 | 7 / 14 / 19 / 21 / 22 | 10 / 17 / 21 / 22 / 23 | 9 / 16 / 19 / 21 / 22 |

- **Blending sensitivity, the 16 lines:** 119 levels off with 0.57, 114 with 0.62 and the refitted curve, 865 with the ceiling. At
  Blending 75, the light line at sensitivity 0 / 200 ends at blue 1 / 37 against the reference's 2 / 40.
- **Density, the light line at Blending 75:**
  - with Density pressure off, 23 at x 5000 against the reference's 25 (the ceiling's 56);
  - with Min Density 0, 21 against 20 (the ceiling's 11).
- **The lift (`kMarkerKeepPerStamp`) holds:** at Blending 75 the slow fall and the dip end within a level of the ceiling's lines (slow
  fall 38 against 39, the reference's 34; dip 56, all three).
- **Tried also:** keeping the ceiling and fitting its power by Blending, straight from 1.0 at Blending 0 to 0.75 at 75. That gave
  214 / 151, and followed Density settings and not Blending sensitivity.

### `kMarkerEdgeShift`

**How the Marker lays paint.**

- A Marker pixel's opacity is the most of what's there and each stamp's ceiling over it, so neither its crossings nor passes of
  its colour at the same pressure build up, and it never lightens what it laid.
- Where pressure falls, its coverage follows it smoothly, stamp by stamp, so its ends fade out softly.
- Its Blending doesn't follow pressure: with Blending pressure on a lighter touch counts as a higher Blending
  (`kMarkerBlendingByTouch`), and the share follows that touch over kMarkerShareLag stamps, so as pressure rises or falls the share
  comes behind it. The stabilizer's catch-up at a lift counts by the distance it covers (`kMarkerKeepPerStamp`), so the
  lift keeps the body's colour.
  - Over black, 12 recorded strokes: the brightest of the last 200 px against the stroke 350 to 550 px back is up to 5 levels in
    the reference's (2.2 on average) and up to 4 in ours (2.0).
  - It was up to 28 (7.8) before the lift fix, and up to 6 (2.9) with it.
- It lets go of what it carries by Persistence (`kMarkerLetGo`), and picks up from kMarkerPickUpAcross places across, so fine
  detail doesn't alias.
- **Painting the transparent colour** it carries as it does a colour, and takes what it picks up with its transparency (its Dilution
  is 0, at which other tools count picked-up paint as opaque). So what it has cleared is picked up again, and its clearing builds up
  along the stroke as its colour does. With Blending pressure on, a light touch clears less, as for a colour. That is the reference's.
  Over opaque grey at Blending 50, its full line's alpha at x 1000 to 5000 is 180 / 130 / 110 / 102 / 99, against the reference's
  175 / 118 / 92 / 81 / 75. It used to stay at 189 from the first dab on. The light line (0.3) is 229 / 208 / 201 / 199 / 198,
  against 233 / 221 / 220 / 219 / 219.
  - It used to go through the Brush's carry, with Blending following pressure and its share following its dabs' ceiling. At Blending
    75 that cleared more at light pressure than at full, the other way from the reference's.
  - On the reference's 12 lines (Blending 25 / 50 / 75, full and 0.3, over grey and over a red | yellow edge), alpha is 750 levels off,
    where it was 2192. Red's share dragged onto the yellow is 561 % off, where it was 580.
  - **What's left:** the full lines' clearing levels off too early, the light lines clear a little too much, and the full lines let
    go of the red they drag a little soon.
- Its edge is the Brush's, set in by the Pencil's inset. In the transparent colour it melts what it crosses, in colour only, so empty
  canvas nearby doesn't thin paint. In a colour of its own it melts nothing, laid by events or pixel by pixel (a blot map or a brush
  shape): with no Dilution it carries opaque paint, whose colour a pixel takes wherever it lays, so its melt never showed. A tap lays
  nothing, a click that never moves one stamp.
- Where its strength changes, stamps go in between so it changes in steps of kMarkerFadeStep. A stamp lighter than the stroke's
  firmest mixes its paint in, and changes the colour it lays, only by its share of the firmest, so a fading end keeps the body's
  colour.

**What it does.** In px: the Marker's outline sits this far inside where the Brush's edge would put it.

**How it was chosen.** Fitted on the reference's 165 px line at Sharpness 0 / 50 / 100:

- the last two rows 0.64 / 0.22 -> 0.56 / 0.00, against 0.56 / 0.02 at 50;
- the edge 1.11 -> 0.42 levels;
- -0.3 / -0.8 gave 0.52 / 1.01;
- the 35 Marker readings 6.79 -> 6.29.

## Blur

### `kBlurGrow`

**What it does.** Blur, fitted to the reference's. The entry covers:

- the reach as a share of the radius at Blur Width 100 %, 4 px at the starting values;
- the passes of a box each way it's as wide as, a Gaussian of 4.5 px, and how much further it reaches at full pressure;
- the pressure share's power, and the Density's, for how much of the blur is laid;
- and the bell across the stroke, a share of the radius, on stamps kBlurGrow times as wide.

## Eraser

### `kEraserFifthFullAt`

**What it does.** On the 5th Shape, where the Eraser takes the Pencil's coverage, it counts this share of the merge's full point
as full, so one stroke at full pressure through full paint leaves nothing in its middle, as chosen. It takes about 3 % more below
that: a click 76.1 of 255 against 73.8, the rims 2 to 4 levels more.

**How it was chosen.**

- The line's middle reaches about 0.976 of the full point, which left 5.9 of 255.
- 0.98 leaves 0.9; 0.975 clears it only just.
- 0.97 was tried and kept, with room for a middle a little thinner.
