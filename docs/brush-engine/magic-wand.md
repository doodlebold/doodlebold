# MagicWand.cpp: the area a click selects or fills

The named values in `src/core/selection/MagicWand.cpp`: what each is, what it does, and how it was chosen. The values themselves are in the
code. The Magic Wand and the Bucket share this search. `WandWorker.cpp`, which tunes the wand's last click, has no values of its own.

1. **Away:** how far each pixel is from joining. In Transparent Area that is how solid it is, else how far its colour is from the clicked
   one's. Past the setting's limit it is a line.
2. **Areas:** what the lines and Close Gaps part ([wand-areas.md](wand-areas.md)), with corners full at every setting.
3. **Pockets:** a slit or a speck that opens into one area alone is part of it, however narrow its mouth.
4. **Under the lines**, in Transparent Area: the clicked area and all others climb the lines at once, the least solid pixels first. They meet
   on a line's darkest part, so no pale rim is left and none goes round a line's end to its other side (a watershed: Vincent and Soille 1991).
   The Bucket's colour goes behind what the layer already has there (`layer_ops::fillBehind`), so lines on its own layer keep their edges.
5. **Smooth Edge** softens the edge outward by a pixel.

Whole numbers only, with every tie broken by a fixed rule, so a click selects the same on any machine and number of threads
(`AnyThreadCountSameMask`).

> **Terms:** see the [index](README.md#terms).

## Under the lines

- **`kSolid`** is how solid a pixel is, of 255, before the area never enters it. Nothing painted behind it would show, and a click on a hard
  line's drawing selects up to the line, not half of it. It is a little under 255 for the rounding of a brush's full strength.
- **`kWidestLine`** is how wide something may be, px, and still be a line: chosen as wider than the lines of a drawing are. Wider is a shape: the
  area climbs its soft edge and no more, or a half-solid patch would be eaten from all sides and a ring left where it stopped.
- **`kLevelSteps`** is how many px in a row the area may go on in a shape without the shape getting more solid. One takes in an edge whose
  steps repeat, and leaves a flat half-solid shape the 2 px it always had.
- **`kShapeBlock`** is the side of the squares shapes are looked for in, px: only a square no open pixel is in counts, so a shape's width is seen
  to within 4 px. Seen pixel by pixel this took as long as the rest of a click.
- **`kShapeRadius`** is half of `kWidestLine` in those squares: a disc that large fits a shape and no line.
- **`kCorner2`, `kCornerCap`** take a shape as far past its discs as a square's corner is, squared, and measure a little past that. Without it the
  corners of a half-solid square were taken as lines and nibbled off.
- **`kSolidities`** is how many values a pixel's solidity can have: one list of pixels waits for each.

## Work sizes

These change the speed only.

- **`kRowsAJob`** is how many rows a thread takes at a time.
- **`kStopEvery`** is how many pixels the passes on one thread do between two looks at whether newer settings made them needless.
