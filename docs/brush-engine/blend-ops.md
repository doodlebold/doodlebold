# Blend modes: `src/core/layers/BlendOps.cpp`

How each layer blend mode combines a layer with what lies below it, and the named values that tune it. The compositor
(`Compositor.cpp`) calls these for every layer, clipped layer and Pass Through folder.

Here "the reference" is SAI2. Its modes were measured from the outside, from pictures it exported of test sheets made from known
inputs: grey ramps, solidity ramps, colour ramps and transparent backdrops. They were rebuilt here from published definitions where
one fits, and fitted to the pictures where the mode is SAI's own. Levels are 8-bit levels of 255.

## The two kinds of mode

All colours are straight (not premultiplied) inside the blend function `B(Cb, Cs)`. Cb is the backdrop's colour, Cs the layer's,
αb and αs their alphas, with αs including the layer's opacity.

- **Modes that mix evenly with the layer's solidity** use the W3C's general formula (Compositing and Blending Level 1, 5.8):
  `co = cs (1 − αb) + cb (1 − αs) + αs αb B(Cb, Cs)`, `αo = αs + αb − αs αb`.
  - These are Normal, Multiply, Darken, Darker Color, Linear Burn, Color Burn, Screen, Lighten, Lighter Color, Linear Dodge,
    Color Dodge, Overlay, Soft Light, Hard Light, Pin Light, Linear Light, Vivid Light, Hard Mix (Shape), Difference (Shape),
    Exclude, Subtract, Divide, Hue, Saturation, Color and Luminosity.
  - A partly solid layer gives an even mix of the backdrop and the full result. On the reference's sheets this holds to within
    1 level.
- **The reference's own modes push less where the layer is less solid.** These are Deepen, Burn, Brighten, Dodge,
  Deepen/Brighten, Burn/Dodge, Hard Mix and Difference.
  - A partly solid layer acts as a solid one whose colour lies that much nearer the mode's neutral grey:
    `Cs' = N + (Cs − N) αs`.
  - Over the backdrop's solid share, the blend replaces the backdrop. Over its clear share, the layer shows as itself:
    `co = cs (1 − αb) + αb B(Cb, Cs')`, with the same `αo` as above.
  - Fitted on the reference's solidity cards and its transparent-backdrop cards, to within 1 level.
  - Each has a twin in the first group with the same response at full solidity: Deepen and Linear Burn, Burn and Color Burn,
    Brighten and Linear Dodge, Dodge and Color Dodge, Deepen/Brighten and Linear Light, Burn/Dodge and Vivid Light, Hard Mix and
    Hard Mix (Shape), Difference and Difference (Shape).
- **Hard Mix** with a partly solid layer is a ramp rather than a pushed step (`hardMixRamp`, below).

**Masks** (`coverageActsAsAlpha`, `blendSpanCovered`):
- In the reference, a mask mixes the finished result with the backdrop. A half mask gives halfway to the full result.
- For the first group that is the same as the same share of alpha, so the compositor multiplies the mask into the layer, as before.
- For the second group it isn't, so the result is mixed with the backdrop by the mask.
- Checked on the reference's Overlay and Brighten cards with a half mask, and on the masked Overlay and Deepen/Brighten layers of a
  real file, to within 1 level.

**Clipping** (`clipSpan`):
- A clipped layer blends in its own mode with its base's colour, as if the base were solid. The result keeps the base's alpha.
- Matched against the reference's clipping sheets, Overlay and Brighten, to within 1 level as premultiplied colour.
- With a Normal clipped layer this is the source-atop it always was.

**Folders:**
- A Normal folder's layers blend with nothing inside it, as the reference does.
- A Pass Through folder's layers blend straight onto what lies below it (`Compositor.cpp`), matching the reference's Overlay and
  Brighten cards to the bit.
  - Its opacity and mask fade from that backdrop to the result (`crossFade`). That is not measured in the reference.
  - A Pass Through folder that is a clipping base is composited on its own and blended as Normal.

## The blend functions

From the W3C's Compositing and Blending Level 1 (sections 10.1 and 10.2) and the PDF reference (ISO 32000, 11.3.5), with the
reference's differences:
- **Burn and Color Burn** keep a white backdrop white under any layer, a black one included.
- **Dodge and Color Dodge** keep a black backdrop black under any layer, a white one included.
- **Burn/Dodge and Vivid Light** keep their corners: a black layer burns even white to black, and a white one dodges even black
  to white.
- **Hard Mix:**
  - white where backdrop and layer add up past white, black below;
  - where they add up to exactly white, white for a layer below mid-grey and black from mid-grey up.
- **Divide** keeps a black backdrop black. Any other backdrop under a black layer turns white.
- **Hue:** a grey layer has no hue, and the reference takes it as red (the W3C gives black). This was checked against the
  reference's own Hue sheet.
- **Linear Light** is `Cb + 2 Cs − 1`, and Linear Burn and Linear Dodge are the sum less 1 and the sum, all clipped to 0..1
  (the PDF reference's and Photoshop's definitions).

## Named values

| Name | Value | What it is |
| --- | --- | --- |
| `kMidGrey` | 0.5 | Where Overlay, Hard Light, Soft Light, Pin Light, Vivid Light and Hard Mix switch from their dark half to their light half (W3C 10.1). |
| `kHalfToWhole` | 2 | A half of the range stretched over the whole: the layer doubled in Hard Light, Pin Light, Linear Light and Vivid Light, and the 2 of Exclusion (W3C 10.1). |
| `kSoftLightKnee`, `kSoftLightCubic`, `kSoftLightSquare`, `kSoftLightLinear` | 0.25; 16, 12, 4 | Soft Light's curve D(Cb) = ((16 Cb − 12) Cb + 4) Cb below the knee, the square root above it (W3C 10.1.11). |
| `kLumaRed`, `kLumaGreen`, `kLumaBlue` | 0.3, 0.59, 0.11 | The lightness of the colour modes (W3C 10.2, the PDF reference). On the three colour cards they pick the colour the reference picks on every pixel, but 1 to 5 near ties a card. Rec. 601's and Rec. 709's weights missed 80 to 5,400 pixels a card. |
| `kDivisionGuard` | 1/16384 | How far past full white the reference's 1 lies, in Burn's and Dodge's divisions and in Hard Mix's step. It moves the results where the division is by a level or two. With it, Burn, Dodge, Color Burn, Color Dodge and Vivid Light are within 1 level everywhere on the sheets, and Burn/Dodge and Vivid Light 2 on one pixel. Without it, they are 3 to 4 levels off on 1 to 6 pixels each. For Hard Mix, 1/32768, 1/12800 and 1/10000 left it up to 5 or 6 levels off, and this value 4. |
| `kHardMixTie` | 0.25 / 255 | How close backdrop and layer must add up to white for Hard Mix to count it as exactly white. A quarter of a level is wide enough for the rounding a colour takes from a premultiplied 16-bit layer at low alpha, and narrow enough that sums a level apart still fall on either side. Half a 16-bit step left Hard Mix (Shape) 189 levels off on 67 pixels. |
| `kNeutralWhite`, `kNeutralBlack`, `kNeutralMid` | 1, 0, 0.5 | The layer grey at which each pushing mode leaves the backdrop as it is. White for Deepen and Burn; black for Brighten, Dodge and Difference; mid-grey for Deepen/Brighten and Burn/Dodge (from the reference's cards). |
| `kChunk` | `Tile::kSize` (64) | Pixels blended at a time where a span needs the backdrop as it was (`blendSpanCovered`, `clipSpan`): one tile row, on the stack. |

**`hardMixRamp`** (Hard Mix with a partly solid layer):
- The formula is `(Cb − (1 + guard − Cs) αs) / (1 − αs)`, clipped to 0..1.
- It is a ramp through the step's own crossing (where backdrop and layer add up to white), with slope `1 / (1 − αs)`.
- It runs from the backdrop itself at no solidity to the step at full solidity.
- Fitted on the reference's solidity sheets: the slope is within 0.5 % on every row from alpha 32 to 240 of 255, and the crossing
  is within 0.05 of a level.

## How close it is

Measured against the reference's own sheets, all 34 modes:
- **Opaque backdrop, layer at 100 % and at 50 %:** within 1 level, except:
  - Hard Mix: up to 4 levels, on a few pixels where the layer is 98 to 99 % solid;
  - Hard Mix (Shape): up to 6, on a few pixels where the layer is nearly clear or nearly solid;
  - Burn/Dodge and Vivid Light: 2 on one pixel;
  - Darker Color and Lighter Color: 1 to 5 near-tie pixels per colour card, which take the other colour.
- **Transparent backdrop:** within 2 levels as premultiplied colour, except the two Hard Mixes (up to 3 and 6).
