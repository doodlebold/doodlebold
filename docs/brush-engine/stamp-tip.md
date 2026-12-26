# StampTip.cpp: stamps

The named values in `src/core/stroke/StampTip.cpp`: what they are, what they do, and how they were chosen. The values themselves
are in the code.

> **Terms:** "the reference" is the painting program Doodlebold's brushes are fitted to; "levels" are 8-bit levels of 255
> unless an entry says otherwise. See the [index](README.md#terms).

## Taps and reach

### `kLongestTap`

**What it does.** In px: a pen that travels less than this has tapped, and no stamp is laid before it. Only the Pencil's tip
reads it, as every other tip walks its taps.

**How it was chosen.** Fitted to the reference's taps and dots. Every value from 0.85 to 2 draws a 2 px touch as the reference's
dash and keeps the resting taps as they were; 1.5 is the middle.

| Size | 1 | 2 | 4 |
| --- | --- | --- | --- |
| RMS levels, 0.85 to 2 | 4.3 | 5.4 | 13.8 |
| RMS levels, at 3 | 16.5 | 27.2 | 34.4 |

### `kReachSpare`

**What it does.** In px: a cell passed as out of a stamp's reach is this much further than its reach, as the band test's spare.

**How it was chosen.** The least tried that paints the same:

- 0.5 moves the Pencil's, Eraser's and Clone Stamp's grid (from 500 px) by 1 in 65535 at any lot;
- 0 moves the 1500 px Pencil's last bits when samples go one or nine at a time;
- 2 paints the same.

### `kClosestFadeStep`

**What it does.** In px: where a stroke's strength changes by more than `StampTip::fadeStep` from one stamp to the next, stamps go in
between, and they never go closer than this, which bounds how many a steep fade adds. Only the Marker's tip sets a `fadeStep`
(`kMarkerFadeStep` in `RoundTip.cpp`).

**How it was chosen.** Not recorded.

## The Pixel Art Pen's whole-pixel widths

The Pixel Art Pen's width is the size in whole pixels, never under one, times the pressure's share, to the nearest whole pixel,
halves up (`StampTip::wholePixels`). With its size pressure off the share is 1, so it is the size in whole pixels at any pressure.
With it on, Min Size and the Size sensitivity come in through that share, as on the other pens, and a width of 0 lays nothing, not
even the pixel under the pen. The Stabilizer smooths the pen's place but then leaves its pressure as given
(`StrokeSmoother::Ends::pressureAsGiven`), so a tap is as wide as the pen pressed.

### `kToPixelCentre`

**What it does.** In px: each stamp of a whole-pixel width is centred on the pixel under the pen, this far in from its top left
corner, wherever in that pixel the pen is. So the tip at each width is the same whole pixels anywhere: 3 px is 3 × 3 with the pen on
a pixel's corner too, where a disc centred on the pen would be 2 × 2.

**How it was chosen.** Half a pixel is a pixel's centre. On the reference's diagonal ramp, the one stroke off the pixel grid, centring
on the pen left the line thinner than the reference's (at 20 px 52 pixels only ours and 365 only the reference's), centring on the pixel
under it a little fuller (187 and 76); at 8 px 63 / 268 against 217 / 38. Neither matches it; this one keeps every tip whole.

### `kEvenWidthShift`

**What it does.** In px: a stamp of an even whole-pixel width sits this far right of the pixel's centre and this far down, on its
corner, so it covers its own width of whole pixels across, as an odd width does centred: 8 px is 8 × 8 with its corners cut, 52
pixels, not 9 wide.

**How it was chosen.** Half a pixel is what puts an even disc on a corner. Right and down is the reference's: on its horizontal ramp
each odd-to-even step adds a row below, and its even taps' boxes reach a pixel further right and down than up and left. With it, the
reference's ramp strokes at 1, 3, 8 and 20 px, and 20 px at Min Size 50, step at the same pressures to within 0.002, and its taps at
8 and 20 px are the same pixels. With the size pressure off, until 2026-12-16 every disc was centred on the pen with nothing of
this, so on a line through pixel centres 8 px was 9 wide with dotted outer rows; now it is 8 wide, as the reference's.

## Skirts

### `kSkirtWidth`

**What it does.** A stamp's skirt (StampTip::skirtNeighbours): a Gaussian of kSkirtWidth of its step past the radius, less what
it has left at kSkirtReach steps, where it ends.

**How it was chosen.** Fitted to the reference's three stamps 30 px apart at 600 px, whose skirts make its rims: within 0.02 of a
stamp's density all along both rims, at most.

- **Why a Gaussian:** it's one number to fit, our own form rather than the reading's table, and flat where it starts, so the
  whole stamp and its skirt meet without a crease.
- **The reading's table itself,** read between its points, fits within 0.015.
- **A smoothstep** falling over 1.8 steps falls too slowly near the outline: 0.97 and 0.74 at 0.2 and 0.6 steps, the reading's
  0.92 and 0.58.

## Reading a cell between its points

Three tests decide whether a cell is read between its points or worked out per pixel. All three were measured on 2026-11-13 and
rechecked on 2026-11-15.

### `kStampSmoothRange`

**What it does.** A cell is read between its points where its middle pixel's coverage, before the stroke's opacity, differs from
the reading there by no more than this: an 8-bit level.

**How it was chosen.**

- Half a level cuts the Pencil's, Eraser's and Clone Stamp's flecks past a level by three quarters for 1 to 2.5 % more per-pixel
  work, still to be weighed.
- 2 to 8 levels let larger ones through.

### `kStampShapeSpread`

**What it does.** A cell the outline crosses is read between its points only where the outline's share differs between them by
no more than this: a blurred outline's, as the Clone Stamp's softest Shape has, not a hard one's, which turns within a cell.

**How it was chosen.**

- On the 5th Shape, from 1/64 to 1/4, the flecks move little at no measurable work, 1/64 trimming the Pencil's few past 2
  levels.
- On the soft Shapes it sets the work: 1/64 about doubles the cells worked out per pixel and 1/4 halves them, with the look within
  a level of the per-pixel model either way. Still to be weighed.

### `kStampSpreadCap`

**What it does.** Nor is a cell read between its points where its points' coverage differs by more than this, 16 8-bit levels: a
smooth ramp stays read between them, but a step near a corner, a quarter of itself at the middle, goes per pixel.

**How it was chosen.**

- 16 catches few cells the other two tests don't, but among them, on the 5th Shape from 1000 px, flecks of up to 14 levels that
  32 lets through.
- 8 holds the Eraser's and Pencil's worst flecks to 3.6 levels for 0.1 to 3 % more work over the reference set and up to 22 % on
  the 5th Shape at 1000 px, still to be weighed.

## Bristle hairs

### `kLeastHairCellPx`

**What it does.** Each bristle stamp files its hairs under the cells of a grid by where each can reach (`hairCellsOf`), so a pixel
tests only the hairs of its own cell in place of every hair of the map. It changes no pixel: a hair left out is one whose box test
would have failed, and the hairs tested keep their order. A cell is as wide as a hair's reach across (its radius and the half pixel
of antialiasing, both sides), and never narrower than this, in px. Thin hairs would otherwise make thousands of cells a stamp, all
filed on the stroke's own thread.

**How it was chosen.** Timed on the big canvas bench, a Brush with Round Bristle (70 hairs, Strength 61), the recorded quick
scribble crossing a fitted 15000 px canvas, 16 threads; ink median behind the pen, ms, a run each, and what filing cost on the
stroke's own thread. At 150 px:

| Least cell | 4 px | 8 px | 16 px |
| --- | --- | --- | --- |
| Hair 1 | 12 / 15 / 10 | 53 / 36 / 34 | 138 / 137 |
| Hair 10 | 259 / 258 / 262 | 263 / 262 / 285 | 335 / 325 |
| Hair 50 | 853 / 755 | 772 / 751 | 791 / 774 |
| Hair 100 | 1,351 / 1,283 | 1,354 / 1,284 | 1,299 / 1,304 |
| Filing, Hair 1 and 10: ms in a 2 s stroke | 41 to 50 | 21 to 25 | 14 to 15 |
| Memory at most, Hair 1 and 10 | 1,316 / 1,328 MiB | 1,316 / 1,327 MiB | |

At 500 px, Hair 1: 963 / 909 / 900 ms at 4 px, 893 / 903 / 900 at 8 px, the memory at most 2,824 against 2,819 MiB; Hair 50:
2,307 against 2,246 ms, 2,773 against 2,772 MiB. Without the cells the same stroke at 150 px was 1,289, 1,451, 1,840 and 2,111 ms
behind. 4 px is ahead at the thin hairs at 150 px and level everywhere else; its filing is in those times, as it runs on the stroke's
own thread. 16 px falls behind at the thin hairs. From Hair 50 a hair reaches wider than 8 px across, so 4 and 8 px make nearly the
same grid. The grid holds at most a 4-byte start per 16 px² of a stamp's reach, each hair once as hairCoverage tests it (its box and
run, 36 bytes), and a 4-byte place of a hair for every cell it reaches, where the stroke keeps a record for every pixel the stamp
reaches. Keeping the 36 bytes in every cell instead was 4 % faster on Round Bristle but held 1.5 GB more with an imported map of
70,000 hairs at 150 px.

### `kHairSpanSparePx`

**What it does.** A bristle dab laid a row at a time, and the Marker's own colour laid a pen event at a time (`DabPainter::layEvent`),
work out each stamp's hairs' coverage along the row a hair at a time
(`hairCoverageOnRow`), over the pixels whose places fall in the hair's box, in place of each pixel asking its cell's hairs. The
pixels are found from the box's sides less the place of pixel 0, and this many px more are looked at on each side. A pixel's place
from the stamp's centre is a float (`PixelFrame::dx`), rounded at large places on the canvas, so the pixels found from the box alone
could leave out one at its very end. Each pixel looked at still takes `hairCoverage`'s own test of the box, so one too many is
given nothing, and the row gives `hairCoverage`'s bits at every pixel.

**How it was chosen.** It only has to cover a rounding, a thousandth of a pixel at 15,000 px, so one pixel is ample, and it costs
two box tests a hair a row. A hair covers a pixel only inside its reach from its run, so the pixel at a box's very end gets almost
nothing, and only where that rounding falls could it get a little. The tests don't find such a pixel:
`HairCells.RowCoverageIsExact` (the bits against `hairCoverage`, stamps anywhere on a 15000 px canvas) and
`Bristles.RowsMatchSingleHairs` pass with the spare at 0, and both fail with two pixels taken off each
hair's right end. `Bristles.MarkerRowsMatchSingle`, for the Marker's events, passes with the spare
at 0 too, and fails with three pixels taken off each hair's right end.

### `kRowLanes`

**What it does.** `hairCoverageOnRow` works out a hair's coverage at this many pixels of the row at once, the floats one AVX2
register holds (the painting files are built with AVX2 and nothing newer). Each lane takes `coverInBox`'s steps in their order, with
no fused multiply-add, and `std::clamp` and `std::max` kept as their own comparisons, so each gives the bits a pixel at a time gives.
A hair's last pixels short of a full eight are worked out one at a time.

**How it was chosen.** It is the register's width, not a tuning. `HairCells.RowCoverageIsExact` holds every pixel
to `hairCoverage`'s bits, with hairs' boxes starting and ending anywhere in a group of eight.

### `kHairBytesBetweenLooks` (`StampTip.h`)

**What it does.** In bytes: what a stroke's bristle stamps may be expected to hold for their hairs (their runs and cells) between two
looks at whether more still fits in the memory the stroke may use (`StampWalk::setHairsFit`, asked by the stroke's memory guard).
Each stamp is expected to hold what the one before it held. Once a look says no, that stamp and every later one take no hairs, so
they lay nothing and the stroke stops, as it does when the guard between lots of samples says no.

**How it was chosen.** A look reads the process's memory, about a microsecond. At 32 MiB the stamps of the reference's maps (70 hairs,
2 to 10 KB a stamp) look a few times a stroke, and an imported map of a million hairs (about 72 MB a stamp) looks before every stamp.
What's made unseen between two looks stays well inside the 256 MiB at least that a stroke keeps back (`stroke_memory::usableBytes`).
Without it, one lot of samples of a 150 px stroke with such a map made stamps faster than the guard between lots looked, and ran a
9 GB limit out of memory.

### `kHairToneExponent`

**What it does.** A hair is crossed by fewer of the tool's stamps than a line's middle is, so each stamp lays more: what the
round stamp's solved opacity lays as density, times (stamp radius / hair radius) to this power at kHairToneSize. The Pencil and
Eraser lay all but solid.

**How it was chosen.** With each hair a run from its last place, it's crossed by more of them than as discs. Refitted on the
Brush's and Water Color's bristle cases (54):

| Exponent | 0.85 | 0.7 | 0.6 |
| --- | --- | --- | --- |
| Levels | 14.5 | 13.0 | 13.9 |

As discs, 0.85 was fitted on Water Color at 100 px.

### `kHairFollowShare`

**What it does.** Direction Auto: over how much path, as a share of the tool's size, the map's turn closes all but 1/e of its gap
to the stroke's way. So it follows the way smoothly, a little behind at a sharp corner, not snapping to each piece's.

**How it was chosen.** Fitted on the reference's bristle-settings strokes (Direction Auto and the Detect Turn plates, at Hair
100, mean |difference| of alpha over pixels either paints):

| Share | 0 | 0.02 | 0.05 | 0.1 | 0.2 |
| --- | --- | --- | --- | --- | --- |
| Levels | 13.31 | 12.90 | 12.23 | 13.18 | 16.00 |

On the pack's bristle cases (Shape 1), 0.05 is the best too:

| Share | 0 | 0.05 | 0.1 | 0.2 | 0.4 |
| --- | --- | --- | --- | --- | --- |
| Brush, levels | 7.67 | 7.54 | 7.62 | 7.88 | 9.10 |

### `kHairCornerTurn`, `kHairCornerWindow`, `kHairSettleTurn`, `kHairSettleWindow`

**What they do.** Detect Turn:

- Where the stroke's way turns by kHairCornerTurn or more, radians (45 degrees), within kHairCornerWindow of the tool's size of
  path, the hairs end, cut off, the map not sweeping round the corner.
- They stay cut until the way turns less than kHairSettleTurn, radians (15 degrees), over kHairSettleWindow of the size of path
  since the corner and on to the next pen sample.
- Then they start afresh along it, already turned.

They're against the size, as the reference's are: its 14 px hairpin is cut at 100 px and not at 35 px, its 120 and 150 degree
zig-zag corners at both.

**How they were chosen.** Fitted where it's on, at Stabilizer 0 on the Detect Turn plates and at Stabilizer 11 on the Stabilizer
11 strokes (mean |difference| of alpha, levels), the settle at 15 degrees:

| Corner | Window | Stabilizer 0 | Stabilizer 11 |
| --- | --- | --- | --- |
| 45 degrees | 0.3 | 13.26 | 27.11 |
| 60 degrees | 0.3 | 13.12 | 29.00 |
| 90 degrees | 0.3 | 13.70 | 29.27 |
| 45 degrees | 0.15 | 12.77 | 26.18 |
| 45 degrees | 0.2 | 12.77 | 27.11 |
| 45 degrees | 0.25 | 12.77 | 27.11 |

At 45 degrees with windows of 0.15, 0.2 and 0.25, the 35 px hairpins are as with it off at all three, where at 0.3 they were
cut. A settle of 7.5 or 20 to 30 degrees was worse at both levels.

### `kHairWanderMost`, `kHairLagMost`

**What they do.** Randomize: a hair's wander takes a new random aim every this many of the tool's sizes of path, eased between.
At Randomize 20 a hair in the map's middle wanders up to kHairWanderMost of half the map's span. Each hair also lags the map's
turn by up to kHairLagMost more of the follow length.

**How they were chosen.** Fitted on the reference's five-hair map's straight lines at 100 px (the Pencil's and the Brush's, three
strokes each at Randomize 10 and 20):

- its middle hair moves across the line by 0.5 px (std; at most 2.2) at 20 and 0.2 px at 10, and decorrelates over 112 px of
  path;
- at 1.0 and 0.05 ours moved 0.97 px and decorrelated over 45 px.

The lag, which straight lines can't show, is untuned.

## Building up through the paper

A stamp tool painting with the paper on its whole coat (`coatBuildsThroughPaper`, set by `RebuiltStroke`) keeps laying stamps on a
pixel until kPaperSolidDensity, not kSolidDensity, so the merge can build its coat through the paper past one pass's full coat
(`stroke-merge.md`, kPaperFullDensity). With a blot map on too, each pixel goes on until its own share of the paper is full
(`blotPaper`, `StampLayer::isFullByItsShare`; `stroke-merge.md`, kPaperFullCoats). Without a texture, erasing, or with the paper cut into each
dab, nothing changes.

### `passOf`

**What it does.** With a form, each stamp adds to `DensityTile::passes` at every pixel within its round outline the path it stands
for (its step) over its diameter, so a pass through the middle of a stroke adds about 1, whatever the spacing, size or pressure, and a
pixel nearer the edge, which fewer stamps cover, less. The pen scribbling back and forth over a place keeps adding, as it keeps
laying stamps there. A shape laid as one stroke (the Flat Nib's OneStroke) counts none, so it doesn't build up, as it doesn't without
the paper.

**How it was chosen.** Not fitted. The round outline, not the picture, is counted, so a picture reaching past it can't make one pass
count more than 1 by more than one stamp's share: measured on a painter's 0.1.52 Pencil with a Noise 02 blot map, 0.9 to 1.0 at the
line's middle and 0.6 two pixels from its edge. A stamp's skirt and a grid's tile count none: only formed stamps count, and they're laid pixel by
pixel.

## log1p eight at a time

`log1pEight` works out eight of `maths::log1p`'s floats at once, for x from -1 (not included) to 0; `densityOfEight` gives
`densityOf` at opacity 1 from it. The Marker laid with a blot map takes them for its partial marks, eight pixels of a row at once.
Each answer is exactly `maths::log1p`'s float: CORE-MATH's `log1pf`, the float nearest the true logarithm. It is worked out in double
from a textbook series, rounded, and checked: where the rounding could go either way, `maths::log1p` is asked. The test
`Log1pEight.MatchesLog1pEverywhere` tries all 1,065,353,217 floats it takes, bit for bit: 0.5 s on 16
cores, 8 s of CPU.

### `kLog1pFromXAlone`

**What it does.** From this x up, log(1 + x) is 2 atanh(s) with s = x / (2 + x). Below it, 1 + x, exact in double there, is split
into 2^e · m with m from √½ to √2, and log(1 + x) is e · ln 2 + 2 atanh((m - 1) / (m + 1)).

**How it was chosen.** It is 1/√2 - 1, the x where 1 + x is √½. Either way |s| stays under (√2 - 1) / (√2 + 1) = 0.172, so one
series serves both. Near 0, where 1 + x would lose x's last bits, x is used alone.

### `kLog1pSeriesTerms`

**What it does.** The terms of 2 atanh(s) = 2 (s + s³/3 + s⁵/5 + ...) taken: 9, up to s¹⁷.

**How it was chosen.** While |s| < 0.172 the rest past s¹⁷ is under 1e-15 of the sum. Measured over every float taken against a
long double logarithm, the answers in double come within 1.15e-15 of the true value's size (2^-49.6).

### `kLog1pSureShare`

**What it does.** Where the answer less and more this share of itself round to the same float, that float is taken; where they
round apart, `maths::log1p` is asked.

**How it was chosen.** 2^-40 (9e-13) is 800 times the worst error, and still sends only 1 float in 218,000 (4,879 of all of them)
to `maths::log1p`. The proof of the bits is the test over every float, not this margin.
