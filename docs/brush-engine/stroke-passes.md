# StrokePasses.cpp and StrokePasses.h: how often a mixing stroke has gone over a pixel

The named values in `src/core/stroke/StrokePasses.cpp`, `StrokePasses.h`: what they are, what they do, and how they were chosen. The
values themselves are in the code.

> **Terms:** "the reference" is the painting program Doodlebold's brushes are fitted to; "levels" are 8-bit levels of 255
> unless an entry says otherwise. See the [index](README.md#terms).

The Brush, the Marker and Water Color paint a plain copy of the layer, which is laid back through the texture at the merge. The copy can't
say how often the stroke has gone over a pixel: once its paint is whole it stays the same. So with a texture the passes are counted beside
it, and each pixel is laid back as far as that many separate strokes would take it
([wayAfterPasses](stroke-merge.md#wayafterpasses-countsmixingpasses)).

## `PixelPasses`, `TilePasses`

**What they are.** What the merge and the Brush's pickup read, for one pixel and for a tile:

- **times:** passes over the pixel. Each stamp counts for its step over its width, inside its circle, so a line adds one pass along its
  middle and less toward its edges.
- **coat:** how full a coat those passes laid on average, as a share of kPaperFullDensity, at most 1 (`DabPainter::coatOf`).
- **again, thin:** what of it there is to read. Without `again` no pixel has been gone over twice and nothing changes; without `thin` every
  coat is full. Both save working it out.

## `StrokePasses::Steps`

**What it is.** A tile's counts, kept as what each pixel adds to the one left of it. A stamp then writes two numbers a row and tile however
wide it is, and a reader sums each row it needs. A count for each pixel would cost a wide stamp as many writes as it has pixels.

**What it takes.** 16 KB a tile the stroke reaches, and 16 KB more once a stamp there lays less than a full coat. `StrokeMemory.cpp` counts
both (`kPassesPerTile`).

## `kPassSteps`, `kStepToPass`

**What they are.** One pass in the whole numbers kept: 65536 of them, and a step back in passes.

**Why.** Whole numbers sum to the same whatever the order, so a row's sum past a stamp's edge comes back to exactly 0. A power of two, so
turning a sum into passes is exact up to 256 passes. 32 bits hold 32767 passes.

## `kPixelCentre`

**What it is.** 0.5 px: a pixel is inside a stamp's circle when its middle is.
