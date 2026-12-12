// Part of DabTip.cpp, which includes it where it stands: whole stamps, the AVX2 marks, skirts, passes and the Marker's stamps.

namespace {

// Eight pixels' four channels, as Premultiplied in memory, turned into four channels of eight pixels, and back.
void loadEight(const Premultiplied* from, __m256 (&channels)[4]) {
    __m128 lo[4], hi[4];
    for (int i = 0; i < 4; ++i) {
        lo[i] = _mm_loadu_ps(from[i].data());
        hi[i] = _mm_loadu_ps(from[i + 4].data());
    }
    _MM_TRANSPOSE4_PS(lo[0], lo[1], lo[2], lo[3]);
    _MM_TRANSPOSE4_PS(hi[0], hi[1], hi[2], hi[3]);
    for (int c = 0; c < 4; ++c)
        channels[c] = _mm256_set_m128(hi[c], lo[c]);
}

void storeEight(const __m256 (&channels)[4], Premultiplied* to) {
    __m128 lo[4], hi[4];
    for (int c = 0; c < 4; ++c) {
        lo[c] = _mm256_castps256_ps128(channels[c]);
        hi[c] = _mm256_extractf128_ps(channels[c], 1);
    }
    _MM_TRANSPOSE4_PS(lo[0], lo[1], lo[2], lo[3]);
    _MM_TRANSPOSE4_PS(hi[0], hi[1], hi[2], hi[3]);
    for (int i = 0; i < 4; ++i) {
        _mm_storeu_ps(to[i].data(), lo[i]);
        _mm_storeu_ps(to[i + 4].data(), hi[i]);
    }
}

// The per-pixel Marker's showing over eight pixels of a row at once, the steps of showMarkerPixel's showing in each lane where it
// takes the colour it carries: alpha the higher of what's under's and the opacity times `scale` (or with !ceilingOnly, the opacity
// laid over what's under); the colour `straight`, or where something is under, from what's under's toward it by
// the opacity over the whole opacity (at least kLeastReadableAlpha), held to 1, or all of it where that is kWhollyCovered; written as
// writePixel. `under`, `opacities` and `wholes` are the eight pixels'. Worked out a channel to a register, eight pixels in each, then
// written two pixels a step, one in each half of a register.
void markerShowEight(Channel* px, const Premultiplied* under, const float* opacities, const float* wholes, const float* straight,
                     float scale, bool ceilingOnly) {
    const __m256 zero = _mm256_setzero_ps(), one = _mm256_set1_ps(1.0f);
    const __m256 least = _mm256_set1_ps(kLeastReadableAlpha);
    __m256 was[4];
    loadEight(under, was);
    const __m256 opacity = _mm256_loadu_ps(opacities);
    const __m256 laid = _mm256_mul_ps(opacity, _mm256_set1_ps(scale));
    const __m256 alpha =
        ceilingOnly ? _mm256_max_ps(was[3], laid)
                    : _mm256_add_ps(was[3], _mm256_mul_ps(_mm256_mul_ps(_mm256_sub_ps(one, was[3]), opacity), _mm256_set1_ps(scale)));
    __m256 shown[4];
    for (std::size_t c = 0; c < 3; ++c)
        shown[c] = _mm256_mul_ps(_mm256_set1_ps(straight[c]), alpha);
    shown[3] = alpha;
    const __m256 overLanes = _mm256_cmp_ps(was[3], least, _CMP_GT_OQ);
    if (_mm256_movemask_ps(overLanes) != 0) {  // something under some of them: their share of the colour
        const __m256 whole = _mm256_loadu_ps(wholes);
        const __m256 share = _mm256_blendv_ps(_mm256_min_ps(_mm256_div_ps(opacity, _mm256_max_ps(whole, least)), one), one,
                                              _mm256_cmp_ps(whole, _mm256_set1_ps(kWhollyCovered), _CMP_EQ_OQ));
        for (std::size_t c = 0; c < 3; ++c) {
            const __m256 from = _mm256_div_ps(was[c], was[3]);  // what's under, straight; where nothing is, unused
            const __m256 colour = _mm256_set1_ps(straight[c]);
            const __m256 over = _mm256_mul_ps(_mm256_add_ps(from, _mm256_mul_ps(_mm256_sub_ps(colour, from), share)), alpha);
            shown[c] = _mm256_blendv_ps(shown[c], over, overLanes);
        }
    }
    alignas(32) Premultiplied out[kWideLanes];
    storeEight(shown, out);
    const __m256 channelOne = _mm256_set1_ps(static_cast<float>(kChannelOne)), half = _mm256_set1_ps(0.5f);
    for (int k = 0; k < kWideLanes; k += 2) {
        const __m256 two = _mm256_loadu_ps(out[k].data());  // pixels k and k + 1, four floats each
        const __m256 rounded = _mm256_add_ps(_mm256_mul_ps(_mm256_min_ps(_mm256_max_ps(two, zero), one), channelOne), half);
        const __m256i whole = _mm256_cvttps_epi32(_mm256_min_ps(rounded, _mm256_permute_ps(rounded, 0xFF)));  // no channel above its alpha
        _mm_storeu_si128(reinterpret_cast<__m128i*>(px + k * 4),
                         _mm256_castsi256_si128(_mm256_permute4x64_epi64(_mm256_packus_epi32(whole, whole), 0x08)));
    }
}
}

// Water Color's eight pixels: as showEight, but what's under is the record's own numbers, and melts first toward the dab's blur by the
// melt read between the columns, as the scalar read-back does it, lane by lane in the same order.
bool DabPainter::showEightWet(Laying& laying, const std::vector<GridColumn>& columns, const std::vector<char>& sharp, int fromLeft,
                              std::size_t index, int intoTile, const Premultiplied* blurred) const {
    Reach& reach = *laying.reach;
    const int cell = m_gridCell, shift = std::countr_zero(static_cast<unsigned>(cell));
    const float perCell = 1.0f / static_cast<float>(cell);
    const __m256 shape = _mm256_loadu_ps(reach.shape.data() + index);
    if (_mm256_movemask_ps(_mm256_cmp_ps(shape, _mm256_set1_ps(1.0f), _CMP_LT_OQ)) != 0)
        return false;
    if (_mm256_movemask_ps(_mm256_cmp_ps(_mm256_loadu_ps(reach.fineValue.data() + index), _mm256_setzero_ps(), _CMP_NEQ_OQ)) != 0)
        return false;
    std::uint64_t anySharp = 0;
    std::memcpy(&anySharp, sharp.data() + fromLeft, sizeof anySharp);
    if (anySharp != 0)
        return false;
    // Each lane reads the columns either side of its own cell: one pair for all eight where the points are at least eight apart, and on a
    // closer grid a pair a cell, each read between in the same steps.
    alignas(32) float fxs[kWideLanes];
    alignas(32) float aw[kWideLanes], bw[kWideLanes], ac[kWideLanes], bc[kWideLanes], am[kWideLanes], bm[kWideLanes];
    alignas(32) float ak[4][kWideLanes], bk[4][kWideLanes];
    for (int i = 0; i < kWideLanes; ++i) {
        const std::size_t g = static_cast<std::size_t>((intoTile + i) >> shift);
        const GridColumn& c0 = columns[g];
        const GridColumn& c1 = columns[g + 1];
        if (!c0.whole || !c1.whole)
            return false;
        fxs[i] = static_cast<float>((intoTile + i) & (cell - 1)) * perCell;
        aw[i] = c0.weight, bw[i] = c1.weight, ac[i] = c0.cover, bc[i] = c1.cover, am[i] = c0.melt, bm[i] = c1.melt;
        for (std::size_t c = 0; c < 4; ++c)
            ak[c][i] = c0.kept[c], bk[c][i] = c1.kept[c];
    }
    const __m256 vwb = _mm256_load_ps(fxs), vwa = _mm256_sub_ps(_mm256_set1_ps(1.0f), vwb);
    const auto between = [&](const float* a, const float* b) { return blendEachLane(vwa, vwb, a, b); };
    const __m256 weight = between(aw, bw);
    if (_mm256_movemask_ps(_mm256_cmp_ps(weight, _mm256_set1_ps(kAllReached), _CMP_LT_OQ)) != 0)
        return false;
    const __m256 over = _mm256_div_ps(_mm256_set1_ps(1.0f), weight);
    const __m256 cover = _mm256_mul_ps(between(ac, bc), over);
    const __m256 coverage = _mm256_mul_ps(_mm256_mul_ps(_mm256_set1_ps(m_paint.opacity), shape), cover);
    __m256 u[4];
    loadEight(reach.under.data() + index, u);
    if (blurred) {
        const __m256 melt = between(am, bm);
        __m256 b[4];
        loadEight(blurred, b);
        for (int c = 0; c < 4; ++c)
            u[c] = _mm256_add_ps(u[c], _mm256_mul_ps(_mm256_sub_ps(b[c], u[c]), melt));
        storeEight(u, reach.under.data() + index);
    }
    __m256 o[4];
    for (int c = 0; c < 4; ++c) {
        const __m256 kept = _mm256_mul_ps(between(ak[c], bk[c]), over);
        o[c] = _mm256_add_ps(u[c], _mm256_mul_ps(_mm256_sub_ps(kept, u[c]), coverage));
    }
    if (!m_mixing.transparentColour) {  // a colour never thins what's there, as shown() has it
        const __m256 thinner =
            _mm256_and_ps(_mm256_cmp_ps(o[3], u[3], _CMP_LT_OQ), _mm256_cmp_ps(o[3], _mm256_set1_ps(kLeastShownAlpha), _CMP_GT_OQ));
        if (_mm256_movemask_ps(thinner) != 0) {
            const __m256 up = _mm256_div_ps(u[3], o[3]);
            for (__m256& v : o)
                v = _mm256_blendv_ps(v, _mm256_mul_ps(v, up), thinner);
        }
    }
    const __m256 one = _mm256_set1_ps(1.0f), scale = _mm256_set1_ps(static_cast<float>(kChannelOne)), half = _mm256_set1_ps(0.5f);
    __m256 t[4];
    for (int c = 0; c < 4; ++c)
        t[c] = _mm256_add_ps(_mm256_mul_ps(_mm256_min_ps(_mm256_max_ps(o[c], _mm256_setzero_ps()), one), scale), half);
    for (int c = 0; c < 3; ++c)
        t[c] = _mm256_min_ps(t[c], t[3]);
    constexpr int kHalfRange = 32768;
    const __m128i bias = _mm_set1_epi32(kHalfRange), flip = _mm_set1_epi16(static_cast<short>(kHalfRange));
    const auto pack = [&](__m128 p, __m128 q) {
        const __m128i ip = _mm_sub_epi32(_mm_cvttps_epi32(p), bias), iq = _mm_sub_epi32(_mm_cvttps_epi32(q), bias);
        return _mm_xor_si128(_mm_packs_epi32(ip, iq), flip);
    };
    Channel* px = laying.tile->px.data() + index * 4;
    for (int h = 0; h < 2; ++h) {
        __m128 q[4];
        for (int c = 0; c < 4; ++c)
            q[c] = h == 0 ? _mm256_castps256_ps128(t[c]) : _mm256_extractf128_ps(t[c], 1);
        _MM_TRANSPOSE4_PS(q[0], q[1], q[2], q[3]);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(px + h * 16), pack(q[0], q[1]));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(px + h * 16 + 8), pack(q[2], q[3]));
    }
    return true;
}

// A Marker pixel's opacity climbs toward each stamp's own, its ceiling, times how much of the pixel it covers, and never past it, nor
// down, so it never goes past Density and the stroke never lightens what it laid. A firm stamp gets there at once, so where pressure
// falls the strength steps down; a light one climbs a share of the way, its share of Density, so a light touch
// and a tap lay little. Below full Density no stamp climbs more than Density of the way, so a stroke approaches Density from below,
// as the M2 case has it. Going over its own stroke, it's already
// there, so it doesn't darken, while a second stroke lays over the first. Over paint its colour shows as strongly as its stamps'
// opacities have built up, so a firm touch goes in at full strength and a light one shows what's under.
// What each stamp adds to a pixel where its mark is whole, as dabMark works it out with paint 1 and shape 1.
void DabPainter::prepareWholeStamps(const std::deque<Stamp>& stamps, const Dab& dab, PreparedStamps& into) {
    into.whole.assign(dab.count, WholeStamp{});
    for (std::size_t k = 0; k < dab.count; ++k) {
        const Stamp& stamp = stamps[dab.first + k];
        WholeStamp& whole = into.whole[k];
        whole.frame = PixelFrame(stamp.centre);
        // A form's picture isn't even inside, so no part of it is whole.
        const float reach = stamp.formReach > 0.0f ? 0.0f : static_cast<float>(solidReach(stamps, dab.first + k)) - kSolidMargin;
        whole.solidSquared = reach > 0.0f ? reach * reach : -1.0f;
        whole.outsideSquared = (layReachOf(stamp) + kSolidMargin) * (layReachOf(stamp) + kSolidMargin);
        const float skirtReach = std::max(reachOf(stamp), stamp.formReach);
        whole.reachSquared = (skirtReach + kSolidMargin) * (skirtReach + kSolidMargin);
        const StampMark mark{1.0f, 1.0f, 0.0f};
        whole.paint = densityOf(stamp.opacity, mark.paint) * mark.shape;
        if (m_mixing.outlineAlongPath)
            whole.along = &alongTable(std::max(double(stamp.rampWidth), 1.0) /
                                      std::max(double(stamp.radius), 1e-3));  // its core's outline is whole anyway
        else if (m_mixing.passLength > 0.0)
            whole.passed = -maths::log1p(-std::min(mark.shape, kMostPassedShape)) *
                           static_cast<float>(stamp.step / (m_mixing.passLength * outerOf(stamp)));
    }
    if (m_tip.skirtNeighbours <= 0)
        return;
    const auto around = static_cast<std::size_t>(m_tip.skirtNeighbours);
    into.aroundFirst = dab.first >= around ? dab.first - around : 0;
    const std::size_t end = std::min(dab.first + dab.count + around, stamps.size());
    into.around.assign(end - into.aroundFirst, AroundStamp{});
    for (std::size_t i = into.aroundFirst; i < end; ++i) {
        const Stamp& stamp = stamps[i];
        AroundStamp& at = into.around[i - into.aroundFirst];
        at.frame = PixelFrame(stamp.centre);
        // A ramp's outline is whole its width in from its outer end (rampAt); a blurred one, or one thinner than a pixel, nowhere exactly.
        const float whole = outerOf(stamp) - std::max(stamp.rampWidth, 1.0f) - kSolidMargin;
        at.wholeSquared = stamp.edgeBlur <= 0.0f && stamp.radius * 2.0f >= 1.0f && whole > 0.0f ? whole * whole : -1.0f;
        at.outerSquared = outerOf(stamp) * outerOf(stamp);
    }
}

// Whether markEight can stand for dabMark over this band: a skirted tip on the grid whose stamps around the dab have plain outlines,
// no rim, no paint ramp and no evening, as the Brush's 5th Shape's, and no more of them than its arrays hold.
bool DabPainter::marksInLanes(const std::vector<BandStamp>& band) const {
    if (m_tip.skirtNeighbours <= 0 || m_gridCell <= kGridOne || m_mixing.outlineAlongPath || band.size() > kMostSkirtedBand ||
        m_prepared.around.size() > kMostSkirtedBand)
        return false;
    for (std::size_t at = m_prepared.aroundFirst; at < m_prepared.aroundFirst + m_prepared.around.size(); ++at) {
        const Stamp& stamp = m_stamps[at];
        if (stamp.edgeBlur > 0.0f || stamp.band > 1.0f || stamp.paintRamp > 0.0f || stamp.chordRadius > 0.0f)
            return false;
    }
    return true;
}

namespace {

// std::max, std::min and std::clamp lane by lane, keeping which operand they return when the two are equal.
__m256 laneMax(__m256 a, __m256 b) {
    return _mm256_blendv_ps(a, b, _mm256_cmp_ps(a, b, _CMP_LT_OQ));
}
__m256 laneMin(__m256 a, __m256 b) {
    return _mm256_blendv_ps(a, b, _mm256_cmp_ps(b, a, _CMP_LT_OQ));
}
__m256 laneClamp(__m256 v, __m256 low, __m256 high) {
    return _mm256_blendv_ps(_mm256_blendv_ps(v, high, _mm256_cmp_ps(high, v, _CMP_LT_OQ)), low, _mm256_cmp_ps(v, low, _CMP_LT_OQ));
}
// rampAt and outlineShareOf for a stamp with a plain outline (no blur).
__m256 laneRamp(const Stamp& stamp, __m256 in) {
    const __m256 t = laneMin(_mm256_div_ps(in, _mm256_set1_ps(std::max(stamp.rampWidth, 1.0f))), _mm256_set1_ps(1.0f));
    const __m256 eased =
        stamp.easedRamp ? _mm256_mul_ps(_mm256_mul_ps(t, t), _mm256_sub_ps(_mm256_set1_ps(3.0f), _mm256_mul_ps(_mm256_set1_ps(2.0f), t)))
                        : t;
    return laneMin(eased, _mm256_set1_ps(stamp.radius * 2.0f));
}
__m256 laneOutline(const Stamp& stamp, __m256 distance) {
    const float outer = outerOf(stamp);
    const __m256 ramp = laneRamp(stamp, _mm256_sub_ps(_mm256_set1_ps(outer), distance));
    return _mm256_andnot_ps(_mm256_cmp_ps(distance, _mm256_set1_ps(outer), _CMP_GE_OQ), ramp);
}
// A frame's dx at eight pixels of a row from x, `stride` px apart.
__m256 laneDx(const PixelFrame& frame, int x, int stride) {
    alignas(32) float dx[kWideLanes];
    for (int l = 0; l < kWideLanes; ++l)
        dx[l] = frame.dx(x + l * stride);
    return _mm256_load_ps(dx);
}

}

// dabMark at eight pixels of a row from x, `stride` px apart, without passes, for a band marksInLanes allows: each lane takes dabMark's
// and skirtAt's steps on its pixel, in the same order, adding nothing where they add nothing, so each gives what one at a time does:
// neighbouring marked pixels, or a row's grid points.
void DabPainter::markEight(const Dab& dab, int x, int y, const std::vector<BandStamp>& band, StampMark* out, int stride,
                           const char* cutWhole) const {
    const __m256 zero = _mm256_setzero_ps(), one = _mm256_set1_ps(1.0f);
    __m256 paint = zero, shape = zero;
    // Plain arrays: GCC drops __m256's alignment attributes when it is a template argument, as in std::array.
    __m256 distances[kMostSkirtedBand];  // squared; for a stamp whole over the band, unused
    for (std::size_t j = 0; j < band.size(); ++j) {
        const std::size_t k = band[j].k, i = dab.first + k;
        const WholeStamp& whole = m_prepared.whole[k];
        const Stamp& stamp = m_stamps[i];
        if (band[j].whole && band[j].unevened) {
            paint = _mm256_add_ps(paint, _mm256_set1_ps(whole.paint));
            shape = laneMax(shape, one);
            continue;
        }
        const __m256 dx = laneDx(whole.frame, x, stride);
        const float dy = whole.frame.dy(y);
        const __m256 squared = _mm256_add_ps(_mm256_mul_ps(dx, dx), _mm256_set1_ps(dy * dy));
        distances[j] = squared;
        const __m256 inside = _mm256_cmp_ps(squared, _mm256_set1_ps(whole.outsideSquared), _CMP_LT_OQ);
        const __m256 solid = _mm256_and_ps(inside, _mm256_cmp_ps(squared, _mm256_set1_ps(whole.solidSquared), _CMP_LT_OQ));
        // Past its solid reach: stampMark, with no rim and no paint ramp, lays paint 1 and its ramp as its outline, inside its outer end.
        const __m256 distance = _mm256_sqrt_ps(squared);
        const float outer = outerOf(stamp);
        const __m256 ramp = laneRamp(stamp, _mm256_sub_ps(_mm256_set1_ps(outer), distance));
        const __m256 marked =
            _mm256_andnot_ps(solid, _mm256_and_ps(_mm256_and_ps(inside, _mm256_cmp_ps(distance, _mm256_set1_ps(outer), _CMP_LT_OQ)),
                                                  _mm256_cmp_ps(ramp, zero, _CMP_GT_OQ)));
        const __m256 laid = _mm256_mul_ps(_mm256_mul_ps(_mm256_set1_ps(densityOf(stamp.opacity, 1.0f)), ramp), one);
        const __m256 term = _mm256_blendv_ps(_mm256_and_ps(marked, laid), _mm256_mul_ps(_mm256_set1_ps(whole.paint), one), solid);
        paint = _mm256_add_ps(paint, term);
        shape = _mm256_blendv_ps(_mm256_blendv_ps(shape, laneMax(shape, ramp), marked), laneMax(shape, one), solid);
    }
    // skirtAt: the outlines of the stamps around at these pixels, how deep each lies inside them, and the skirt's ramps; not needed
    // where every stamp's cut is whole over the band.
    const auto around = static_cast<std::size_t>(m_tip.skirtNeighbours);
    const std::size_t aroundEnd = m_prepared.aroundFirst + m_prepared.around.size();
    const float cell = static_cast<float>(m_gridCell), spareIn = kSharpCells * cell + kSharpInsideSpare, width = kSkirtCutRampCells * cell;
    __m256 outlines[kMostSkirtedBand], deep[kMostSkirtedBand], ramps[kMostSkirtedBand];
    bool needsAround = false;
    for (std::size_t j = 0; j < band.size() && !needsAround; ++j)
        needsAround = !(band[j].whole && band[j].unevened) && !(cutWhole && cutWhole[j]);
    for (std::size_t at = m_prepared.aroundFirst; at < aroundEnd && needsAround; ++at) {
        const AroundStamp& near = m_prepared.around[at - m_prepared.aroundFirst];
        const Stamp& stamp = m_stamps[at];
        const __m256 dx = laneDx(near.frame, x, stride);
        const float dy = near.frame.dy(y);
        const __m256 squared = _mm256_add_ps(_mm256_mul_ps(dx, dx), _mm256_set1_ps(dy * dy));
        const __m256 distance = _mm256_sqrt_ps(squared);
        const __m256 partial = laneOutline(stamp, distance);
        const __m256 whole = _mm256_cmp_ps(squared, _mm256_set1_ps(near.wholeSquared), _CMP_LT_OQ);
        const __m256 none = _mm256_cmp_ps(squared, _mm256_set1_ps(near.outerSquared), _CMP_GE_OQ);
        outlines[at - m_prepared.aroundFirst] = _mm256_blendv_ps(_mm256_andnot_ps(none, partial), one, whole);
        const float inner = outerOf(stamp) - spareIn;
        deep[at - m_prepared.aroundFirst] = inner > 0.0f ? _mm256_cmp_ps(squared, _mm256_set1_ps(inner * inner), _CMP_LT_OQ) : zero;
        ramps[at - m_prepared.aroundFirst] =
            laneClamp(_mm256_add_ps(_mm256_div_ps(_mm256_sub_ps(_mm256_set1_ps(outerOf(stamp)), distance), _mm256_set1_ps(width)),
                                    _mm256_set1_ps(0.5f)),
                      zero, one);
    }
    __m256 added = zero;
    for (std::size_t j = 0; j < band.size(); ++j) {
        if (band[j].whole && band[j].unevened)
            continue;  // whole over the band
        const std::size_t k = band[j].k, i = dab.first + k;
        const WholeStamp& whole = m_prepared.whole[k];
        const Stamp& stamp = m_stamps[i];
        const __m256 squared = distances[j];
        __m256 valid = _mm256_and_ps(_mm256_cmp_ps(squared, _mm256_set1_ps(whole.reachSquared), _CMP_LT_OQ),
                                     _mm256_cmp_ps(squared, _mm256_set1_ps(whole.solidSquared), _CMP_GE_OQ));
        if (_mm256_movemask_ps(valid) == 0)
            continue;
        const __m256 distance = _mm256_sqrt_ps(squared);
        alignas(32) float outside[kWideLanes], shares[kWideLanes];
        _mm256_store_ps(outside, _mm256_sub_ps(distance, _mm256_set1_ps(stamp.radius)));
        for (int l = 0; l < kWideLanes; ++l)
            shares[l] = skirtShare(stamp, outside[l]);
        const __m256 share = _mm256_load_ps(shares), own = laneOutline(stamp, distance);
        valid = _mm256_andnot_ps(_mm256_cmp_ps(share, own, _CMP_LE_OQ), valid);
        if (_mm256_movemask_ps(valid) == 0)
            continue;
        if (cutWhole && cutWhole[j]) {  // its cut, and the ramp in its place, are whole over the band
            const __m256 adds = _mm256_and_ps(valid, _mm256_cmp_ps(share, own, _CMP_GT_OQ));
            added = _mm256_add_ps(
                added, _mm256_and_ps(adds, _mm256_mul_ps(_mm256_set1_ps(whole.paint), _mm256_sub_ps(_mm256_mul_ps(share, one), own))));
            const __m256 raises = _mm256_andnot_ps(_mm256_cmp_ps(_mm256_mul_ps(share, one), own, _CMP_LE_OQ), valid);
            shape = _mm256_blendv_ps(shape, laneMax(shape, one), raises);
            continue;
        }
        __m256 most = zero, ramp = zero, inside = zero;
        for (std::size_t step = 1; step <= around; ++step) {
            if (i >= m_prepared.aroundFirst + step)
                most = laneMax(most, outlines[i - step - m_prepared.aroundFirst]);
            if (i + step < aroundEnd)
                most = laneMax(most, outlines[i + step - m_prepared.aroundFirst]);
            for (const std::size_t at : {i - step, i + step})
                if (at >= m_prepared.aroundFirst && at < aroundEnd)
                    ramp = laneMax(ramp, ramps[at - m_prepared.aroundFirst]);
        }
        for (std::size_t at = m_prepared.aroundFirst; at < aroundEnd; ++at)
            if (at + around < i || at > i + around)
                inside = _mm256_or_ps(inside, deep[at - m_prepared.aroundFirst]);
        const __m256 cut = _mm256_blendv_ps(most, ramp, inside);
        const __m256 cutShare = _mm256_mul_ps(share, cut);
        const __m256 adds = _mm256_and_ps(valid, _mm256_cmp_ps(cutShare, own, _CMP_GT_OQ));
        added = _mm256_add_ps(added, _mm256_and_ps(adds, _mm256_mul_ps(_mm256_set1_ps(whole.paint), _mm256_sub_ps(cutShare, own))));
        const __m256 raises = _mm256_andnot_ps(_mm256_cmp_ps(_mm256_mul_ps(share, most), own, _CMP_LE_OQ), valid);
        shape = _mm256_blendv_ps(shape, laneMax(shape, most), raises);
    }
    paint = _mm256_add_ps(paint, added);
    alignas(32) float paints[kWideLanes], shapes[kWideLanes];
    _mm256_store_ps(paints, paint);
    _mm256_store_ps(shapes, shape);
    for (int l = 0; l < kWideLanes; ++l)
        out[l] = StampMark{paints[l], shapes[l], 0.0f};
}

// For each band stamp, whether its skirt's cut is whole at every pixel of the rect: the rect lies inside the whole outline of one of its
// neighbours, and inside it by half the skirt's ramp, so the ramp in the cut's place is whole too; each by kSkirtWholeSpare, as
// the band test
// keeps.
std::vector<char> DabPainter::cutsWholeOver(const Dab& dab, const std::vector<BandStamp>& band, const QRect& rect) const {
    std::vector<char> whole(band.size(), 0);
    const auto around = static_cast<std::size_t>(m_tip.skirtNeighbours);
    const float halfRamp = kSkirtCutRampCells * static_cast<float>(m_gridCell) / 2.0f;
    for (std::size_t j = 0; j < band.size(); ++j) {
        const std::size_t i = dab.first + band[j].k;
        for (std::size_t at = m_prepared.aroundFirst; at < m_prepared.aroundFirst + m_prepared.around.size() && !whole[j]; ++at) {
            if (at == i || at + around < i || at > i + around || m_prepared.around[at - m_prepared.aroundFirst].wholeSquared <= 0.0f)
                continue;
            const AroundStamp& near = m_prepared.around[at - m_prepared.aroundFirst];
            const float r = std::min(std::sqrt(near.wholeSquared), outerOf(m_stamps[at]) - halfRamp) - kSkirtWholeSpare;
            if (r <= 0.0f)
                continue;
            bool inside = true;
            for (const int cx : {rect.left(), rect.right()})
                for (const int cy : {rect.top(), rect.bottom()}) {
                    const float dx = near.frame.dx(cx), dy = near.frame.dy(cy);
                    inside = inside && dx * dx + dy * dy < r * r;
                }
            whole[j] = inside;
        }
    }
    return whole;
}

float DabPainter::outlineAround(const std::deque<Stamp>& stamps, const PreparedStamps& prepared, std::size_t i, int x, int y) const {
    const AroundStamp& at = prepared.around[i - prepared.aroundFirst];
    const float dx = at.frame.dx(x), dy = at.frame.dy(y), distanceSquared = dx * dx + dy * dy;
    if (distanceSquared < at.wholeSquared)
        return 1.0f;
    if (distanceSquared >= at.outerSquared)
        return 0.0f;
    return outlineShareOf(stamps[i], std::sqrt(distanceSquared));
}

bool DabPainter::skirtRaisesWhole(const Dab& dab, const std::vector<BandStamp>& band, const QRect& rect) const {
    const auto around = static_cast<std::size_t>(m_tip.skirtNeighbours);
    const std::size_t aroundEnd = m_prepared.aroundFirst + m_prepared.around.size();
    // Whether every pixel of the rect lies within `squared` of a frame's centre: a disc holds a rect when it holds its four corners.
    const auto holds = [&](const PixelFrame& frame, float squared) {
        for (const int x : {rect.left(), rect.right()})
            for (const int y : {rect.top(), rect.bottom()}) {
                const float dx = frame.dx(x), dy = frame.dy(y);
                if (dx * dx + dy * dy >= squared)
                    return false;
            }
        return true;
    };
    for (const BandStamp& stamp : band) {
        const std::size_t i = dab.first + stamp.k;
        // Inside its reach by a pixel, where its skirt's share is still above none however the table rounds; skirtAt asks less.
        const float inside = reachOf(m_stamps[i]) - kSkirtWholeSpare;
        if (inside <= 0.0f || !holds(m_prepared.whole[stamp.k].frame, inside * inside))
            continue;
        for (std::size_t step = 1; step <= around; ++step)
            for (const std::size_t j : {i >= m_prepared.aroundFirst + step ? i - step : aroundEnd, i + step})
                if (j < aroundEnd && m_prepared.around[j - m_prepared.aroundFirst].wholeSquared > 0.0f) {
                    // Wholly inside its outline by a pixel, so no rounding of a pixel's distance takes one past it where the corners aren't.
                    const float whole = std::sqrt(m_prepared.around[j - m_prepared.aroundFirst].wholeSquared) - kSkirtWholeSpare;
                    if (whole > 0.0f && holds(m_prepared.around[j - m_prepared.aroundFirst].frame, whole * whole))
                        return true;
                }
    }
    return false;
}

float DabPainter::skirtAt(const Dab& dab, int x, int y, const std::vector<BandStamp>* band, float& outline, bool outlineOnly,
                          const float* distancesSquared) const {
    return skirtAt(m_stamps, m_prepared, dab, x, y, band, outline, outlineOnly, distancesSquared);
}

float DabPainter::skirtAt(const std::deque<Stamp>& stamps, const PreparedStamps& prepared, const Dab& dab, int x, int y,
                          const std::vector<BandStamp>* band, float& outline, bool outlineOnly, const float* distancesSquared) const {
    float added = 0.0f;
    const std::size_t count = band ? band->size() : dab.count;
    const auto around = static_cast<std::size_t>(m_tip.skirtNeighbours);
    const std::size_t aroundEnd = prepared.aroundFirst + prepared.around.size();
    // The outlines of the stamps around, as worked out for this pixel; below 0 not yet. Past its room they're worked out each time.
    std::array<float, kMostSkirtedBand> known;
    std::fill_n(known.begin(), std::min(prepared.around.size(), known.size()), -1.0f);
    for (std::size_t j = 0; j < count; ++j) {
        const std::size_t k = band ? (*band)[j].k : j;
        const std::size_t i = dab.first + k;
        const WholeStamp& whole = prepared.whole[k];
        float distanceSquared = 0.0f;
        if (distancesSquared) {
            distanceSquared = distancesSquared[j];
            if (distanceSquared < 0.0f)
                continue;  // whole over the band
        } else {
            const float dx = whole.frame.dx(x), dy = whole.frame.dy(y);
            distanceSquared = dx * dx + dy * dy;
        }
        if (distanceSquared >= whole.reachSquared || distanceSquared < whole.solidSquared)
            continue;  // past its skirt, or where its own outline is whole, which no skirt passes
        const Stamp& stamp = stamps[i];
        const float distance = std::sqrt(distanceSquared);
        const float share = skirtShare(stamp, distance - stamp.radius), own = outlineShareOf(stamp, distance);
        if (share <= own)
            continue;
        // The most of the outlines around it, nearest first, which mostly cover whole. A dab's stamps share most of theirs, so each is
        // worked out once for the pixel.
        const auto outlineOf = [&](std::size_t at) {
            if (at - prepared.aroundFirst >= known.size())
                return outlineAround(stamps, prepared, at, x, y);
            float& kept = known[at - prepared.aroundFirst];
            if (kept < 0.0f)
                kept = outlineAround(stamps, prepared, at, x, y);
            return kept;
        };
        float most = 0.0f;
        for (std::size_t step = 1; step <= around && most < 1.0f; ++step) {
            if (i >= prepared.aroundFirst + step)
                most = std::max(most, outlineOf(i - step));
            if (i + step < aroundEnd && most < 1.0f)
                most = std::max(most, outlineOf(i + step));
        }
        // Deep inside a stamp around the dab that isn't one of its neighbours, where markSkirtedEdges marks nothing, the cut is the
        // neighbours' outlines as a ramp the grid can read; nearer the stroke's side it's the step, as before.
        float cut = most;
        if (!outlineOnly && m_gridCell > kGridOne) {  // a pixel apart, every pixel is worked out and the step is kept
            const float cell = static_cast<float>(m_gridCell), spareIn = kSharpCells * cell + kSharpInsideSpare;
            bool deep = false;
            for (std::size_t at = prepared.aroundFirst; at < aroundEnd && !deep; ++at)
                if (at + around < i || at > i + around) {
                    const AroundStamp& other = prepared.around[at - prepared.aroundFirst];
                    const float dx = other.frame.dx(x), dy = other.frame.dy(y), inner = outerOf(stamps[at]) - spareIn;
                    deep = inner > 0.0f && dx * dx + dy * dy < inner * inner;
                }
            if (deep) {
                const float width = kSkirtCutRampCells * cell;
                cut = 0.0f;
                for (std::size_t step = 1; step <= around; ++step)
                    for (const std::size_t at : {i - step, i + step})
                        if (at >= prepared.aroundFirst && at < aroundEnd) {
                            const AroundStamp& near = prepared.around[at - prepared.aroundFirst];
                            const float dx = near.frame.dx(x), dy = near.frame.dy(y);
                            cut =
                                std::max(cut, std::clamp((outerOf(stamps[at]) - std::sqrt(dx * dx + dy * dy)) / width + 0.5f, 0.0f, 1.0f));
                        }
            }
        }
        if (share * cut > own)
            added += whole.paint * (share * cut - own);
        if (share * most <= own)
            continue;
        outline = std::max(outline, most);
        if (outlineOnly && outline >= 1.0f)
            break;  // no stamp can raise it further
    }
    return added;
}

namespace {

// The most StampTip::skirtNeighbours markSkirtedEdges keeps room for on each side, in arrays on the stack. Chosen as a little over
// twice the fitted 3 (kBrushSkirtNeighbours), so a refit trying 4 to 8 needs no change; past it the stamps further along would be left
// out of the marking, so a fit past 8 must raise it.
constexpr int kMostSkirtNeighbours = 8;  // 3 and up paint the same, 2 leaves the third out (6.7 levels at 4000 px)

struct Span {
    float from = 0.0f, to = 0.0f;  // px along a row
};

// The part of a row a ring from `inner` to `outer` px round a centre covers, the centre `at` along the row and `dy` off it: none, one
// span, or two either side of a hole.
int ringOnRow(float at, float dy, float inner, float outer, std::array<Span, 2>& out) {
    if (std::abs(dy) >= outer)
        return 0;
    const float far = std::sqrt(outer * outer - dy * dy);
    if (std::abs(dy) >= inner) {
        out[0] = {at - far, at + far};
        return 1;
    }
    const float near = std::sqrt(inner * inner - dy * dy);
    out[0] = {at - far, at - near};
    out[1] = {at + near, at + far};
    return 2;
}

}

// A skirted stamp's mark is smooth wherever a stamp around it covers whole, as its skirt shows all of itself there, so the grid can
// read it. Elsewhere across its skirt and its own outline's edge, its mark steps at its own outline and at those of the stamps around
// it, which show its skirt or don't: those rings are worked out per pixel.
void DabPainter::markSkirtedEdges(const Dab& dab, const BandStamp& band, int y, int left, int right, std::vector<char>& sharp) const {
    const float cell = static_cast<float>(m_gridCell);
    const float spareOut = kSharpOutsideCells * cell, spareIn = kSharpCells * cell + kSharpInsideSpare;
    const std::size_t i = dab.first + band.k;
    const auto around = static_cast<std::size_t>(std::min(m_tip.skirtNeighbours, kMostSkirtNeighbours));
    const std::size_t from = i >= m_prepared.aroundFirst + around ? i - around : m_prepared.aroundFirst;
    const std::size_t to = std::min(i + around + 1, m_prepared.aroundFirst + m_prepared.around.size());
    const auto placeOf = [&](std::size_t j, float& at, float& dy) {
        const PixelFrame& frame = m_prepared.around[j - m_prepared.aroundFirst].frame;
        at = 0.0f -
             frame.dx(0);  // where dx is 0, counted from the canvas's left edge, so the same pixels are marked however a row is bounded
        dy = frame.dy(y);
    };
    float at = 0.0f, dy = 0.0f;
    placeOf(i, at, dy);
    std::array<Span, 2> zone;
    const int zones = ringOnRow(at, dy, std::max(outerOf(m_stamps[i]) - spareIn, 0.0f), reachOf(m_stamps[i]) + spareOut, zone);
    // Nothing to mark on this tile's part of the row unless the zone comes into it, as `mark` below rounds.
    const auto missesRow = [&](const Span& span) {
        return static_cast<int>(std::floor(span.from)) > right || static_cast<int>(std::ceil(span.to)) < left;
    };
    if (zones == 0 || (missesRow(zone[0]) && (zones == 1 || missesRow(zone[1]))))
        return;
    // The rings' parts inside the zone that come into this tile's part of the row; the stamps' whole insides are left out only if any do.
    std::array<Span, 2 * 2 * (2 * kMostSkirtNeighbours + 1)> pieces;
    int pieceCount = 0;
    for (std::size_t j = from; j < to; ++j) {
        float atJ = 0.0f, dyJ = 0.0f;
        placeOf(j, atJ, dyJ);
        const float outer = outerOf(m_stamps[j]);
        std::array<Span, 2> ring;
        const int rings = ringOnRow(atJ, dyJ, std::max(outer - spareIn, 0.0f), outer + spareOut, ring);
        for (int r = 0; r < rings; ++r)
            for (int z = 0; z < zones; ++z) {
                const Span piece{std::max(ring[static_cast<std::size_t>(r)].from, zone[static_cast<std::size_t>(z)].from),
                                 std::min(ring[static_cast<std::size_t>(r)].to, zone[static_cast<std::size_t>(z)].to)};
                if (piece.from < piece.to && !missesRow(piece))
                    pieces[static_cast<std::size_t>(pieceCount++)] = piece;
            }
    }
    if (pieceCount == 0)
        return;
    // The deep insides of the stamps around it, and of the dab's other stamps, where its cut is a ramp the grid reads. Past the
    // room for them, a stamp's inside is marked too, which works the same pixels out exactly.
    std::array<Span, kMostSkirtedBand + 2 * kMostSkirtNeighbours> deep;
    int deeps = 0;
    for (std::size_t j = m_prepared.aroundFirst;
         j < m_prepared.aroundFirst + m_prepared.around.size() && deeps < static_cast<int>(deep.size()); ++j) {
        const float inner = outerOf(m_stamps[j]) - spareIn;
        float atJ = 0.0f, dyJ = 0.0f;
        placeOf(j, atJ, dyJ);
        if (j != i && inner > 0.0f && std::abs(dyJ) < inner) {
            const float half = std::sqrt(inner * inner - dyJ * dyJ);
            deep[static_cast<std::size_t>(deeps++)] = {atJ - half, atJ + half};
        }
    }
    std::sort(deep.begin(), deep.begin() + deeps, [](const Span& a, const Span& b) { return a.from < b.from; });
    const auto mark = [&](float a, float b) {
        const int first = std::max(left, static_cast<int>(std::floor(a))), last = std::min(right, static_cast<int>(std::ceil(b)));
        for (int px = first; px <= last; ++px)
            sharp[static_cast<std::size_t>(px - left)] = 1;
    };
    for (int p = 0; p < pieceCount; ++p) {
        const float a = pieces[static_cast<std::size_t>(p)].from, b = pieces[static_cast<std::size_t>(p)].to;
        float now = a;  // what's left of a to b, past the deep spans before it
        for (int d = 0; d < deeps && now < b; ++d) {
            const Span& covered = deep[static_cast<std::size_t>(d)];
            if (covered.to <= now)
                continue;
            if (covered.from >= b)
                break;
            if (covered.from > now)
                mark(now, covered.from);
            now = std::max(now, covered.to);
        }
        if (now < b)
            mark(now, b);
    }
}

// The outline a stamp lays along the path, f, so that a straight pass of such stamps, f added up over the path, gives each pixel the
// stamp's own side profile, F(d) = -ln(1 - shape) at d from the path, up to kAlongKneeShape: f is F's inverse Abel transform,
// f(r) = -1/pi times the integral from r out of F'(d) / sqrt(d^2 - r^2), taken along the line through r as the integral over t of
// -F'(sqrt(r^2 + t^2)) / sqrt(r^2 + t^2). The shape is the eased ramp of `ratio` of the radius, centred on it (rampAt); here the radius is
// 1, and f is kept at kAlongSamples places from the centre out to the ramp's outer end, each the middle of its share.
const std::vector<float>& DabPainter::alongTable(double ratio) {
    const int key = static_cast<int>(std::lround(ratio * kAlongRatioSteps));
    auto [found, made] = m_alongTables.try_emplace(key);
    if (!made)
        return found->second;
    const double width = static_cast<double>(key) / kAlongRatioSteps;
    const double outer = 1.0 + width / 2.0;
    const auto eased = [](double t) { return t * t * (3.0 - 2.0 * t); };
    double low = 0.0, high = 1.0;  // the knee: where the eased ramp reaches kAlongKneeShape, by halving
    for (int i = 0; i < kAlongSteps; ++i)
        (eased((low + high) / 2.0) < kAlongKneeShape ? low : high) = (low + high) / 2.0;
    const double knee = low;
    // -F'(d): the ramp's slope over what's left uncovered, S'(t) / (1 - S(t)) / width, with t = (outer - d) / width, and past the
    // knee its slope there.
    const auto slope = [&](double d) {
        const double t = std::min(std::max((outer - d) / width, 0.0), knee);
        return 6.0 * t * (1.0 - t) / (1.0 - eased(t)) / width;  // 6 t (1 - t) is the smoothstep's slope
    };
    std::vector<float>& table = found->second;
    table.resize(kAlongSamples);
    for (int k = 0; k < kAlongSamples; ++k) {
        const double r = outer * (k + 0.5) / kAlongSamples;
        const double reach = std::sqrt(std::max(outer * outer - r * r, 0.0));
        const double step = reach / kAlongSteps;
        double sum = 0.0;
        for (int j = 0; j < kAlongSteps; ++j) {
            const double t = (j + 0.5) * step;
            const double d = maths::hypot(r, t);
            sum += slope(d) / d;
        }
        table[static_cast<std::size_t>(k)] = static_cast<float>(sum * step / std::numbers::pi);
    }
    return table;
}

void DabPainter::addPasses(Reach& reach, std::size_t index, float passes) const {
    if (m_mixing.passLength <= 0.0 && !m_mixing.outlineAlongPath)
        return;
    reach.passed[index] += passes;
    // Only where it changes, as every write to a shape: a tile whose shape is all 1 shares the read-only array of ones
    // (shareSettledColumns), and writing a 1 there again crashed a dab coming back over it.
    if (m_mixing.outlineAlongPath && reach.passed[index] >= kWholeAlongPasses && reach.shape[index] < 1.0f)
        reach.shape[index] = 1.0f;
}

float DabPainter::passOf(const Stamp& stamp, const WholeStamp& whole, float distance, float shape) const {
    if (!m_mixing.outlineAlongPath) {
        // A pass of the soft edge, -ln(1 - shape), for the share of a pass length of path this stamp stands for.
        const float pass = -keptLog1p<0>(-std::min(shape, kMostPassedShape));
        return pass * static_cast<float>(stamp.step / (m_mixing.passLength * outerOf(stamp)));
    }
    if (!whole.along)
        return 0.0f;
    const float place = distance / outerOf(stamp) * static_cast<float>(kAlongSamples) - 0.5f;
    const std::vector<float>& table = *whole.along;
    const float at = std::clamp(place, 0.0f, static_cast<float>(kAlongSamples - 1));
    const auto low = static_cast<std::size_t>(at);
    const std::size_t high = std::min(low + 1, table.size() - 1);
    const float f = lerp(table[low], table[high], at - static_cast<float>(low));
    return f / std::max(stamp.radius, 1e-3f) * static_cast<float>(stamp.step);
}

// A whole mark, paint 1 and shape 1, covers the pixel fully, so there what a stamp lays is the dab's own number for it.
void DabPainter::prepareMarkerStamps(const Dab& dab, const Premultiplied& paint) {
    m_markerStamps.assign(dab.count, MarkerStamp{});
    m_markerBlot = s_markerShortcuts.load(std::memory_order_relaxed) && m_tip.form && m_tip.form->fixedToCanvas();
    for (std::size_t k = 0; k < dab.count; ++k) {
        const Stamp& stamp = m_stamps[dab.first + k];
        MarkerStamp& prepared = m_markerStamps[k];
        prepared.frame = PixelFrame(stamp.centre);
        prepared.opacity = stamp.opacity;
        const double diameter = std::max(2.0 * static_cast<double>(stamp.radius), 1.0);
        const double atEdge =
            kMarkerSpacingDiameter + (kMarkerSpacingDiameterFirm - kMarkerSpacingDiameter) * std::clamp(m_tip.edge, 0, 4) / 4.0;
        const double perOld = kMarkerStampsPerOldStamp * std::max(maths::pow(diameter / atEdge, -kMarkerSpacingPower), kMarkerSpacingLeast);
        prepared.weight = static_cast<float>(stamp.weight / perOld);  // the event-laid Marker doesn't climb
        const float own = stamp.opacity;
        const float weight = prepared.weight;
        const float reach = stamp.formReach > 0.0f ? 0.0f : static_cast<float>(solidReach(m_stamps, dab.first + k)) - kSolidMargin;
        prepared.solidSquared = reach > 0.0f ? reach * reach : -1.0f;
        prepared.outsideSquared = (layReachOf(stamp) + kSolidMargin) * (layReachOf(stamp) + kSolidMargin);
        // Its step toward its top is the pressure's share of Density, per stamp at its old spacing (overStep spreads it over the
        // kMarkerStampsPerOldStamp stamps that stand for one now), where its top is that share squared: the reference's. A
        // click's one stamp is one whole stamp, under the stroke's own top. It replaced kMarkerClimb, 3 times the top, and
        // was kept.
        const float shareOfDensity = std::sqrt(std::clamp(own / std::max(float(m_tip.density), 1e-6f), 0.0f, 1.0f));
        prepared.climb = overStep(std::min(float(m_tip.density) * shareOfDensity, 1.0f), stamp.click ? 1.0f : weight);
        prepared.body = m_mixing.keepsBodyColour ? std::min(1.0f, own / std::max(float(m_firmest), kLeastFirmest)) : 1.0f;
        const float cover = 1.0f;
        prepared.colourWhole = overStep(std::min(1.0f, cover * own * kMarkerColourStrength), weight);
        prepared.laidWhole = densityOf(1.0f, std::min(cover, kMostMarkerCover)) * weight * prepared.body;
        if (m_markerBlot)
            prepared.coneReach = StampForm::blotConeReach(stamp.nominalRadius > 0.0f ? stamp.nominalRadius : stamp.radius);
    }
    m_markerTop = 0.0f;
    for (const MarkerStamp& prepared : m_markerStamps)
        m_markerTop = std::max(m_markerTop, prepared.opacity);
    for (std::size_t c = 0; c < 3; ++c)
        m_markerColour[c] = paint[3] > kLeastReadableAlpha ? paint[c] / paint[3] : 0.0f;
    float laid = 0.0f;
    for (const MarkerStamp& prepared : m_markerStamps)
        laid += prepared.laidWhole;
    m_meltAllWhole = std::min(-maths::expm1(-laid) * m_melt, 1.0f);
}

// Where a pixel's whole opacity is kept: in its tile's record, laid pixel by pixel; none on the grid.
float* DabPainter::wholeAt(Reach& reach, std::size_t index) {
    return reach.whole.data() ? reach.whole.data() + index : nullptr;
}

void DabPainter::layMarkerPixel(const Dab& dab, const Premultiplied& paint, Laying& laying, int x, int y, MarkerClimb* climb,
                                const std::vector<BandStamp>& band) const {
    const std::size_t index = static_cast<std::size_t>(indexIn(laying.coord, x, y));
    Reach& reach = *laying.reach;
    layMarkerAt(dab, paint, laying, index,
                MarkerRecord{reach.value[index], reach.shape[index], reach.held[index], reach.paint[index], wholeAt(reach, index)}, x, y,
                climb, band);
}

// No stamp may be whole by its round outline, which layMarkerAt lays without the map; and each stamp's numbers must fit the row's lanes.
bool DabPainter::blotRowsApply(const std::vector<BandStamp>& band) const {
    if (!m_markerBlot || band.size() > kMostBlotRowStamps)
        return false;
    return std::all_of(band.begin(), band.end(), [&](const BandStamp& s) { return !s.whole && m_markerStamps[s.k].solidSquared < 0.0f; });
}

namespace {

// StampForm::blotShapeOver at eight pixels, its single operations in its order: the cone, 1 less the distance's share of its reach, at
// least 0; what's left of it once the picture has eaten, through the window from `foot`, `span` wide, held to 0 to 1; 0 where the cone
// is.
__m256 blotShapeLanes(__m256 distance, __m256 coneReach, __m256 eaten, __m256 foot, __m256 span) {
    const __m256 zero = _mm256_setzero_ps(), one = _mm256_set1_ps(1.0f);
    const __m256 cone = _mm256_max_ps(_mm256_sub_ps(one, _mm256_div_ps(distance, coneReach)), zero);
    const __m256 through = _mm256_min_ps(_mm256_max_ps(_mm256_div_ps(_mm256_sub_ps(_mm256_sub_ps(cone, eaten), foot), span), zero), one);
    return _mm256_blendv_ps(through, zero, _mm256_cmp_ps(cone, zero, _CMP_LE_OQ));
}

}

// Each stamp of the band in layMarkerAt's order, its squared distance, what settles it and, where it isn't settled, its blot worked out
// for eight pixels with the single operations a pixel alone takes (the file has no fused multiply-add). A stamp whose blot is 1 there,
// settled as whole or not, has the mark {1, 1, 0} on every Shape, as the Marker's blot is held inside no round outline
// (blotOutlineMark), and adds its kept numbers to the pixels it covers. Every other mark covers its blot, as markerBlotMark's does;
// its densities are worked out eight at once and the rest a pixel at a time. No pixel's numbers read another's, so each comes out as
// layMarkerAt gives it. A row's last pixels, fewer than eight, are layMarkerAt's own.
void DabPainter::layBlotMarkerRow(const Dab& dab, const Premultiplied& paint, Laying& laying, int y, int left, int right,
                                  const std::vector<BandStamp>& band) const {
    if (left > right || band.empty())
        return;  // no stamp over the band: every pixel lays nothing
    Reach& reach = *laying.reach;
    const StampForm::BlotWindow window = blotWindow();
    const std::size_t count = band.size();
    struct RowStamp {
        __m256i wholeX;
        __m256 toPixelX, dySquared, outsideSquared, coneReach, own, climb, colourWhole, laidWhole;
    };
    std::array<RowStamp, kMostBlotRowStamps> row;
    for (std::size_t j = 0; j < count; ++j) {
        const MarkerStamp& prepared = m_markerStamps[band[j].k];
        const float dy = prepared.frame.dy(y);
        row[j] = {_mm256_set1_epi32(prepared.frame.wholeX()),
                  _mm256_set1_ps(prepared.frame.toPixelX()),
                  _mm256_set1_ps(dy * dy),
                  _mm256_set1_ps(prepared.outsideSquared),
                  _mm256_set1_ps(prepared.coneReach),
                  _mm256_set1_ps(prepared.opacity),
                  _mm256_set1_ps(prepared.climb),
                  _mm256_set1_ps(prepared.colourWhole),
                  _mm256_set1_ps(prepared.laidWhole)};
    }
    const __m256 zero = _mm256_setzero_ps(), one = _mm256_set1_ps(1.0f);
    const float windowFoot = StampForm::blotWindowFoot(m_tip.edge, window);
    const __m256 foot = _mm256_set1_ps(windowFoot), span = _mm256_set1_ps(StampForm::blotWindowTop(m_tip.edge, window) - windowFoot);
    const __m256i lanes = _mm256_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7);
    const bool ownColour = paint[3] > kLeastReadableAlpha;  // what each pixel's record.paint is set to where it lays
    alignas(32) float opacities[kWideLanes], strengths[kWideLanes], wholes[kWideLanes], laids[kWideLanes];
    // The map read for all the row's blocks of eight before the first, the row lying within one tile: a block's eight numbers then come
    // back from writes long done. Read block by block, each load of eight waited on the eight writes just before it.
    const int blocks = (right - left + 1) / kWideLanes * kWideLanes;
    alignas(32) std::array<float, Tile::kSize> eaten, nothingFrom, wholeTo;
    blotSureRowOf(left, y, blocks, window, eaten.data(), nothingFrom.data(), wholeTo.data());
    int x = left;
    for (; x + kWideLanes - 1 <= right; x += kWideLanes) {
        const std::size_t index = static_cast<std::size_t>(indexIn(laying.coord, x, y));
        const std::size_t block = static_cast<std::size_t>(x - left);
        const __m256 nothingShare = _mm256_load_ps(nothingFrom.data() + block), wholeShare = _mm256_load_ps(wholeTo.data() + block);
        // BlotSure::settle's two tests of the share alone: nothing anywhere, whole nowhere.
        const __m256 someReach = _mm256_cmp_ps(nothingShare, zero, _CMP_GT_OQ), someWhole = _mm256_cmp_ps(wholeShare, zero, _CMP_GT_OQ);
        __m256 opacity = _mm256_loadu_ps(reach.value.data() + index), strength = _mm256_loadu_ps(reach.shape.data() + index), laid = zero;
        // A tile with nothing under keeps no whole opacity (Reach::whole): its pixels are never shown over paint.
        __m256 wholeOpacity = reach.whole.owned() ? _mm256_loadu_ps(reach.whole.data() + index) : zero;
        const __m256i xs = _mm256_add_epi32(_mm256_set1_epi32(x), lanes);
        for (std::size_t j = 0; j < count; ++j) {
            const RowStamp& s = row[j];
            const __m256 dx = _mm256_add_ps(_mm256_cvtepi32_ps(_mm256_sub_epi32(xs, s.wholeX)), s.toPixelX);  // PixelFrame::dx
            const __m256 distanceSquared = _mm256_add_ps(_mm256_mul_ps(dx, dx), s.dySquared);
            const __m256 nothingAt = _mm256_mul_ps(s.coneReach, nothingShare);
            const __m256 reaches = _mm256_and_ps(_mm256_and_ps(_mm256_cmp_ps(distanceSquared, s.outsideSquared, _CMP_LT_OQ), someReach),
                                                 _mm256_cmp_ps(distanceSquared, _mm256_mul_ps(nothingAt, nothingAt), _CMP_LT_OQ));
            const int reachBits = _mm256_movemask_ps(reaches);
            if (reachBits == 0)
                continue;  // past its outline, or settled as nothing, at all eight
            const __m256 wholeAt = _mm256_mul_ps(s.coneReach, wholeShare);
            const __m256 whole = _mm256_and_ps(
                reaches, _mm256_and_ps(someWhole, _mm256_cmp_ps(distanceSquared, _mm256_mul_ps(wholeAt, wholeAt), _CMP_LE_OQ)));
            // A stamp settled as whole has the blot 1 (markerBlotMark); one not settled, blotShapeOver's, from its distance.
            const bool unsure = (reachBits & ~_mm256_movemask_ps(whole)) != 0;
            const __m256 blot = unsure ? _mm256_blendv_ps(blotShapeLanes(_mm256_sqrt_ps(distanceSquared), s.coneReach,
                                                                         _mm256_load_ps(eaten.data() + block), foot, span),
                                                          one, whole)
                                       : one;
            const __m256 keptMask = _mm256_and_ps(reaches, _mm256_cmp_ps(blot, one, _CMP_EQ_OQ));
            const int keptBits = _mm256_movemask_ps(keptMask);
            if (keptBits != 0) {  // addMarkerStamp's three steps for a full mark, cover 1, so own · cover is own
                const __m256 climbed = _mm256_add_ps(opacity, _mm256_mul_ps(_mm256_max_ps(_mm256_sub_ps(s.own, opacity), zero), s.climb));
                const __m256 stronger = _mm256_add_ps(strength, _mm256_mul_ps(_mm256_sub_ps(one, strength), s.colourWhole));
                const __m256 wholeClimbed = _mm256_set1_ps(kWhollyCovered);  // a full mark covers wholly
                const __m256 more = _mm256_add_ps(laid, s.laidWhole);
                opacity = _mm256_blendv_ps(opacity, climbed, keptMask);
                strength = _mm256_blendv_ps(strength, stronger, keptMask);
                wholeOpacity = _mm256_blendv_ps(wholeOpacity, wholeClimbed, keptMask);
                laid = _mm256_blendv_ps(laid, more, keptMask);
            }
            // A blot of 0 is a mark of 0 (blotOutlineMark), which lays nothing.
            const int oneAtATime = reachBits & ~keptBits & _mm256_movemask_ps(_mm256_cmp_ps(blot, zero, _CMP_GT_OQ));
            if (oneAtATime == 0)
                continue;
            _mm256_store_ps(opacities, opacity);
            _mm256_store_ps(strengths, strength);
            _mm256_store_ps(wholes, wholeOpacity);
            _mm256_store_ps(laids, laid);
            // The Marker's blotOutlineMark is paint 1 and shape the blot where the blot is over 0, so the cover, 1 · blot, is the blot.
            // Its density is worked out for the eight at once, the lanes not laid here unread.
            alignas(32) float covers[kWideLanes], held[kWideLanes], densities[kWideLanes];
            _mm256_store_ps(covers, blot);
            // std::min(cover, kMostMarkerCover), as addMarkerStamp holds it: _mm256_min_ps(a, b) is a < b ? a : b
            _mm256_store_ps(held, _mm256_min_ps(_mm256_set1_ps(kMostMarkerCover), blot));
            densityOfEight(held, densities);
            const MarkerStamp& prepared = m_markerStamps[band[j].k];
            for (int lane = 0; lane < kWideLanes; ++lane) {
                if ((oneAtATime >> lane & 1) == 0)
                    continue;
                addMarkerStampOf(prepared, covers[lane], covers[lane] == 1.0f, densities[lane], opacities[lane], strengths[lane],
                                 wholes[lane], laids[lane]);
            }
            opacity = _mm256_load_ps(opacities);
            strength = _mm256_load_ps(strengths);
            wholeOpacity = _mm256_load_ps(wholes);
            laid = _mm256_load_ps(laids);
        }
        const int laidBits = _mm256_movemask_ps(_mm256_cmp_ps(laid, zero, _CMP_GT_OQ));
        if (laidBits == 0)
            continue;
        _mm256_store_ps(opacities, opacity);
        _mm256_store_ps(strengths, strength);
        _mm256_store_ps(wholes, wholeOpacity);
        _mm256_store_ps(laids, laid);
        // Where all eight lay and take the colour the Marker carries (showMarkerPixel's first two cases), each keeps its numbers and
        // the eight are shown at once; else one at a time.
        const bool showEight =
            laidBits == kAllLanes && ownColour && _mm256_movemask_ps(_mm256_cmp_ps(strength, zero, _CMP_GT_OQ)) == kAllLanes;
        for (int lane = 0; lane < kWideLanes; ++lane) {
            if ((laidBits >> lane & 1) == 0)
                continue;
            const std::size_t at = index + static_cast<std::size_t>(lane);
            const MarkerRecord record{reach.value[at], reach.shape[at], reach.held[at], reach.paint[at], wholeAt(reach, at)};
            // Every stamp of the band reaches its pixels by its outline, never whole by it, so not every stamp is whole (allWhole).
            if (showEight)
                keepMarkerPixel(paint, laying, at, record, x + lane, y, opacities[lane], strengths[lane], wholes[lane], laids[lane], false);
            else
                showMarkerPixel(paint, laying, at, record, x + lane, y, opacities[lane], strengths[lane], wholes[lane], laids[lane], false);
        }
        if (showEight)
            markerShowEight(laying.tile->px.data() + index * 4, reach.under.data() + index, opacities, wholes, m_markerColour.data(),
                            m_paint.opacity, m_mixing.ceilingOnly);
    }
    for (; x <= right; ++x)
        layMarkerPixel(dab, paint, laying, x, y, nullptr, band);
}

void DabPainter::fillBlotSure(const Dab& dab) {
    const StampForm& form = *m_tip.form;
    BlotSureRepeat& repeat = m_blotSure;
    if (repeat.filled.empty()) {  // the stroke's first dab
        const std::int64_t pixels = std::int64_t{form.repeatWidth()} * form.repeatHeight();
        if (pixels > kMostBlotSurePixels)
            return;  // too large to keep: each dab reads the map
        repeat.width = form.repeatWidth();
        repeat.height = form.repeatHeight();
        // left unset, as only filled rows are read
        repeat.eaten = std::make_unique_for_overwrite<float[]>(static_cast<std::size_t>(pixels));
        repeat.nothingFrom = std::make_unique_for_overwrite<float[]>(static_cast<std::size_t>(pixels));
        repeat.wholeTo = std::make_unique_for_overwrite<float[]>(static_cast<std::size_t>(pixels));
        repeat.filled.assign(static_cast<std::size_t>(repeat.height), 0);
    }
    std::vector<int> rows;
    for (int y = dab.area.top(); y <= dab.area.bottom(); ++y) {
        const int row = ((y % repeat.height) + repeat.height) % repeat.height;
        if (!repeat.filled[static_cast<std::size_t>(row)]) {
            repeat.filled[static_cast<std::size_t>(row)] = 1;
            rows.push_back(row);
        }
    }
    const StampForm::BlotWindow window = blotWindow();
    const auto fillRow = [&](int i) {
        const int row = rows[static_cast<std::size_t>(i)];
        const std::size_t at = static_cast<std::size_t>(row) * static_cast<std::size_t>(repeat.width);
        form.blotSureRow(0, row, repeat.width, m_tip.edge, window, repeat.eaten.get() + at, repeat.nothingFrom.get() + at,
                         repeat.wholeTo.get() + at);
    };
    if (m_onWorkers && rows.size() > 1)
        WorkerPool::forStrokes().run(static_cast<int>(rows.size()), fillRow);
    else
        for (int i = 0; i < static_cast<int>(rows.size()); ++i)
            fillRow(i);
}

void DabPainter::blotSureRowOf(int x, int y, int count, StampForm::BlotWindow window, float* eaten, float* nothingFrom,
                               float* wholeTo) const {
    const BlotSureRepeat& repeat = m_blotSure;
    const int row = repeat.height > 0 ? ((y % repeat.height) + repeat.height) % repeat.height : 0;
    if (repeat.filled.empty() || !repeat.filled[static_cast<std::size_t>(row)]) {
        m_tip.form->blotSureRow(x, y, count, m_tip.edge, window, eaten, nothingFrom, wholeTo);
        return;
    }
    const std::size_t at = static_cast<std::size_t>(row) * static_cast<std::size_t>(repeat.width);
    int from = ((x % repeat.width) + repeat.width) % repeat.width;
    for (int done = 0; done < count;) {  // the row read on past the repeat's right edge goes on from its left
        const int run = std::min(count - done, repeat.width - from);
        std::copy_n(repeat.eaten.get() + at + from, run, eaten + done);
        std::copy_n(repeat.nothingFrom.get() + at + from, run, nothingFrom + done);
        std::copy_n(repeat.wholeTo.get() + at + from, run, wholeTo + done);
        done += run;
        from = 0;
    }
}

// formedMark for the Marker's stamp with a blot map, `distanceSquared` px² from the pixel, where the picture eats `eaten`
// (StampForm::BlotSure): with `wholeBlot`, one blotSureAt has settled as whole, which needs no blotShapeOver.
StampMark DabPainter::markerBlotMark(const Stamp& stamp, float distanceSquared, float eaten, bool wholeBlot,
                                     StampForm::BlotWindow window) const {
    const float distance = std::sqrt(distanceSquared);
    const float blot = wholeBlot ? 1.0f
                                 : StampForm::blotShapeOver(distance, stamp.nominalRadius > 0.0f ? stamp.nominalRadius : stamp.radius,
                                                            eaten, m_tip.edge, window);
    return blotOutlineMark(stamp, distance, blot);
}

// The pixel at `index` of the laying's tile, its numbers kept in `record`.
void DabPainter::layMarkerAt(const Dab& dab, const Premultiplied& paint, Laying& laying, std::size_t index, const MarkerRecord& record,
                             int x, int y, MarkerClimb* climb, const std::vector<BandStamp>& band) const {
    float opacity = record.value;
    float strength = record.shape;
    float wholeOpacity = record.whole ? *record.whole : 0.0f;  // on the grid none is kept: it climbs from nothing, unread
    const float opacityBefore = opacity, strengthBefore = strength, wholeBefore = wholeOpacity;
    float laid = 0.0f;
    bool allWhole = band.size() == dab.count;  // a stamp not over the band lays nothing at this pixel
    // Where every stamp is whole, what the stamps do depends only on the pixel's opacity and strength, and neighbours usually have the
    // same: the last pixel's answer is kept, the same numbers.
    const bool knownClimb = climb && climb->valid && std::bit_cast<std::uint32_t>(opacity) == climb->inOpacity &&
                            std::bit_cast<std::uint32_t>(strength) == climb->inStrength &&
                            std::bit_cast<std::uint32_t>(wholeOpacity) == climb->inWhole;
    // With a blot map, what the picture eats is the pixel's, the same for every stamp: read once, at the first stamp that reaches it.
    const StampForm::BlotWindow window = m_markerBlot ? blotWindow() : StampForm::BlotWindow::Mixing;
    StampForm::BlotSure sure;
    bool sureRead = false;
    if (knownClimb) {
        opacity = climb->outOpacity;
        strength = climb->outStrength;
        wholeOpacity = climb->outWhole;
        laid = climb->laid;
    } else {
        for (const BandStamp& stamp : band) {
            const std::size_t i = dab.first + stamp.k;
            const MarkerStamp& prepared = m_markerStamps[stamp.k];
            float distanceSquared = 0.0f;
            bool whole = true;
            if (!stamp.whole) {
                const float dx = prepared.frame.dx(x), dy = prepared.frame.dy(y);
                distanceSquared = dx * dx + dy * dy;
                if (distanceSquared >= prepared.outsideSquared) {
                    allWhole = false;  // past its outline: it lays nothing there
                    continue;
                }
                whole = distanceSquared < prepared.solidSquared;
                allWhole = allWhole && whole;
            }
            StampMark mark;
            if (whole) {
                mark = StampMark{1.0f, 1.0f, 0.0f};
            } else if (m_markerBlot) {
                if (!sureRead) {
                    m_tip.form->blotSureAt(x, y, m_tip.edge, window, sure);
                    sureRead = true;
                }
                const StampForm::BlotSettled settled = sure.settle(distanceSquared, prepared.coneReach);
                if (settled == StampForm::BlotSettled::Nothing)
                    continue;  // its mark is 0: it lays nothing here
                mark = settled == StampForm::BlotSettled::Whole && m_tip.edge >= 4
                           ? StampMark{1.0f, 1.0f, 0.0f}  // blotOutlineMark of a whole blot on the 5th Shape
                           : markerBlotMark(m_stamps[i], distanceSquared, sure.eaten, settled == StampForm::BlotSettled::Whole, window);
            } else {
                mark = m_tip.form ? formedMark(m_stamps[i], prepared.frame.dx(x), prepared.frame.dy(y))
                                  : limitedMark(m_stamps, i, m_tip.edge, std::sqrt(distanceSquared));
            }
            const float cover = mark.paint * mark.shape;
            if (cover <= 0.0f)
                continue;
            // A blot map's stamp that covers the pixel fully lays the numbers prepareMarkerStamps kept for a whole mark: the same
            // expressions on the same cover, 1. It isn't whole for allWhole, which reads the stamps' round outline.
            addMarkerStamp(prepared, cover, whole || (m_markerBlot && cover == 1.0f), opacity, strength, wholeOpacity, laid);
        }
    }
    if (climb && !knownClimb) {
        *climb = {true,
                  std::bit_cast<std::uint32_t>(opacityBefore),
                  std::bit_cast<std::uint32_t>(strengthBefore),
                  std::bit_cast<std::uint32_t>(wholeBefore),
                  opacity,
                  strength,
                  wholeOpacity,
                  laid};
    }
    if (laid <= 0.0f)
        return;
    showMarkerPixel(paint, laying, index, record, x, y, opacity, strength, wholeOpacity, laid, allWhole);
}

// Opacity climbs toward the stamp's ceiling where it covers, own · cover, never down, and the whole opacity toward own as if it covered
// wholly, the same step, until a stamp covers the pixel wholly (kWhollyCovered); the colour's strength toward 1, faster; and the paint
// laid adds up, as the other tools' density does. layBlotMarkerRow takes the same four steps for a full mark eight pixels at once.
inline void DabPainter::addMarkerStamp(const MarkerStamp& prepared, float cover, bool full, float& opacity, float& strength, float& whole,
                                       float& laid) {
    addMarkerStampOf(prepared, cover, full, full ? 0.0f : densityOf(1.0f, std::min(cover, kMostMarkerCover)), opacity, strength, whole,
                     laid);
}

inline void DabPainter::addMarkerStampOf(const MarkerStamp& prepared, float cover, bool full, float density, float& opacity,
                                         float& strength, float& whole, float& laid) {
    const float own = prepared.opacity;
    const float weight = prepared.weight;
    opacity += std::max(0.0f, own * cover - opacity) * prepared.climb;
    if (full || cover >= 1.0f)
        whole = kWhollyCovered;
    else if (whole != kWhollyCovered)
        whole += std::max(0.0f, own - whole) * prepared.climb;
    strength += (1.0f - strength) * (full ? prepared.colourWhole : overStep(std::min(1.0f, cover * own * kMarkerColourStrength), weight));
    laid += full ? prepared.laidWhole : density * weight * prepared.body;
}

// What showMarkerPixel keeps of a pixel before it shows it: what's under as it was at the stroke's first touch, and the pixel's records.
inline void DabPainter::keepMarkerPixel(const Premultiplied& paint, Laying& laying, std::size_t index, const MarkerRecord& record, int x,
                                        int y, float opacity, float strength, float whole, float laid, bool allWhole) const {
    Reach& reach = *laying.reach;
    Channel* px = laying.tile->px.data() + index * 4;
    const bool first = record.held <= 0.0f;
    if (first && reach.under.owned() && reach.markerCell == 0)  // on the grid it's kept from the start
        reach.under[index] = readPixel(px);
    // Only the Marker's grid melts: laid pixel by pixel it works out no blur (paintDab), so what's under is kept as it was read. Where
    // every stamp is whole, the paint laid is the same sum everywhere, so its melt is the dab's. Where nothing was under the stroke, the
    // melt, which changes only colour, leaves nothing as nothing, so the blur isn't read.
    if ((m_wet || m_coarseWet) && !(m_mixing.meltColourOnly && reach.under[index] == Premultiplied{})) {
        const float melt = allWhole ? m_meltAllWhole : std::min(-maths::expm1(-laid) * m_melt, 1.0f);
        if (melt > 0.0f && reach.under.owned())
            softenUnder(reach.under[index], m_wet ? m_wet->at(x, y) : m_coarseWet->at(x, y), melt);
    }
    // The reference's Marker sets the pixel to the colour it carries now, with no memory of what it laid before.
    if (laid > 0.0f)
        record.paint = paint;
    record.held += laid;
    // A pixel at its ceiling and full strength keeps them: they're left as they are rather than written again.
    if (opacity != record.value)
        record.value = opacity;
    if (strength != record.shape)
        record.shape = strength;
    if (record.whole && whole != *record.whole)
        *record.whole = whole;
}

inline void DabPainter::showMarkerPixel(const Premultiplied& paint, Laying& laying, std::size_t index, const MarkerRecord& record, int x,
                                        int y, float opacity, float strength, float whole, float laid, bool allWhole) const {
    keepMarkerPixel(paint, laying, index, record, x, y, opacity, strength, whole, laid, allWhole);
    Reach& reach = *laying.reach;
    Channel* px = laying.tile->px.data() + index * 4;
    // Shown: the opacity over what's under, or with ceilingOnly the most of the two, in the colour it carries, the dab's paint
    // (record.paint, just set), kept straight for the dab. Over a pixel with nothing under, all of that colour. Over paint, the colour
    // goes from what's under toward it by how much the stroke covers the pixel, so a pixel at a blot's, a soft Shape's or a brush
    // shape's edge shows the ground tinted, as the reference's does. Taking all of the colour everywhere, the Marker hid a blot map over
    // paint: a Pastel blot map against a map of blocks changed 7 % of the rim's pixels over paint, the reference's 80 %; now 73 % (the
    // 2nd Shape, a recorded stroke at 500 px).
    // - With a blot map, once a stamp has covered the pixel wholly, all of the colour, at any pressure, as the reference's body over
    //   paint. Until then, its opacity over the opacity it would have had if every stamp that reached it had covered it wholly (its
    //   whole opacity), held to 1: what the same stroke shows as alpha on an empty layer, as a share of a wholly covered pixel's.
    // - With a brush shape, and on the grid, which keep no whole opacity: its opacity over the dab's top, held to 1. So below full
    //   pressure, where the opacity climbs slowly and stops short of the top, the ground shows through a whole speck, as through the
    //   reference's: over 40 px stripes its Splatter specks let through 0.6 % of the ground at full pressure and 61 % at 0.4.
    // layBlotMarkerRow shows eight pixels at once the same way (markerShowEight).
    const Premultiplied& under = reach.under[index];
    const Premultiplied& mine = record.paint;
    const float alpha =
        m_mixing.ceilingOnly ? std::max(under[3], opacity * m_paint.opacity) : under[3] + (1.0f - under[3]) * opacity * m_paint.opacity;
    Premultiplied out{0.0f, 0.0f, 0.0f, alpha};
    if (strength > 0.0f && mine[3] > kLeastReadableAlpha && under[3] > kLeastReadableAlpha) {
        // A stamp with no climb (Density 0) leaves both at 0, so the whole opacity is kept from 0: the pixel shows what's under.
        const float share = record.whole && whole == kWhollyCovered
                                ? 1.0f
                                : std::min(opacity / std::max(record.whole ? whole : m_markerTop, kLeastReadableAlpha), 1.0f);
        for (std::size_t c = 0; c < 3; ++c) {
            const float from = under[c] / under[3];
            out[c] = (from + (m_markerColour[c] - from) * share) * alpha;
        }
    } else if (strength > 0.0f && mine[3] > kLeastReadableAlpha) {
        for (std::size_t c = 0; c < 3; ++c)
            out[c] = m_markerColour[c] * alpha;
    } else {
        for (std::size_t c = 0; c < 3; ++c)
            out[c] = (under[3] > kLeastReadableAlpha ? under[c] / under[3] : mine[c] / std::max(mine[3], kLeastReadableAlpha)) * alpha;
    }
    writePixel(px, out);
}
