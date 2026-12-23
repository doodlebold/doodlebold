#include "core/stroke/StrokePasses.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include <immintrin.h>

namespace doodlebold {

namespace {

// A pass in the whole numbers kept: exact sums whatever the order, and room for 32767 passes.
constexpr double kPassSteps = 65536.0;
constexpr float kStepToPass = static_cast<float>(1.0 / kPassSteps);
constexpr double kPixelCentre = 0.5;  // px: from a pixel's corner to its middle

// Each pixel's sum of a row's steps up to it, in passes, four at a time.
void sumRow(const std::int32_t* steps, float* sums) {
    __m128i before = _mm_setzero_si128();
    for (int x = 0; x < Tile::kSize; x += 4) {
        __m128i four = _mm_loadu_si128(reinterpret_cast<const __m128i*>(steps + x));
        four = _mm_add_epi32(four, _mm_slli_si128(four, 4));
        four = _mm_add_epi32(four, _mm_slli_si128(four, 8));
        four = _mm_add_epi32(four, before);
        before = _mm_shuffle_epi32(four, _MM_SHUFFLE(3, 3, 3, 3));
        _mm_storeu_ps(sums + x, _mm_mul_ps(_mm_cvtepi32_ps(four), _mm_set1_ps(kStepToPass)));
    }
}

// The pixels of a row, from and to, whose middles lie within `half` of `middle`.
std::pair<int, int> rowSpan(double middle, double half) {
    return {static_cast<int>(std::ceil(middle - half - kPixelCentre)), static_cast<int>(std::floor(middle + half - kPixelCentre))};
}

}

std::vector<TileCoord> StrokePasses::add(const QPointF& centre, double radius, double share, double coat, const QRect& canvas) {
    std::vector<TileCoord> reached;
    const auto passes = static_cast<std::int32_t>(std::lround(share * kPassSteps));
    const auto lacking = static_cast<std::int32_t>(std::lround(share * (1.0 - coat) * kPassSteps));
    auto [top, bottom] = rowSpan(centre.y(), radius);
    top = std::max(top, canvas.top()), bottom = std::min(bottom, canvas.bottom());
    if (passes <= 0 || top > bottom)
        return reached;
    for (int ty = TiledImage::tileOf(top); ty <= TiledImage::tileOf(bottom); ++ty) {
        const int first = std::max(top, ty * Tile::kSize), last = std::min(bottom, ty * Tile::kSize + Tile::kSize - 1);
        std::array<std::pair<int, int>, Tile::kSize> spans;
        int left = canvas.right() + 1, right = canvas.left() - 1;
        for (int y = first; y <= last; ++y) {
            const double dy = y + kPixelCentre - centre.y();
            auto& [from, to] = spans[static_cast<std::size_t>(y - first)] =
                rowSpan(centre.x(), std::sqrt(std::max(radius * radius - dy * dy, 0.0)));
            from = std::max(from, canvas.left()), to = std::min(to, canvas.right());
            if (from <= to)
                left = std::min(left, from), right = std::max(right, to);
        }
        if (left > right)
            continue;
        for (int tx = TiledImage::tileOf(left); tx <= TiledImage::tileOf(right); ++tx) {
            const int tileLeft = tx * Tile::kSize, tileRight = tileLeft + Tile::kSize - 1;
            const auto addTo = [&](std::unique_ptr<Steps>& steps, std::int32_t amount) {
                if (!steps)
                    steps = std::make_unique<Steps>();
                for (int y = first; y <= last; ++y) {
                    const auto [from, to] = spans[static_cast<std::size_t>(y - first)];
                    if (from > tileRight || to < tileLeft || from > to)
                        continue;
                    std::int32_t* row = steps->data() + static_cast<std::size_t>((y - ty * Tile::kSize) * Tile::kSize);
                    row[std::max(from - tileLeft, 0)] += amount;
                    if (to < tileRight)
                        row[to - tileLeft + 1] -= amount;
                }
            };
            Counted& counted = m_tiles[{tx, ty}];
            addTo(counted.passes, passes);
            if (lacking > 0)
                addTo(counted.lacking, lacking);
            reached.push_back({tx, ty});
        }
    }
    return reached;
}

PixelPasses StrokePasses::at(TileCoord coord, int index, float spare) const {
    const auto found = m_tiles.find(coord);
    if (found == m_tiles.end())
        return {};
    const auto sumOf = [index](const Steps& steps) {
        std::int32_t sum = 0;
        for (int i = index / Tile::kSize * Tile::kSize; i <= index; ++i)
            sum += steps[static_cast<std::size_t>(i)];
        return static_cast<float>(sum) * kStepToPass;
    };
    const float times = sumOf(*found->second.passes);
    const float lacking = found->second.lacking && times > 0.0f ? sumOf(*found->second.lacking) / times : 0.0f;
    return {times - spare, 1.0f - lacking};
}

void StrokePasses::read(TileCoord coord, float spare, int top, int bottom, TilePasses& out) const {
    out.again = out.thin = false;
    const auto found = m_tiles.find(coord);
    if (found == m_tiles.end())
        return;
    out.thin = found->second.lacking != nullptr;
    const __m128 one = _mm_set1_ps(1.0f), less = _mm_set1_ps(spare);
    __m128 most = _mm_setzero_ps();
    for (int y = top; y <= bottom; ++y) {
        const std::ptrdiff_t row = std::ptrdiff_t{y} * Tile::kSize;
        std::array<float, Tile::kSize> passes, lacking;
        sumRow(found->second.passes->data() + row, passes.data());
        if (out.thin)
            sumRow(found->second.lacking->data() + row, lacking.data());
        for (int x = 0; x < Tile::kSize; x += 4) {
            const __m128 times = _mm_loadu_ps(passes.data() + x);
            most = _mm_max_ps(most, times);
            _mm_storeu_ps(out.times.data() + row + x, _mm_sub_ps(times, less));
            if (out.thin) {
                const __m128 any = _mm_cmpgt_ps(times, _mm_setzero_ps());
                const __m128 lackingShare = _mm_and_ps(any, _mm_div_ps(_mm_loadu_ps(lacking.data() + x), times));
                _mm_storeu_ps(out.coats.data() + row + x, _mm_sub_ps(one, lackingShare));
            }
        }
    }
    out.again = _mm_movemask_ps(_mm_cmpgt_ps(_mm_sub_ps(most, less), one)) != 0;
}

}
