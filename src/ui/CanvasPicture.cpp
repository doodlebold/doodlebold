#include "ui/CanvasPicture.h"

#include "core/document/Document.h"
#include "ui/CanvasView.h"
#include "ui/ViewSelector.h"

#include <algorithm>
#include <utility>
#include <vector>

namespace doodlebold {

namespace {

// Along one side, how much of each pixel of a picture whose pixels are `block` canvas pixels across (the last one fewer, where the
// canvas ends) falls in pixel i of one `length` long over the same canvas, in 1 / length of a canvas pixel.
std::vector<std::pair<int, qint64>> sharesOf(int i, int block, int canvas, int length) {
    const qint64 from = qint64(i) * canvas, to = qint64(i + 1) * canvas;
    std::vector<std::pair<int, qint64>> shares;
    for (qint64 k = from / (qint64(block) * length); k * block * length < to; ++k) {
        const qint64 start = k * block * length, end = std::min<qint64>((k + 1) * block, canvas) * length;
        if (const qint64 share = std::min(to, end) - std::max(from, start); share > 0)
            shares.emplace_back(int(k), share);
    }
    return shares;
}

// The reduced picture a tab's icon is made from has at least this many pixels across for each of the icon's, so a block that falls
// across two icon pixels, and counts its average for both, is a small part of them. Measured against the whole picture scaled down,
// over a painted field and over noise, 100 to 3000 px: within 2 levels at 32; at 16, 3 levels on noise; at 8, 9; at 4, 15; at 1,
// 43. At 15000 px it takes level 4, 937 px across, the level the view fitted already keeps.
constexpr int kSamplesPerTabPixel = 32;
constexpr int kChannels = 4;  // RGBA, a byte each

// Pixels `part` of a picture of the canvas `size` across, each pixel the average of the canvas area it stands for, from `picture`, the
// canvas with each pixel a block of `block` canvas pixels a side, itself their average. QImage::scaled() averages the area only when
// it shrinks a picture a long way, and samples between pixels at 2 to 8 times: that put the icon 10 to 120 levels from the whole
// picture scaled down on noise.
QImage areaAverage(const QImage& picture, int block, const QSize& canvas, const QSize& size, const QRect& part) {
    QImage out(part.size(), QImage::Format_RGBA8888_Premultiplied);
    if (out.isNull())
        return out;  // a canvas too thin to show
    const QImage in = picture.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
    std::vector<std::vector<std::pair<int, qint64>>> columns;
    columns.reserve(std::size_t(part.width()));
    for (int x = part.left(); x <= part.right(); ++x)
        columns.push_back(sharesOf(x, block, canvas.width(), size.width()));
    // Only the columns of `picture` behind the part are summed.
    const int first = columns.front().front().first, last = columns.back().back().first;
    const qint64 whole = qint64(canvas.width()) * canvas.height();
    std::vector<qint64> across(std::size_t(last - first + 1) * kChannels);  // a row's share of each of those columns, by channel
    for (int y = part.top(); y <= part.bottom(); ++y) {
        std::ranges::fill(across, 0);
        for (const auto& [row, rowShare] : sharesOf(y, block, canvas.height(), size.height())) {
            const uchar* line = in.constScanLine(row) + std::size_t(first) * kChannels;
            for (std::size_t i = 0; i < across.size(); ++i)
                across[i] += line[i] * rowShare;
        }
        uchar* outLine = out.scanLine(y - part.top());
        for (int x = 0; x < part.width(); ++x)
            for (int c = 0; c < kChannels; ++c) {
                qint64 sum = 0;
                for (const auto& [column, columnShare] : columns[std::size_t(x)])
                    sum += across[std::size_t(column - first) * kChannels + std::size_t(c)] * columnShare;
                outLine[x * kChannels + c] = uchar((sum + whole / 2) / whole);
            }
    }
    return out;
}

}

int canvasPictureLevel(const Document& doc, int side, int samples) {
    const int longest = std::max(doc.size().width(), doc.size().height());
    const int most = doc.showsStyles() ? styles::kMostReducedLevel : CanvasView::kMostReducedLevel;
    int level = 0;
    while (level < most && (longest >> (level + 1)) >= samples * side)
        ++level;
    return level;
}

QImage canvasPicturePart(Document* doc, const QSize& size, int level, const QRect& part) {
    const QSize canvas = doc->size();
    // The canvas pixels the part stands for, so only the tiles behind it are brought up to date.
    const QRect behind(
        QPoint(int(qint64(part.left()) * canvas.width() / size.width()), int(qint64(part.top()) * canvas.height() / size.height())),
        QPoint(int((qint64(part.right() + 1) * canvas.width() - 1) / size.width()),
               int((qint64(part.bottom() + 1) * canvas.height() - 1) / size.height())));
    return areaAverage(doc->reducedDisplayImage(level, behind), 1 << level, canvas, size, part);
}

QImage canvasPicture(Document* doc, int side) {
    const QSize size = doc->size().scaled(side, side, Qt::KeepAspectRatio);
    const int level = canvasPictureLevel(*doc, ViewSelector::kIconSize, kSamplesPerTabPixel);
    if (level == 0)
        return doc->projection().scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    return areaAverage(doc->reducedDisplayImage(level), 1 << level, doc->size(), size, QRect(QPoint(0, 0), size));
}
}
