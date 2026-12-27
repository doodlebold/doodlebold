# PaperGrain.cpp: paper textures

The named values in `src/core/stroke/PaperGrain.cpp`: what they are, what they do, and how they were chosen. The values
themselves are in the code.

> **Terms:** "the reference" is the painting program Doodlebold's brushes are fitted to; "levels" are 8-bit levels of 255
> unless an entry says otherwise. See the [index](README.md#terms).

## A texture scaled down

**What it does.** Under Scale 100 % the picture is averaged down once to a whole number of canvas pixels, its scaled side rounded
down (`shrunkSide`), and then read a pixel to a canvas pixel. At 100 % and above it is read at points between its pixels, as before.

**Why.** Read at points, a scaled-down picture skips most of its pixels. At 26 % one black pixel of it could stand for a whole canvas
pixel, which then never took paint however often a stroke went over it: white specks that the reference doesn't leave. And the
picture repeated every 66.56 px where the reference's repeats every 66, so the two drifted apart across the canvas.

**How it was chosen (2026-12-21).** One pass of a 40 px Pencil with Paper Grain (256 px) alone, the mean distance from the reference in
points of coverage. The rule was found at 26 %; the other scales were checked afterwards.

| Scale | 15 % | 26 % | 35 % | 50 % | 70 % |
| --- | --- | --- | --- | --- | --- |
| Read at points | 17.4 | 17.1 | 20.7 | 0.9 | 3.8 |
| Averaged to a whole side, rounded down | 0.8 | 0.8 | 0.9 | 0.9 | 0.8 |

- **The side:** a pixel more or less at 26 % is 14 to 15 points off, and rounding to the nearest at 35 % is 20.5.
- **Averaged in place,** still repeating every 66.56 px, it is 15.2 off at 26 %.
- **Enlarged pictures aren't rounded.** By calculation 130 % would come from about 5 points off to 0.9 with a whole side; not done yet.
- **For erasing,** the picture's top and bottom (kTurnColumnSets) are still taken from the whole picture.

## `kWholeSideSlack`

**What it does.** Added to a shrunk picture's side before it is rounded down, in px, so that a side meant to be whole stays whole: 100 px
at 29 % comes to 28.999…96 in doubles.

**How it was chosen.** Not tuned: far over a double's error at any picture's size, and far under 0.01 px, the least a whole percent
of a whole side can fall short of a whole pixel.

## `kTurnColumnSets`

**What it does.** When a picture is turned over for erasing, this sets its top and bottom:

- **The top** is the lowest of the lightest greys of the picture's columns taken kTurnColumnSets apart. Any set of every 8th, or
  every 4th, column held low lowers it; rows don't.
- **The bottom** is its darkest grey when its width is a whole number of kTurnColumnSets, else black (a floor of 60 counts at
  512 px, not at 510).

**How it was chosen.** Found from probe textures, the exception of 2026-11-21.
