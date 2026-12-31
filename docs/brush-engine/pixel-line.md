# PixelLine.cpp: the Pixel Pen's line

The named values in `src/core/stroke/PixelLine.cpp` and `PixelLine.h`: what they are, what they do, and how they were chosen. The values
themselves are in the code.

> **Terms:** "the reference" is the painting program Doodlebold's brushes are fitted to. "The longer way" is across or down, whichever a
> line goes further. See the [index](README.md#terms).

## How the line is made

1. **The width** is the size in whole pixels, never under one. With size pressure on it is times the pressure's share, with Min Size and
   the Size sensitivity as on the other pens. A pen that presses at all lays at least one pixel, and one at pressure 0 lays nothing.
2. **The tip** is a hard disc: every pixel whose middle is inside it, whole.
   - With size pressure off, and for a line one pixel wide, it is the **regular tip** (`regularTipAt`): the same pixels wherever in a pixel
     the pen is. An even width sits on the pixel corner nearest the pen, so it's never more than half a pixel off.
   - With size pressure on, a wider tip lies at the **pen's exact place** (`exactTipAt`). So it widens on both sides at once and the
     line's middle stays put. Along pixel middles an 8 px pen goes 1, 3, 5, 7, and 8 at full pressure, as the reference's.
3. **The walk** (`StampWalk::walkPixels`) lays a regular tip where the pen passes the middle of each pixel along the longer way, on the
   pixel nearest the line there. That makes a slant's steps even.
4. **`PixelLine`** holds the newest regular tip back until the next is known, and leaves it out where the tips either side of it touch. So
   the line goes corner to corner with no doubled step. The lift lays the one held back.
5. **A dot** is the regular tip, as wide as the pen pressed, from a pen that stayed within `kDotReach`.

On the researched strokes (lines, circles, a wave and a scribble at 1 px) this leaves 37 of 2,141 pixels other than the reference's,
where the pen before 2026-12-29 left 606. Over 129 cases with size pressure on it is 117,511 pixels against 335,966.

**Not copied from the reference:** dots that vanish or stay small with the Stabilizer on, an L-shaped 2 px tap, and a bow after some turns.

## `kDotReach`

**What it does.** In px: a pen that stays this near where it landed leaves a dot. The smoothing (`StrokeSmoother::Ends::dotReach`) and the
walk both go by it.

**How it was chosen.** Between two drifts painted at 19 px and Stabilizer 12: at 1 px it should be a dot, and at 2 px the pen is on its way.
Before, a dot that drifted 0.1 px at that level shrank from 293 pixels to 52.

## `kToMiddle`

**What it is.** Half a pixel: from a pixel's top left corner to its middle.

## `kOnePixelUnder`

**What it does.** In px: with size pressure on, a width under this is the one-pixel regular tip, so a light touch leaves a clean line.

**How it was chosen.** Halfway from 1 px to 2 px. An exact tip that thin marks one pixel or more by where it falls, so its line
can't step cleanly.

## `kRimLean`

**What it does.** In px: a tip at the pen's exact place lies this far right and down of it. Of two pixels whose middles are both on its rim
it then takes the right or lower one alone, so 8 px at full pressure is 8 across along pixel middles, not 9.

**How it was chosen.** The least round number above `kRimSpare`, which it has to outweigh. Right and down is the reference's.

## `kRimSpare`

**What it does.** In px: an exact tip's rim is this much further out, so the dip between two tips leaves out no pixel on the rim.

**How it was chosen.** For tips a quarter of a pixel apart at a radius of 1 px, whose dip is 0.0078 px. The walk's tips lie an eighth apart.

## `kCloseRadius`

**What it does.** In px: up to this radius the tips lie as close as the walk can lay them. Wider ones lie further apart (`spacingOf`): as
far as keeps the dip between two of them within `kRimSpare`.

**How it was chosen.** It takes in 20 px, the widest size compared with the reference pixel by pixel, so the spacing moves nothing there.
With size pressure on, a 16,000 px scribble at 500 px takes 0.25 s of processor time, and 2.2 s without the wider spacing. Against tips as
close as they can lie, it moves at the most 131 of 74,134 pixels at 50 px, 439 of 194,900 at 125 px and 363 of 317,026 at 500 px.

## `kLeastStepsApart`

**What it does.** Times the nearest two tips can lie: a tip is spaced out only where its spacing is at least this. A regular tip goes at
whole pixels, so up to about 250 px wide it's laid at every one.

**How it was chosen.** Under two steps the next tip is one step on whatever the spacing. At 200 px with size pressure off that is 12,211 tips
on the same scribble, and 0.28 s against 0.17 s for the pen before 2026-12-29. That one's lay 5 % of the size apart: 10 px, with a dip of an
eighth of a pixel between two of them.

## `kGapSpare`

**What it does.** In px: regular tips more than a pixel and this apart have a gap between them, which the line goes on through. It happens
where the longer way turns between two samples, at a line's end, and where a fine line widens at once.

**How it was chosen.** The nearest pixel is at most half a pixel off; the hundredth keeps an exact half from counting.

## `kCornerRun`, `kCornerCosine`

**What they do.** Where two straight runs of at least `kCornerRun` px meet at a turn of 60 degrees or more, the pixel there stays, though
the ones either side of it touch. Without it a drawn square lost its four corners. A wide tip is laid there too, whatever its spacing.

**How they were chosen.** 60 degrees takes in a square's corners and a zigzag's, and not a small circle's steps. Three quarters of a pixel
leaves out the turns a trembling hand makes within one. Tried on squares, zigzags and circles at 1 to 3 px, not fitted.
