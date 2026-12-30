# WandAreas.cpp: the areas lines part

The named values in `src/core/selection/WandAreas.h`, `WandAreas.cpp` and `PixelGrid.h`: what each is, what it does, and how it was chosen. The
values themselves are in the code. The search that uses the areas is in [magic-wand.md](magic-wand.md).

A pixel is a line where it is over the setting's limit. From that and Close Gaps:

1. **Distance:** how far each pixel is from the nearest line, exactly. The canvas's edge is no line, so a gap beside it closes only up to
   about half as wide.
2. **Rooms:** what is farther from every line than half the gap. Each connected piece is an area, so a break narrower than the gap parts two.
3. **Narrow places** join from the widest down, so an area reaches into its corners, and two areas meet in the middle of the gap between them
   (a watershed: Vincent and Soille 1991).
4. **Bends:** an area that opens into another nearly as widely as it is wide itself is part of it.
5. **Pockets:** a slit or a speck that opens into one area alone is part of it (`withItsPockets`).

With no gap to close, `joinedTo` finds the clicked area alone, in a third of the time.

> **Terms:** see the [index](README.md#terms).

## Close Gaps

- **`kMostGap`** is the setting's most, px, and as far as distances are measured (`kMostCap`, in 16 bits squared).

## Judging areas

- **`kBendNumerator`, `kBendDenominator`** say when an opening is a bend: at least 3/4 as wide as the narrower side, squared as widths are compared.
  Tried at 1/2 and 1 too, by colouring test drawings an area at a time. At 1, a cell of a broken grid took the wrong neighbour's colour; at 1/2,
  the white of an eye in a grainy pencil drawing lost the colour round it. Clean ink came out the same at all three.
- **`kSpeckReach`** is how far from the line a speck's middle is, px, at most: the grain of a pencil, or the slit between two strokes. Nothing lies
  past one that opens into a single area, so no gap is meant to close it off.

## Work sizes

These change the speed only.

- **`kBandRows`**, **`kDistanceRows`** (rows) and **`kColumnStrip`** (columns) are what a thread takes at a time: the last two in the distance
  passes, down the columns and along the rows.
- **`kStopEvery`** is how many pixels the passes on one thread do between two looks at whether newer settings made them needless.
