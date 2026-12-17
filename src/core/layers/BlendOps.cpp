#include "core/layers/BlendOps.h"

#include "core/raster/TiledImage.h"

#include <algorithm>
#include <array>
#include <cmath>

// Each mode's source and every named value here: docs/brush-engine/blend-ops.md.
namespace doodlebold::blend {

namespace {

// The middle of the range, where Overlay, Hard Light, Soft Light, Pin Light, Vivid Light and Hard Mix switch from their dark half to
// their light half (W3C Compositing and Blending Level 1, 10.1).
constexpr float kMidGrey = 0.5f;
// A half of the range stretched over the whole of it: the layer doubled in Hard Light, Pin Light, Linear Light and Vivid Light
// (W3C 10.1.10, and the PDF reference's Linear Light).
constexpr float kHalfToWhole = 2.0f;
// Soft Light's curve below its knee, D(Cb) = ((16 Cb - 12) Cb + 4) Cb for Cb <= 0.25; the square root above it (W3C 10.1.11).
constexpr float kSoftLightKnee = 0.25f;
constexpr float kSoftLightCubic = 16.0f;
constexpr float kSoftLightSquare = 12.0f;
constexpr float kSoftLightLinear = 4.0f;
// The lightness of a colour for Hue, Saturation, Color, Luminosity, Darker Color and Lighter Color: the W3C's and the PDF
// reference's weights. They pick the same colour as the reference does on every pixel of the three colour cards, but 1 to 5 near
// ties a card (the two lightnesses within 0.02 of a level); Rec. 601's and Rec. 709's weights miss 80 to 5,400 a card.
constexpr float kLumaRed = 0.3f;
constexpr float kLumaGreen = 0.59f;
constexpr float kLumaBlue = 0.11f;
// How far past full white the reference's 1 lies in Burn's and Dodge's divisions and in Hard Mix's step, which moves those few
// results where the division is by a level or two. Fitted on the reference's grey and solidity sheets: with it, Burn, Dodge, Color
// Burn, Color Dodge and Vivid Light are within 1 level everywhere (2 on one pixel of Burn/Dodge and Vivid Light); without it,
// 3 to 4 levels on 1 to 6 pixels each. 1/32768, 1/12800 and 1/10000 left Hard Mix up to 5 or 6 levels off, this one 4.
constexpr float kDivisionGuard = 1.0f / 16384.0f;
// How close backdrop and layer must add up to white for Hard Mix to count it as exactly white (then a layer below mid-grey gives
// white, and one from mid-grey up black). A quarter of an 8-bit level: wide enough for the rounding a colour takes out of a
// premultiplied 16-bit layer at low alpha, narrow enough that sums a level apart still fall either side. Fitted on the reference's
// solidity sheets, where a tolerance of half a 16-bit step left Hard Mix (TS) 189 levels off on 67 pixels.
constexpr float kHardMixTie = 0.25f / 255.0f;
// The layer grey at which each mode that pushes less where the layer is less solid leaves the backdrop as it is. A partly solid
// layer acts as a solid one whose grey is that much nearer this one (the reference's cards, 2026-12-17).
constexpr float kNeutralWhite = 1.0f;
constexpr float kNeutralBlack = 0.0f;
constexpr float kNeutralMid = 0.5f;
// Pixels blended at a time where a span needs the backdrop as it was (blendSpanCovered, clipSpan): one tile's row, held on the stack.
constexpr int kChunk = Tile::kSize;

using Rgb = std::array<float, 3>;
using Separable = float (*)(float backdrop, float layer);
using Whole = Rgb (*)(const Rgb& backdrop, const Rgb& layer);

float clamp01(float v) {
    return std::clamp(v, 0.0f, 1.0f);
}

// The separable modes, B(Cb, Cs) on straight colour (W3C 10.1 unless said).
float multiply(float b, float s) {
    return b * s;
}
float screen(float b, float s) {
    return b + s - b * s;
}
float darken(float b, float s) {
    return std::min(b, s);
}
float lighten(float b, float s) {
    return std::max(b, s);
}
float linearBurn(float b, float s) {
    return std::max(0.0f, b + s - 1.0f);
}
float linearDodge(float b, float s) {
    return std::min(1.0f, b + s);
}
// A white backdrop stays white under any layer, a black layer included (the reference's Burn).
float colorBurn(float b, float s) {
    if (b >= 1.0f)
        return 1.0f;
    if (s <= 0.0f)
        return 0.0f;
    return clamp01(1.0f - (1.0f - b + kDivisionGuard) / s);
}
// A black backdrop stays black under any layer, a white one included (the reference's Dodge).
float colorDodge(float b, float s) {
    if (b <= 0.0f)
        return 0.0f;
    if (s >= 1.0f)
        return 1.0f;
    return std::min(1.0f, b / (1.0f - s + kDivisionGuard));
}
float hardLight(float b, float s) {
    return s <= kMidGrey ? multiply(b, kHalfToWhole * s) : screen(b, kHalfToWhole * s - 1.0f);
}
float overlay(float b, float s) {
    return hardLight(s, b);
}
float softLight(float b, float s) {
    if (s <= kMidGrey)
        return b - (1.0f - kHalfToWhole * s) * b * (1.0f - b);
    const float d = b <= kSoftLightKnee ? ((kSoftLightCubic * b - kSoftLightSquare) * b + kSoftLightLinear) * b : std::sqrt(b);
    return b + (kHalfToWhole * s - 1.0f) * (d - b);
}
float pinLight(float b, float s) {
    return s <= kMidGrey ? std::min(b, kHalfToWhole * s) : std::max(b, kHalfToWhole * s - 1.0f);
}
float linearLight(float b, float s) {
    return clamp01(b + kHalfToWhole * s - 1.0f);
}
// Color Burn on the dark half and Color Dodge on the light, the layer doubled. Unlike Burn and Dodge it keeps the corners: a black
// layer burns even white to black, and a white one dodges even black to white (the reference's Burn/Dodge and Vivid Light).
float vividLight(float b, float s) {
    if (s <= kMidGrey) {
        const float twice = kHalfToWhole * s;
        if (twice <= 0.0f)
            return 0.0f;
        return b >= 1.0f ? 1.0f : clamp01(1.0f - (1.0f - b + kDivisionGuard) / twice);
    }
    const float lifted = kHalfToWhole * s - 1.0f;
    if (lifted >= 1.0f)
        return 1.0f;
    return b <= 0.0f ? 0.0f : std::min(1.0f, b / (1.0f - lifted + kDivisionGuard));
}
// White where backdrop and layer add up past white, black below. Where they add up to white, a layer below mid-grey gives white.
float hardMix(float b, float s) {
    const float over = b + s - (1.0f + kDivisionGuard);
    if (std::abs(over) <= kHardMixTie)
        return s < kMidGrey ? 1.0f : 0.0f;
    return over > 0.0f ? 1.0f : 0.0f;
}
float difference(float b, float s) {
    return std::abs(b - s);
}
float exclusion(float b, float s) {
    return b + s - kHalfToWhole * b * s;
}
float subtract(float b, float s) {
    return std::max(0.0f, b - s);
}
// A black backdrop stays black; any other under a black layer turns white.
float divide(float b, float s) {
    if (b <= 0.0f)
        return 0.0f;
    return s <= 0.0f ? 1.0f : std::min(1.0f, b / s);
}

// The reference's Hard Mix with a partly solid layer: a ramp through the step's own crossing, steeper as the layer is more solid,
// from the backdrop itself at no solidity to the step at full (fitted on the reference's solidity sheets: the slope is
// 1 / (1 - alpha) to 0.5 % on every row from alpha 32 to 240 of 255, and the crossing where backdrop and layer add up to white).
float hardMixRamp(float b, float s, float alpha) {
    if (alpha >= 1.0f)
        return hardMix(b, s);
    return clamp01((b - (1.0f + kDivisionGuard - s) * alpha) / (1.0f - alpha));
}

// The non-separable modes (W3C 10.2).
float luma(const Rgb& c) {
    return kLumaRed * c[0] + kLumaGreen * c[1] + kLumaBlue * c[2];
}

Rgb clipColor(Rgb c) {
    const float l = luma(c);
    const float lo = std::min({c[0], c[1], c[2]}), hi = std::max({c[0], c[1], c[2]});
    // Where the lightness itself has rounded to the edge of the range (a grey taken to black or white), the colour is that edge: W3C's
    // division would be by nothing.
    for (float& v : c) {
        if (lo < 0.0f)
            v = l <= 0.0f ? 0.0f : l + (v - l) * l / (l - lo);
        if (hi > 1.0f)
            v = l >= 1.0f ? 1.0f : l + (v - l) * (1.0f - l) / (hi - l);
        v = clamp01(v);
    }
    return c;
}

Rgb withLuma(Rgb c, float l) {
    const float shift = l - luma(c);
    for (float& v : c)
        v += shift;
    return clipColor(c);
}

float saturationOf(const Rgb& c) {
    return std::max({c[0], c[1], c[2]}) - std::min({c[0], c[1], c[2]});
}

// c's hue with saturation `sat`. A grey has no hue: W3C gives black, and the reference takes it as red, which `greyIsRed` does.
Rgb withSaturation(const Rgb& c, float sat, bool greyIsRed) {
    const float lo = std::min({c[0], c[1], c[2]}), range = std::max({c[0], c[1], c[2]}) - lo;
    if (range <= 0.0f)
        return greyIsRed ? Rgb{sat, 0.0f, 0.0f} : Rgb{};
    return {(c[0] - lo) * sat / range, (c[1] - lo) * sat / range, (c[2] - lo) * sat / range};
}

Rgb hue(const Rgb& b, const Rgb& s) {
    return withLuma(withSaturation(s, saturationOf(b), true), luma(b));
}
Rgb saturation(const Rgb& b, const Rgb& s) {
    return withLuma(withSaturation(b, saturationOf(s), false), luma(b));
}
Rgb color(const Rgb& b, const Rgb& s) {
    return withLuma(s, luma(b));
}
Rgb luminosity(const Rgb& b, const Rgb& s) {
    return withLuma(b, luma(s));
}
// The whole colour of whichever is darker, or lighter, never a mix of channels (the PDF reference's and Photoshop's Darker Color).
Rgb darkerColor(const Rgb& b, const Rgb& s) {
    return luma(s) < luma(b) ? s : b;
}
Rgb lighterColor(const Rgb& b, const Rgb& s) {
    return luma(s) > luma(b) ? s : b;
}

// What a pixel blend needs from both sides: straight colour and alpha, with the layer's alpha scaled by opacity.
struct Pair {
    Rgb layer, backdrop;
    float layerAlpha, backdropAlpha;
};

// False where the layer adds nothing (the backdrop stays) or lies over nothing (it shows as itself, and is written here).
bool readPair(const float* s, float opacity, float* d, Pair& p) {
    p.layerAlpha = s[3] * opacity;
    if (p.layerAlpha <= 0.0f)
        return false;
    p.backdropAlpha = d[3];
    if (p.backdropAlpha <= 0.0f) {
        for (int c = 0; c < 4; ++c)
            d[c] = s[c] * opacity;
        return false;
    }
    for (int c = 0; c < 3; ++c) {
        p.layer[static_cast<std::size_t>(c)] = std::min(1.0f, s[c] / s[3]);
        p.backdrop[static_cast<std::size_t>(c)] = std::min(1.0f, d[c] / p.backdropAlpha);
    }
    return true;
}

// The W3C's general formula: where both are solid the blend, where one is clear the other, and between them each part by its share.
void writeMixed(const float* s, float opacity, const Pair& p, const Rgb& blended, float* d) {
    const float a = p.layerAlpha, b = p.backdropAlpha;
    for (int c = 0; c < 3; ++c)
        d[c] = s[c] * opacity * (1.0f - b) + d[c] * (1.0f - a) + a * b * blended[static_cast<std::size_t>(c)];
    d[3] = a + b - a * b;
}

// The reference's own modes: over the backdrop's solid share the blend replaces the backdrop, the layer's solidity having gone
// into the blend already; over its clear share the layer shows as itself.
void writePushed(const float* s, float opacity, const Pair& p, const Rgb& blended, float* d) {
    const float a = p.layerAlpha, b = p.backdropAlpha;
    for (int c = 0; c < 3; ++c)
        d[c] = s[c] * opacity * (1.0f - b) + b * blended[static_cast<std::size_t>(c)];
    d[3] = a + b - a * b;
}

void normalSpan(const float* src, float opacity, float* dst, int n) {
    for (int i = 0; i < n; ++i, src += 4, dst += 4) {
        const float through = 1.0f - src[3] * opacity;
        for (int c = 0; c < 4; ++c)
            dst[c] = src[c] * opacity + dst[c] * through;
    }
}

template <Separable B> void mixSpan(const float* src, float opacity, float* dst, int n) {
    Pair p{};
    for (int i = 0; i < n; ++i, src += 4, dst += 4) {
        if (!readPair(src, opacity, dst, p))
            continue;
        writeMixed(src, opacity, p, {B(p.backdrop[0], p.layer[0]), B(p.backdrop[1], p.layer[1]), B(p.backdrop[2], p.layer[2])}, dst);
    }
}

template <Whole B> void mixWholeSpan(const float* src, float opacity, float* dst, int n) {
    Pair p{};
    for (int i = 0; i < n; ++i, src += 4, dst += 4)
        if (readPair(src, opacity, dst, p))
            writeMixed(src, opacity, p, B(p.backdrop, p.layer), dst);
}

// A partly solid layer acts as a solid one whose colour lies that much nearer `neutral`.
template <Separable B> void pushSpan(float neutral, const float* src, float opacity, float* dst, int n) {
    Pair p{};
    for (int i = 0; i < n; ++i, src += 4, dst += 4) {
        if (!readPair(src, opacity, dst, p))
            continue;
        Rgb blended{};
        for (std::size_t c = 0; c < 3; ++c)
            blended[c] = B(p.backdrop[c], neutral + (p.layer[c] - neutral) * p.layerAlpha);
        writePushed(src, opacity, p, blended, dst);
    }
}

void hardMixSpan(const float* src, float opacity, float* dst, int n) {
    Pair p{};
    for (int i = 0; i < n; ++i, src += 4, dst += 4) {
        if (!readPair(src, opacity, dst, p))
            continue;
        Rgb blended{};
        for (std::size_t c = 0; c < 3; ++c)
            blended[c] = hardMixRamp(p.backdrop[c], p.layer[c], p.layerAlpha);
        writePushed(src, opacity, p, blended, dst);
    }
}

}

void blendSpan(BlendMode mode, const float* src, float opacity, float* dst, int n) {
    using enum BlendMode;
    switch (mode) {
    case PassThrough:  // only a folder with clipped layers on it is blended as one layer, and then as Normal
    case Normal: normalSpan(src, opacity, dst, n); return;
    case Multiply: mixSpan<multiply>(src, opacity, dst, n); return;
    case Darken: mixSpan<darken>(src, opacity, dst, n); return;
    case DarkerColor: mixWholeSpan<darkerColor>(src, opacity, dst, n); return;
    case Deepen: pushSpan<linearBurn>(kNeutralWhite, src, opacity, dst, n); return;
    case Burn: pushSpan<colorBurn>(kNeutralWhite, src, opacity, dst, n); return;
    case LinearBurn: mixSpan<linearBurn>(src, opacity, dst, n); return;
    case ColorBurn: mixSpan<colorBurn>(src, opacity, dst, n); return;
    case Screen: mixSpan<screen>(src, opacity, dst, n); return;
    case Lighten: mixSpan<lighten>(src, opacity, dst, n); return;
    case LighterColor: mixWholeSpan<lighterColor>(src, opacity, dst, n); return;
    case Brighten: pushSpan<linearDodge>(kNeutralBlack, src, opacity, dst, n); return;
    case Dodge: pushSpan<colorDodge>(kNeutralBlack, src, opacity, dst, n); return;
    case LinearDodge: mixSpan<linearDodge>(src, opacity, dst, n); return;
    case ColorDodge: mixSpan<colorDodge>(src, opacity, dst, n); return;
    case Overlay: mixSpan<overlay>(src, opacity, dst, n); return;
    case SoftLight: mixSpan<softLight>(src, opacity, dst, n); return;
    case HardLight: mixSpan<hardLight>(src, opacity, dst, n); return;
    case PinLight: mixSpan<pinLight>(src, opacity, dst, n); return;
    case DeepenBrighten: pushSpan<linearLight>(kNeutralMid, src, opacity, dst, n); return;
    case BurnDodge: pushSpan<vividLight>(kNeutralMid, src, opacity, dst, n); return;
    case HardMix: hardMixSpan(src, opacity, dst, n); return;
    case LinearLight: mixSpan<linearLight>(src, opacity, dst, n); return;
    case VividLight: mixSpan<vividLight>(src, opacity, dst, n); return;
    case HardMixShape: mixSpan<hardMix>(src, opacity, dst, n); return;
    case Difference: pushSpan<difference>(kNeutralBlack, src, opacity, dst, n); return;
    case DifferenceShape: mixSpan<difference>(src, opacity, dst, n); return;
    case Exclude: mixSpan<exclusion>(src, opacity, dst, n); return;
    case Subtract: mixSpan<subtract>(src, opacity, dst, n); return;
    case Divide: mixSpan<divide>(src, opacity, dst, n); return;
    case Hue: mixWholeSpan<hue>(src, opacity, dst, n); return;
    case Saturation: mixWholeSpan<saturation>(src, opacity, dst, n); return;
    case Color: mixWholeSpan<color>(src, opacity, dst, n); return;
    case Luminosity: mixWholeSpan<luminosity>(src, opacity, dst, n); return;
    }
    normalSpan(src, opacity, dst, n);
}

bool coverageActsAsAlpha(BlendMode mode) {
    using enum BlendMode;
    switch (mode) {
    case Deepen:
    case Burn:
    case Brighten:
    case Dodge:
    case DeepenBrighten:
    case BurnDodge:
    case HardMix:
    case Difference: return false;
    default: return true;
    }
}

void crossFade(const float* before, const float* coverage, float amount, float* dst, int n) {
    for (int i = 0; i < n; ++i, before += 4, dst += 4) {
        const float k = coverage ? amount * coverage[i] : amount;
        for (int c = 0; c < 4; ++c)
            dst[c] = before[c] + (dst[c] - before[c]) * k;
    }
}

void blendSpanCovered(BlendMode mode, const float* src, float opacity, const float* coverage, float* dst, int n) {
    std::array<float, kChunk * 4> before{};
    for (int start = 0; start < n; start += kChunk) {
        const int count = std::min(kChunk, n - start);
        float* d = dst + start * 4;
        std::copy(d, d + count * 4, before.begin());
        blendSpan(mode, src + start * 4, opacity, d, count);
        crossFade(before.data(), coverage + start, 1.0f, d, count);
    }
}

void clipSpan(BlendMode mode, const float* src, float opacity, const float* coverage, float* base, int n) {
    // The base's own colour, solid, takes the blend; its alpha is laid back on after.
    std::array<float, kChunk * 4> solid{};
    for (int start = 0; start < n; start += kChunk) {
        const int count = std::min(kChunk, n - start);
        float* b = base + start * 4;
        for (int i = 0; i < count; ++i) {
            const float alpha = b[i * 4 + 3];
            for (int ch = 0; ch < 3; ++ch)
                solid[static_cast<std::size_t>(i * 4 + ch)] = alpha > 0.0f ? std::min(1.0f, b[i * 4 + ch] / alpha) : 0.0f;
            solid[static_cast<std::size_t>(i * 4 + 3)] = 1.0f;
        }
        if (coverage)
            blendSpanCovered(mode, src + start * 4, opacity, coverage + start, solid.data(), count);
        else
            blendSpan(mode, src + start * 4, opacity, solid.data(), count);
        for (int i = 0; i < count; ++i)
            for (int ch = 0; ch < 3; ++ch)
                b[i * 4 + ch] = solid[static_cast<std::size_t>(i * 4 + ch)] * b[i * 4 + 3];
    }
}

}
