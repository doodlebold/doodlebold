#pragma once

#include <QImage>
#include <QRect>
#include <QRegion>
#include <QSize>

#include <functional>
#include <vector>

namespace doodlebold {

// A texture's mipmap levels, worked out on the CPU for the area a change reaches, so bringing them up to date costs what changed
// and not the whole texture (glGenerateMipmap works out every level of all of it).
//
// Levels are OpenGL's: each side half the level below's, rounded down, at least 1, down to 1 x 1. Each pixel of a level is the
// average of the area of the level below that it stands for, each pixel below weighed by how much of it falls inside, to the
// nearest with a half going down: 2 x 2 pixels with even sides, 2 + 1 / n pixels across an odd side n pixels long after it, the one
// pixel of a side 1 long. That is what the RTX 4070 SUPER's glGenerateMipmap gives, within a level (read back from it), where both
// sides of a level are even or both odd. Where one is odd and the other even, that card moves the even side's pixels by one pixel
// below (its first pixel takes the first row below alone, and the last row below is left out); this keeps them in place. Pixels
// are RGBA, 8 bits a channel, premultiplied, which is what makes an average of them the right one.
class MipmapChain {
public:
    MipmapChain() = default;
    explicit MipmapChain(const QSize& base);

    static QSize levelSize(const QSize& base, int level);
    static int levelsAfter(const QSize& base);  // down to 1 x 1

    bool isNull() const { return m_levels == 0; }

    // A level's new pixels, for the caller to upload: `rect` of `level`, whose pixel rect.topLeft() is at `bits`.
    using Put = std::function<void(int level, const QRect& rect, const uchar* bits, qsizetype bytesPerLine)>;
    // Works out every level after the base over what `changed` (base pixels) reaches, and hands each part to `put`, a level's
    // after the levels below it. `base` is the base's pixel (0, 0); all of the base must be there to read, since a level pixel
    // over a changed one also covers its unchanged neighbours.
    void update(const QRegion& changed, const uchar* base, qsizetype baseBytesPerLine, const Put& put);

private:
    struct Stripe;
    void fromBase(const QRect& keptRect, const uchar* base, qsizetype baseBytesPerLine, const Put& put);

    QSize m_base;
    int m_levels = 0;
    int m_keptFrom = 0;  // the first level kept in m_kept
    std::vector<QImage> m_kept;  // levels m_keptFrom to m_levels, as the texture has them
};

}
