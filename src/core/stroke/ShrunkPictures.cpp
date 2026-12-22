#include "core/stroke/ShrunkPictures.h"

#include <algorithm>
#include <cstdint>
#include <vector>

// docs/brush-engine/shrunk-pictures.md says what the named value here is for and how it was chosen.
namespace doodlebold {

namespace {

// Where one of `from` pixels falls among the `to` it's averaged into, measured in from · to parts: a target is `from` parts long and a
// source pixel `to`, so it reaches into two targets at most.
struct Reach {
    int first = 0;
    std::uint32_t inFirst = 0, inNext = 0;
};

Reach reachOf(int pixel, int from, int to) {
    const std::int64_t begins = std::int64_t{pixel} * to;
    const int first = static_cast<int>(begins / from);
    const std::int64_t firstEnds = (std::int64_t{first} + 1) * from;
    const std::int64_t inFirst = std::min<std::int64_t>(to, firstEnds - begins);
    return {first, static_cast<std::uint32_t>(inFirst), static_cast<std::uint32_t>(to - inFirst)};
}

}

QImage averagedTo(const QImage& grey, int width, int height) {
    const std::size_t sources = static_cast<std::size_t>(grey.width()), targets = static_cast<std::size_t>(width);
    std::vector<Reach> columns(sources);
    for (int x = 0; x < grey.width(); ++x)
        columns[static_cast<std::size_t>(x)] = reachOf(x, grey.width(), width);

    // Down first: whole rows add up many pixels at a time, and only the rows left are then averaged across, a pixel at a time.
    std::vector<std::uint32_t> down(sources), downNext(sources);
    // One target more than there are, for the last column's empty reach past the end.
    std::vector<std::uint64_t> sums(targets + 1);
    const std::uint64_t area = static_cast<std::uint64_t>(grey.width()) * static_cast<std::uint64_t>(grey.height());
    QImage shrunk(width, height, QImage::Format_Grayscale8);
    for (int y = 0; y < grey.height(); ++y) {
        const uchar* row = grey.constScanLine(y);
        const Reach reach = reachOf(y, grey.height(), height);
        for (std::size_t x = 0; x < sources; ++x)
            down[x] += row[x] * reach.inFirst;
        if (reach.inNext > 0)
            for (std::size_t x = 0; x < sources; ++x)
                downNext[x] = row[x] * reach.inNext;
        const bool targetEnds = y + 1 == grey.height() || reachOf(y + 1, grey.height(), height).first != reach.first;
        if (!targetEnds)
            continue;
        std::fill(sums.begin(), sums.end(), std::uint64_t{0});
        for (std::size_t x = 0; x < sources; ++x) {
            const Reach& column = columns[x];
            sums[static_cast<std::size_t>(column.first)] += std::uint64_t{down[x]} * column.inFirst;
            sums[static_cast<std::size_t>(column.first) + 1] += std::uint64_t{down[x]} * column.inNext;
        }
        uchar* out = shrunk.scanLine(reach.first);
        for (std::size_t i = 0; i < targets; ++i)
            out[i] = static_cast<uchar>((sums[i] + area / 2) / area);
        down.swap(downNext);
        std::fill(downNext.begin(), downNext.end(), 0u);
    }
    return shrunk;
}

ShrunkPictures& ShrunkPictures::shared() {
    static ShrunkPictures pictures;
    return pictures;
}

QImage ShrunkPictures::of(qint64 source, const QImage& grey, int width, int height) {
    {
        const std::scoped_lock lock(m_lock);
        if (const QImage kept = found(source, width, height); !kept.isNull())
            return kept;
    }
    const QImage shrunk = averagedTo(grey, width, height);
    const std::scoped_lock lock(m_lock);
    // Another thread may have kept it meanwhile; either one holds the same greys.
    if (const QImage kept = found(source, width, height); !kept.isNull())
        return kept;
    m_kept.push_front({source, shrunk});
    m_bytes += static_cast<std::size_t>(shrunk.sizeInBytes());
    while (m_bytes > kMostBytes && m_kept.size() > 1) {
        m_bytes -= static_cast<std::size_t>(m_kept.back().picture.sizeInBytes());
        m_kept.pop_back();
    }
    return shrunk;
}

std::size_t ShrunkPictures::bytes() const {
    const std::scoped_lock lock(m_lock);
    return m_bytes;
}

QImage ShrunkPictures::found(qint64 source, int width, int height) {
    const auto kept = std::find_if(m_kept.begin(), m_kept.end(), [&](const Kept& k) {
        return k.source == source && k.picture.width() == width && k.picture.height() == height;
    });
    if (kept == m_kept.end())
        return {};
    m_kept.splice(m_kept.begin(), m_kept, kept);
    return m_kept.front().picture;
}

}
