#include "core/view/MipmapChain.h"

#include "core/util/WorkerPool.h"

#include <emmintrin.h>

#include <algorithm>
#include <array>

namespace doodlebold {

namespace {

// Levels from this one up are kept here as the texture has them, so a change works out the levels above it from them alone. Below
// it, a change's levels are worked out afresh from the base, from the base pixels under the kept level's pixels it reaches: an area
// 2^6 = 64 px a side, a tile's size, so a change made of whole tiles reads nothing outside itself. At 15000 px level 6 is 234 px a
// side, 290 KB with the levels above it. Timed on the CPU alone at 15000 px (a stroke frame of 24 tiles / all of it): 5 kept 0.08 /
// 44 ms for 4 times the memory, 6 0.10 / 48 ms, 7 0.15 / 57 ms.
constexpr int kKeptFromLevel = 6;
// A change's levels below the kept one are worked out in stripes, each over at most about this many base pixels (4 MB of them; its
// levels take a third of that), as many at once as the shared workers, so the first upload of a large canvas never holds all its
// levels (300 MB of them at 15000 px) and a large change is spread over the cores. At 15000 px a stripe is then one row of level 6,
// 64 base rows. Timed on the CPU alone at 15000 px (all of it / a 128-row band): 64 K pixels 48 / 0.71 ms, 1 M 48 / 0.77 ms, 4 M
// 73 / 1.08 ms, as fewer stripes leave workers idle.
constexpr qint64 kStripeBasePixels = qint64(1) << 20;
constexpr int kChannels = 4;  // RGBA, a byte each
// Added to four pixels' sum before it's divided by 4, so the average goes to the nearest and an exact half goes down, as the RTX 4070
// SUPER's glGenerateMipmap does (it took the half down in 95 % of the cases read back from it, and agreed everywhere else); 2, a
// half up, put a quarter of all channels a level above the card's.
constexpr int kHalfDown = 1;

struct Span {
    int first;
    int last;  // inclusive
};

// Along one side: a level `below` pixels long, and the next one, max(1, below / 2) long. Pixel i of the next covers [i, i + 1) x
// below / size of the one below, so in 1 / size of a pixel below, [i x below, (i + 1) x below): two pixels below where `below` is
// even, 2 + 1 / size where it's odd, the one where it's 1.
int nextLength(int below) {
    return std::max(1, below / 2);
}

// The pixels of the level below, `below` pixels long, that pixels `s` of the next level cover.
Span coveredSpan(Span s, int below) {
    const qint64 size = nextLength(below);
    return {int(qint64(s.first) * below / size), int((qint64(s.last + 1) * below + size - 1) / size - 1)};
}

// The pixels of the next level whose cover reaches any of pixels `s` of the level below, `below` pixels long.
Span reachingSpan(Span s, int below) {
    const qint64 size = nextLength(below);
    return {int(std::min(size - 1, qint64(s.first) * size / below)), int(std::min(size - 1, (qint64(s.last + 1) * size - 1) / below))};
}

QRect covered(const QRect& r, const QSize& below) {
    const Span x = coveredSpan({r.left(), r.right()}, below.width());
    const Span y = coveredSpan({r.top(), r.bottom()}, below.height());
    return QRect(QPoint(x.first, y.first), QPoint(x.last, y.last));
}

QRect reaching(const QRect& r, const QSize& below) {
    const Span x = reachingSpan({r.left(), r.right()}, below.width());
    const Span y = reachingSpan({r.top(), r.bottom()}, below.height());
    return QRect(QPoint(x.first, y.first), QPoint(x.last, y.last));
}

// How much of each pixel below a pixel of the next level covers, in 1 / size of a pixel below: they add up to `below`.
struct Taps {
    int first = 0;
    int count = 0;
    std::array<qint64, 3> weight{};  // a cover is at most 2 + 1 / size long, and starts at most 1 - 1 / size into a pixel: 3 at most
};

Taps tapsOf(int i, int below) {
    const qint64 size = nextLength(below);
    const qint64 from = i * qint64(below), to = (i + 1) * qint64(below);
    Taps taps;
    taps.first = int(from / size);
    for (qint64 k = taps.first; k * size < to; ++k)
        taps.weight[std::size_t(taps.count++)] = std::min(to, (k + 1) * size) - std::max(from, k * size);
    return taps;
}

// `count` pixels of the next level from two rows of the level below, both sides even: each the average of 2 x 2, two at a time.
void halvePairs(const uchar* row, const uchar* next, uchar* out, int count) {
    int x = 0;
    const __m128i zero = _mm_setzero_si128();
    const __m128i halfDown = _mm_set1_epi16(kHalfDown);
    for (; x + 2 <= count; x += 2) {
        const __m128i a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(row + std::ptrdiff_t(x) * 2 * kChannels));
        const __m128i b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(next + std::ptrdiff_t(x) * 2 * kChannels));
        // Pixels 0 and 1 below, and 2 and 3, each channel the sum of the two rows, 16 bits a channel.
        const __m128i low = _mm_add_epi16(_mm_unpacklo_epi8(a, zero), _mm_unpacklo_epi8(b, zero));
        const __m128i high = _mm_add_epi16(_mm_unpackhi_epi8(a, zero), _mm_unpackhi_epi8(b, zero));
        const __m128i sums = _mm_unpacklo_epi64(_mm_add_epi16(low, _mm_srli_si128(low, 8)), _mm_add_epi16(high, _mm_srli_si128(high, 8)));
        const __m128i average = _mm_srli_epi16(_mm_add_epi16(sums, halfDown), 2);
        _mm_storel_epi64(reinterpret_cast<__m128i*>(out + std::ptrdiff_t(x) * kChannels), _mm_packus_epi16(average, average));
    }
    for (; x < count; ++x) {
        const std::ptrdiff_t at = std::ptrdiff_t(x) * 2 * kChannels;
        for (int c = 0; c < kChannels; ++c)
            out[x * kChannels + c] =
                uchar((row[at + c] + row[at + kChannels + c] + next[at + c] + next[at + kChannels + c] + kHalfDown) >> 2);
    }
}

// A level's pixels over `rect` into `out` (its pixel rect.topLeft()), from the level below, `below` in size, whose pixel `from` is
// at `src`.
void halve(const uchar* src, qsizetype srcBytesPerLine, const QPoint& from, const QSize& below, uchar* out, qsizetype outBytesPerLine,
           const QRect& rect) {
    const bool pairs = below.width() % 2 == 0 && below.height() % 2 == 0;
    std::vector<Taps> columns;
    if (!pairs)
        for (int x = rect.left(); x <= rect.right(); ++x)
            columns.push_back(tapsOf(x, below.width()));
    const qint64 whole = qint64(below.width()) * below.height();  // what a pixel's weights add up to
    for (int y = rect.top(); y <= rect.bottom(); ++y) {
        uchar* o = out + (y - rect.top()) * outBytesPerLine;
        if (pairs) {
            const uchar* row = src + (2 * y - from.y()) * srcBytesPerLine + qsizetype(2 * rect.left() - from.x()) * kChannels;
            halvePairs(row, row + srcBytesPerLine, o, rect.width());
            continue;
        }
        const Taps rows = tapsOf(y, below.height());
        for (const Taps& cols : columns) {
            for (int c = 0; c < kChannels; ++c) {
                qint64 sum = 0;
                for (int a = 0; a < rows.count; ++a) {
                    const uchar* row =
                        src + (rows.first + a - from.y()) * srcBytesPerLine + qsizetype(cols.first - from.x()) * kChannels + c;
                    qint64 across = 0;
                    for (int b = 0; b < cols.count; ++b)
                        across += row[b * kChannels] * cols.weight[std::size_t(b)];
                    sum += across * rows.weight[std::size_t(a)];
                }
                o[c] = uchar((2 * sum + whole - 1) / (2 * whole));  // to the nearest, a half down, as kHalfDown
            }
            o += kChannels;
        }
    }
}

}

MipmapChain::MipmapChain(const QSize& base) : m_base(base), m_levels(levelsAfter(base)) {
    m_keptFrom = std::min(kKeptFromLevel, m_levels);
    for (int level = m_keptFrom; m_levels > 0 && level <= m_levels; ++level) {
        m_kept.emplace_back(levelSize(base, level), QImage::Format_RGBA8888_Premultiplied);
        m_kept.back().fill(Qt::transparent);
    }
}

QSize MipmapChain::levelSize(const QSize& base, int level) {
    return QSize(std::max(1, base.width() >> level), std::max(1, base.height() >> level));
}

int MipmapChain::levelsAfter(const QSize& base) {
    int levels = 0;
    for (QSize s = base; s.width() > 1 || s.height() > 1; s = levelSize(s, 1))
        ++levels;
    return base.isEmpty() ? 0 : levels;
}

void MipmapChain::update(const QRegion& changed, const uchar* base, qsizetype baseBytesPerLine, const Put& put) {
    if (isNull())
        return;
    QRegion area;  // the kept level's pixels the change reaches
    for (const QRect& r : changed) {
        QRect at = r & QRect(QPoint(0, 0), m_base);
        if (at.isEmpty())
            continue;
        for (int level = 1; level <= m_keptFrom; ++level)
            at = reaching(at, levelSize(m_base, level - 1));
        area += at;
    }
    for (const QRect& r : area)
        fromBase(r, base, baseBytesPerLine, put);
    for (int level = m_keptFrom + 1; level <= m_levels; ++level) {
        const QSize belowSize = levelSize(m_base, level - 1);
        QRegion next;
        for (const QRect& r : area)
            next += reaching(r, belowSize);
        const QImage& below = m_kept[std::size_t(level - 1 - m_keptFrom)];
        QImage& kept = m_kept[std::size_t(level - m_keptFrom)];
        for (const QRect& r : next) {
            uchar* at = kept.bits() + r.top() * kept.bytesPerLine() + qsizetype(r.left()) * kChannels;
            halve(below.constBits(), below.bytesPerLine(), QPoint(0, 0), belowSize, at, kept.bytesPerLine(), r);
            put(level, r, at, kept.bytesPerLine());
        }
        area = next;
    }
}

// One stripe's levels up to the kept one: the rectangle of each, and the pixels of those below the kept one.
struct MipmapChain::Stripe {
    std::vector<QRect> rects;  // by level
    std::vector<std::vector<uchar>> pixels;  // by level, 1 to the kept one's - 1
};

// The levels up to the kept one over `keptRect` of it, from the base, in stripes of its rows worked out side by side, handed to `put`
// in order.
void MipmapChain::fromBase(const QRect& keptRect, const uchar* base, qsizetype baseBytesPerLine, const Put& put) {
    const qint64 basePerRow = qint64(keptRect.width()) << (2 * m_keptFrom);
    const int rowsAtOnce = int(std::max<qint64>(1, kStripeBasePixels / basePerRow));
    std::vector<QRect> stripes;
    for (int top = keptRect.top(); top <= keptRect.bottom(); top += rowsAtOnce)
        stripes.emplace_back(keptRect.left(), top, keptRect.width(), std::min(rowsAtOnce, keptRect.bottom() + 1 - top));
    QImage& keptImage = m_kept.front();
    uchar* const kept = keptImage.bits();  // here, not on the workers: bits() counts a detach
    const qsizetype keptBytesPerLine = keptImage.bytesPerLine();
    const auto keptAt = [&](const QRect& r) { return kept + r.top() * keptBytesPerLine + qsizetype(r.left()) * kChannels; };
    WorkerPool& workers = WorkerPool::shared();
    std::vector<Stripe> work(std::min(stripes.size(), std::size_t(workers.size())));
    for (std::size_t first = 0; first < stripes.size(); first += work.size()) {
        const std::size_t count = std::min(work.size(), stripes.size() - first);
        const auto workOut = [&](int i) {
            Stripe& stripe = work[std::size_t(i)];
            stripe.rects.resize(std::size_t(m_keptFrom) + 1);
            stripe.pixels.resize(std::size_t(m_keptFrom));
            stripe.rects[std::size_t(m_keptFrom)] = stripes[first + std::size_t(i)];
            for (int level = m_keptFrom; level > 0; --level)
                stripe.rects[std::size_t(level - 1)] = covered(stripe.rects[std::size_t(level)], levelSize(m_base, level - 1));
            const uchar* below = base;
            qsizetype belowBytesPerLine = baseBytesPerLine;
            for (int level = 1; level <= m_keptFrom; ++level) {
                const QRect& r = stripe.rects[std::size_t(level)];
                uchar* out = keptAt(r);
                qsizetype outBytesPerLine = keptBytesPerLine;
                if (level < m_keptFrom) {
                    outBytesPerLine = qsizetype(r.width()) * kChannels;
                    std::vector<uchar>& buffer = stripe.pixels[std::size_t(level)];
                    buffer.resize(std::size_t(outBytesPerLine) * std::size_t(r.height()));
                    out = buffer.data();
                }
                const QPoint belowFrom = level == 1 ? QPoint(0, 0) : stripe.rects[std::size_t(level - 1)].topLeft();
                halve(below, belowBytesPerLine, belowFrom, levelSize(m_base, level - 1), out, outBytesPerLine, r);
                below = out;
                belowBytesPerLine = outBytesPerLine;
            }
        };
        if (count == 1)
            workOut(0);
        else
            workers.run(int(count), workOut);
        for (std::size_t i = 0; i < count; ++i)
            for (int level = 1; level <= m_keptFrom; ++level) {
                const QRect& r = work[i].rects[std::size_t(level)];
                if (level < m_keptFrom)
                    put(level, r, work[i].pixels[std::size_t(level)].data(), qsizetype(r.width()) * kChannels);
                else
                    put(level, r, keptAt(r), keptBytesPerLine);
            }
    }
}

}
