# The brush engine's named values

Each page here covers one source file of the brush engine. For every named value (the constants and the longer-lived fields)
it says what the value is, what it does, and how it was chosen, with the measurements behind it.

- **In the code:** each value keeps a one-line comment, and each file points to its page once, near the top.
- **The value itself** lives only in the code, so a page never goes stale when a value is tuned.
- **When a value is refitted,** its entry here says how.

## How a stroke flows through the engine

1. `StrokeController` (src/core/paint) takes the pen's samples.
2. `StrokeSmoother` steadies them.
3. `RebuiltStroke` sets each tool's tip from its settings.
4. `StampTip` lays stamps for the tools that don't mix, and `DabTip` lays dabs for those that do (Brush, Water Color, Marker,
   Blur, Smudge).
5. `StrokeMerge` lays what they built onto the layer, through the paper when there is one.

`StrokeWorker` runs all this on the stroke's own thread.

Their maths functions (`pow`, `expm1`, `sin` and the like) come from `src/core/util/Maths.h`, never from `<cmath>`, so every system
paints the same pixels. `tools/README.md` says why under "Why the pixels match to the bit".

Painting stops at the canvas's edge, though a layer keeps what was moved past it:

- **Nothing is laid past the edge.** A tile that reaches past it keeps there what the layer held before the stroke (`keptOnCanvas`,
  `RebuiltStroke.cpp`). A tile wholly past it isn't laid at all, so a wide brush on a small canvas costs little time or memory
  (`StampLayer::stayWithin`, `StampTip.h`).
- **The mixing tools pick up only from the canvas.** A sample past its edge counts for nothing: it adds neither colour nor weight
  (`DabTipMixing.inc`).
- **The Water Color and Marker melt sees the edge go on.** Past the edge, the melt reads the edge's pixels again
  (`readRow`, `cellAverage`, `DabTipBlur.inc`).
- **The Brush's grid keeps points one past the right and bottom edge.** The last pixels are read between them and the last point on
  the canvas ([dab-tip.md](dab-tip.md#the-brushs-grid-and-edges)). They're kept for the stroke alone: no pixel or tile is made there.
- **The Clone Stamp copies only from the canvas** (`StrokeMerge.cpp`).

## Pages

| Page | Source |
| --- | --- |
| [stroke-smoother.md](stroke-smoother.md) | `src/core/paint/StrokeSmoother.cpp` |
| [shape-preview.md](shape-preview.md) | `src/core/paint/ShapePreview.cpp`: what a Quick Shape shows while it changes |
| [rebuilt-stroke.md](rebuilt-stroke.md) | `src/core/stroke/RebuiltStroke.cpp` |
| [stamp-tip.md](stamp-tip.md) | `src/core/stroke/StampTip.cpp` |
| [pixel-line.md](pixel-line.md) | `src/core/stroke/PixelLine.cpp`, `PixelLine.h`: the Pixel Pen's line |
| [stamp-form.md](stamp-form.md) | `src/core/stroke/StampForm.cpp` |
| [dab-tip.md](dab-tip.md) | `src/core/stroke/DabTip.cpp` and its parts, `DabTip*.inc` |
| [bristles.md](bristles.md) | `src/core/stroke/Bristles.h` |
| [brush-dab.md](brush-dab.md) | `src/core/stroke/BrushDab.h` |
| [paper-grain.md](paper-grain.md) | `src/core/stroke/PaperGrain.cpp` |
| [shrunk-pictures.md](shrunk-pictures.md) | `src/core/stroke/ShrunkPictures.cpp`, `ShrunkPictures.h` |
| [stroke-merge.md](stroke-merge.md) | `src/core/stroke/StrokeMerge.cpp`, `StrokeMerge.h` |
| [stroke-passes.md](stroke-passes.md) | `src/core/stroke/StrokePasses.cpp`, `StrokePasses.h` |
| [stroke-worker.md](stroke-worker.md) | `src/core/stroke/StrokeWorker.cpp` |
| [blend-ops.md](blend-ops.md) | `src/core/layers/BlendOps.cpp`: the layer blend modes, which the compositor uses |
| [layer-styles.md](layer-styles.md) | `src/core/layers/LayerStyles.h`, `StylePlanes.cpp`, `StyleRender.cpp`: the Layer Styles, which the compositor draws, and their dialog in `src/ui` |
| [magic-wand.md](magic-wand.md) | `src/core/selection/MagicWand.cpp`: the area a click of the Magic Wand or the Bucket takes |
| [wand-areas.md](wand-areas.md) | `src/core/selection/WandAreas.cpp`, `PixelGrid.h`: the areas lines part, which that search goes by |

## Terms

These words mean the same thing on every page.

| Term | Meaning |
| --- | --- |
| The reference | The painting program Doodlebold's brushes are fitted to. |
| Levels | 8-bit levels of 255, unless an entry says 16-bit. |
| The C | The recorded C-shaped stroke in `tests/fixtures/brush-pixels/strokes/`. |
