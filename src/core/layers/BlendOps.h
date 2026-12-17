#pragma once

#include "core/layers/BlendMode.h"

namespace doodlebold::blend {

// All of these work on premultiplied float RGBA in 0..1, interleaved, n pixels, in place in the last buffer. opacity scales the
// source alpha, and acts exactly as the layer's own alpha does. docs/brush-engine/blend-ops.md gives each mode's source.

// Composites the source pixels onto the destination in the layer's mode (BlendMode.h).
void blendSpan(BlendMode mode, const float* src, float opacity, float* dst, int n);

// Whether a coverage below 1 (a layer mask) does to this mode just what the same share of the layer's alpha does. True for the
// modes that mix evenly with the layer's solidity. Those that push less where the layer is less solid (Deepen, Brighten, ...) mix
// their finished result with the backdrop instead: blendSpanCovered.
bool coverageActsAsAlpha(BlendMode mode);

// blendSpan, then each pixel mixed from the backdrop as it was towards the result by coverage[i] (0..1), as a layer mask does.
void blendSpanCovered(BlendMode mode, const float* src, float opacity, const float* coverage, float* dst, int n);

// A clipped layer onto its base: the source blends in its mode onto the base's own colour, as if the base were solid there, and the
// base keeps its alpha. coverage, when not null, mixes from the base as it was, as blendSpanCovered does. The compositor lays a
// Normal clipped layer with no coverage by its own source-atop loop, as it always has; this gives the same result to float rounding.
void clipSpan(BlendMode mode, const float* src, float opacity, const float* coverage, float* base, int n);

// Mixes from `before` towards dst by amount times coverage[i] (coverage may be null: 1): a Pass Through folder's opacity and mask.
void crossFade(const float* before, const float* coverage, float amount, float* dst, int n);

}
