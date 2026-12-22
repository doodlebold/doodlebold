#pragma once

#include <QImage>

#include <cstddef>
#include <list>
#include <mutex>

namespace doodlebold {

// A grey picture averaged down to width × height, no larger than it either way: each pixel the mean of the part of the picture it
// covers, rounded to the nearest grey. In whole numbers throughout, so it's the same on every machine.
QImage averagedTo(const QImage& grey, int width, int height);

// Pictures already averaged down, kept so that a stroke doesn't work its texture out again. From any thread.
class ShrunkPictures {
public:
    // The most bytes kept; the oldest used go first, but the newest stays whatever its size, or each stroke with a huge picture would
    // average it again. 16 MiB: room for sixteen pictures of 1024 px, the largest an import keeps, or four of 2048
    // (docs/brush-engine/shrunk-pictures.md).
    static constexpr std::size_t kMostBytes = std::size_t{16} << 20;

    static ShrunkPictures& shared();
    // `grey` averaged down. `source` is the cacheKey of the picture `grey` was made from, by which it's known again.
    QImage of(qint64 source, const QImage& grey, int width, int height);
    std::size_t bytes() const;

private:
    struct Kept {
        qint64 source = 0;
        QImage picture;
    };
    // The kept picture, moved to the front as the last used, or a null one. m_lock is held.
    QImage found(qint64 source, int width, int height);

    mutable std::mutex m_lock;
    std::list<Kept> m_kept;  // the last used first
    std::size_t m_bytes = 0;
};

}
