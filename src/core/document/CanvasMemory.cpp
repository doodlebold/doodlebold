#include "core/document/CanvasMemory.h"

#include "core/animation/Composites.h"
#include "core/animation/FrameStore.h"
#include "core/document/DocumentState.h"
#include "core/document/NewCanvas.h"
#include "core/io/DocumentFormat.h"
#include "core/layers/LayerStack.h"
#include "core/layers/StyleRender.h"
#include "core/paint/StrokeMemory.h"
#include "core/raster/TiledImage.h"
#include "core/selection/SelectionMask.h"
#include "core/util/ParallelFor.h"

#include <QCoreApplication>
#include <QRect>

#include <algorithm>
#include <cmath>
#include <map>

namespace doodlebold::canvas_memory {

namespace {

static_assert(Tile::kSize % Cover::kCell == 0);

// Bytes the picture on screen takes for a pixel: 8-bit RGBA.
constexpr std::int64_t kScreenPixelBytes = 4;
// The smaller copies a zoomed-out view keeps, each a quarter of the one before: 1/4 + 1/16 + … comes to a third of the picture.
constexpr std::int64_t kReducedShare = 3;
// Pictures of the canvas an animation may show: its own, and the one onion skins and faded tracks are drawn in (Document::m_display).
constexpr int kAnimationPictures = 2;
// Bytes the threads changing and drawing the canvas take for themselves, whatever its size: up to 3.1 MB measured with 16 threads, from
// 60 MB of new tiles and pictures to 1.2 GB. Over twice that, for a machine with more.
constexpr std::int64_t kWorkingBytes = std::int64_t{8} << 20;
// Lines of tiles that a layer's mask may hold partly covered in each direction once the canvas grows: one at each end of the old canvas.
constexpr std::int64_t kMaskEdgeLines = 2;
// Bytes a tile takes besides its pixels: its place in the layer's list, its share count and what the allocator adds to both. At most
// 168 a tile measured with glibc, on a layer of 29,000; rounded up, and 0.6 % of a layer's tile.
constexpr std::int64_t kTileExtra = 192;
// How far past a destination pixel's place the widest of Image Size's filters reads, in source pixels, times the shrink when
// shrinking (Resample.cpp's kBicubicRadius). The others read less, so for them the count is a little high.
constexpr double kFilterReach = 2.0;

int tilesAlong(int side) {
    return (side + Tile::kSize - 1) / Tile::kSize;
}

int cellsAlong(int side) {
    return (side + Cover::kCell - 1) / Cover::kCell;
}

// For each tile along the new canvas, the squares along the old one it is made from, first … last; none for a tile made from nothing.
// Tiles made from the same ones are counted together: a much enlarged canvas has many.
using Along = std::map<std::pair<int, int>, int>;

Along scaledAlong(int from, int to) {
    Along out;
    const double step = double(from) / to, reach = kFilterReach * std::max(1.0, step);
    const auto centre = [step](int px) { return (px + 0.5) * step - 0.5; };
    for (int t = 0; t < tilesAlong(to); ++t) {
        const int first = t * Tile::kSize, last = std::min(first + Tile::kSize, to) - 1;
        const int lo = std::clamp(int(std::floor(centre(first) - reach)), 0, from - 1);
        const int hi = std::clamp(int(std::ceil(centre(last) + reach)), 0, from - 1);
        ++out[{lo / Cover::kCell, hi / Cover::kCell}];
    }
    return out;
}

Along movedAlong(int from, int to, int offset) {
    Along out;
    for (int t = 0; t < tilesAlong(to); ++t) {
        const int first = t * Tile::kSize, last = std::min(first + Tile::kSize, to) - 1;
        const int lo = std::max(first - offset, 0), hi = std::min(last - offset, from - 1);
        if (lo <= hi)
            ++out[{lo / Cover::kCell, hi / Cover::kCell}];
    }
    return out;
}

// How many tiles of the new canvas are made from something in `cover`, and from something in `also`.
std::int64_t landing(const Along& xs, const Along& ys, const Cover& cover, const Cover& also) {
    if (cover.isEmpty())
        return 0;
    const auto over = [](const Cover& c, const std::pair<int, int>& rows) {
        std::vector<std::uint64_t> all(c.rowWords());
        for (int y = rows.first; y <= rows.second; ++y)
            c.addRow(y, all);
        return all;
    };
    std::int64_t count = 0;
    for (const auto& [rows, down] : ys) {
        const std::vector<std::uint64_t> painted = over(cover, rows), other = &also == &cover ? painted : over(also, rows);
        for (const auto& [columns, across] : xs)
            if (Cover::anyIn(painted, columns) && Cover::anyIn(other, columns))
                count += std::int64_t{down} * across;
    }
    return count;
}

// A tile kept past the canvas's edge isn't part of either edit.
bool onCanvas(const TileCoord& at, const QSize& canvas) {
    return at.x >= 0 && at.y >= 0 && at.x < tilesAlong(canvas.width()) && at.y < tilesAlong(canvas.height());
}

// Marks the squares of the tile at `at` in which `found(x, y)` holds for a pixel of the tile.
template <typename Found> void markTile(Cover& cover, const TileCoord& at, const QSize& canvas, const Found& found) {
    constexpr int kAcross = Tile::kSize / Cover::kCell;
    for (int cy = 0; cy < kAcross; ++cy)
        for (int cx = 0; cx < kAcross; ++cx) {
            const int x = at.x * kAcross + cx, y = at.y * kAcross + cy;
            if (x >= cellsAlong(canvas.width()) || y >= cellsAlong(canvas.height()))
                continue;
            bool any = false;
            for (int py = cy * Cover::kCell; py < (cy + 1) * Cover::kCell && !any; ++py)
                for (int px = cx * Cover::kCell; px < (cx + 1) * Cover::kCell && !any; ++px)
                    any = found(px, py);
            if (any)
                cover.set(x, y);
        }
}

// What frames take with the copy of each that the frame store packs.
std::int64_t withPackedCopy(std::int64_t whole) {
    return whole + std::int64_t(double(whole) * FrameStore::kPackedShare);
}

// What is left of the memory Doodlebold may use, `allowed`. What gives way is held until it has gone.
std::int64_t leftOf(std::int64_t allowed) {
    return allowed - stroke_memory::heldBytes();
}

constexpr std::int64_t kPixelTile = std::int64_t(sizeof(Tile)) + kTileExtra;
constexpr std::int64_t kMaskTile = std::int64_t(sizeof(SelectionTile)) + kTileExtra;

}

Cover::Cover(const QSize& canvas)
    : m_words(std::size_t(cellsAlong(canvas.width()) + kBits - 1) / kBits), m_bits(m_words * std::size_t(cellsAlong(canvas.height()))) {}

void Cover::addRow(int cellY, std::vector<std::uint64_t>& row) const {
    for (std::size_t i = 0; i < m_words; ++i)
        row[i] |= m_bits[index(0, cellY) + i];
}

bool Cover::anyIn(const std::vector<std::uint64_t>& row, const std::pair<int, int>& run) {
    const int first = run.first / kBits, last = run.second / kBits;
    for (int i = first; i <= last; ++i) {
        std::uint64_t word = row[std::size_t(i)];
        if (i == first)
            word &= ~std::uint64_t{0} << (run.first % kBits);
        if (i == last)
            word &= ~std::uint64_t{0} >> (kBits - 1 - run.second % kBits);
        if (word)
            return true;
    }
    return false;
}

bool Cover::isEmpty() const {
    return std::ranges::all_of(m_bits, [](std::uint64_t word) { return word == 0; });
}

Painted::Painted(const QSize& canvas, const std::vector<LayerNode>& layers, const SelectionMask* selection) : m_canvas(canvas) {
    std::vector<const TiledImage*> pixels;
    std::vector<const SelectionMask*> masks;
    const auto list = [&](const auto& self, const std::vector<LayerNode>& nodes) -> void {
        for (const LayerNode& n : nodes) {
            if (n.mask)
                masks.push_back(&*n.mask);
            if (!n.isFolder())
                pixels.push_back(&n.pixels);
            self(self, n.children);
        }
    };
    list(list, layers);
    if (selection)
        masks.push_back(selection);
    m_pixels.assign(pixels.size(), Cover(canvas));
    m_masks.assign(masks.size(), Mask{Cover(canvas), Cover(canvas)});
    // Each layer has a map of its own, so they are looked through side by side.
    parallelFor(int(pixels.size()), [&](int i) {
        for (const auto& [at, tile] : pixels[std::size_t(i)]->tiles())
            if (tile && onCanvas(at, canvas))
                markTile(m_pixels[std::size_t(i)], at, canvas, [&t = *tile](int x, int y) { return t.at(x, y)[3] != 0; });
    });
    parallelFor(int(masks.size()), [&](int i) { m_masks[std::size_t(i)] = maskOf(canvas, *masks[std::size_t(i)]); });
}

Painted::Painted(const QSize& canvas, const PackedFrame& frame) : Painted(canvas, frame.outline) {
    constexpr int kAcross = Tile::kSize / Cover::kCell;
    for (const PackedFrame::Pixels& layer : frame.pixels) {
        Cover cover(canvas);
        for (const PackedFrame::Place& place : layer.places)
            if (onCanvas(place.at, canvas))
                for (int y = place.at.y * kAcross; y < std::min((place.at.y + 1) * kAcross, cellsAlong(canvas.height())); ++y)
                    for (int x = place.at.x * kAcross; x < std::min((place.at.x + 1) * kAcross, cellsAlong(canvas.width())); ++x)
                        cover.set(x, y);
        m_pixels.push_back(std::move(cover));
    }
}

Painted::Mask Painted::maskOf(const QSize& canvas, const SelectionMask& mask) {
    Mask out{Cover(canvas), Cover(canvas)};
    for (int ty = 0; ty < tilesAlong(canvas.height()); ++ty)
        for (int tx = 0; tx < tilesAlong(canvas.width()); ++tx) {
            const SelectionTile* tile = mask.tile(tx, ty);
            if (tile)
                markTile(out.any, {tx, ty}, canvas, [tile](int x, int y) { return tile->row(y)[x] != 0; });
            if (!SelectionMask::isFull(tile))
                markTile(out.notFull, {tx, ty}, canvas, [tile](int x, int y) { return !tile || tile->row(y)[x] != SelectionMask::kOne; });
        }
    return out;
}

std::int64_t Painted::scaledBytes(const QSize& size) const {
    const Along xs = scaledAlong(m_canvas.width(), size.width()), ys = scaledAlong(m_canvas.height(), size.height());
    std::int64_t bytes = 0;
    for (const Cover& layer : m_pixels)
        bytes += landing(xs, ys, layer, layer) * kPixelTile;
    for (const Mask& mask : m_masks)
        bytes += landing(xs, ys, mask.any, mask.notFull) * kMaskTile;
    return bytes;
}

std::int64_t Painted::resizedBytes(const QSize& size, const QPoint& offset) const {
    const Along xs = movedAlong(m_canvas.width(), size.width(), offset.x()), ys = movedAlong(m_canvas.height(), size.height(), offset.y());
    std::int64_t bytes = 0;
    for (const Cover& layer : m_pixels)
        bytes += landing(xs, ys, layer, layer) * kPixelTile;
    // A layer's mask shows the room added, so where the old canvas ends in the middle of a tile that tile is partly covered: at most
    // a line of tiles along each side.
    const std::int64_t edges = kMaskEdgeLines * std::int64_t{tilesAlong(size.width()) + tilesAlong(size.height())};
    for (const Mask& mask : m_masks)
        bytes += (landing(xs, ys, mask.any, mask.notFull) + edges) * kMaskTile;
    return bytes;
}

CanvasNeeds::CanvasNeeds(const DocumentState& state)
    : m_canvas(state.layers.size()),
      // Whatever shows now: onion skins may be switched on at any time. A track of one frame isn't an animation, but may be faded.
      m_twoPictures(state.animation.isAnimation() || std::ranges::any_of(state.animation.tracks, &AnimationTrack::faded)),
      m_styled(styles::anyShown(state.layers.root().children)),
      m_stack(m_canvas, state.layers.root().children, state.selection ? &*state.selection : nullptr) {
    for (const animation_ops::FramePlace& place : animation_ops::everyFrame(state.animation))
        if (const FrameHandle& layers = place.frame().layers) {
            const FrameLease held = layers->outline();  // first, so that layers in memory stay there while they are looked through
            if (const std::shared_ptr<const PackedFrame> packed = layers->packedOnly())
                m_frames.emplace_back(m_canvas, *packed);
            else if (held)
                m_frames.emplace_back(m_canvas, *held);
        }
}

std::int64_t CanvasNeeds::atPlayhead(const QSize& size, const std::function<std::int64_t(const Painted&)>& newTiles) const {
    const int pictures = m_twoPictures ? kAnimationPictures : 1;
    // The styles' tiles go with the old picture and are made for the new one, but there may not be all of them yet.
    const std::int64_t styleTiles = m_styled ? pictures * styles::StyleCache::kCanvasLimit : 0;
    return kWorkingBytes + newTiles(m_stack) + styleTiles +
           std::max(std::int64_t{0}, pictures * screenBytes(size) - screenBytesFreed(m_canvas));
}

// The new frames are kept whole beside the old ones up to the frame store's budget, with a packed copy of each; past it the store lets
// go of those used least recently, once they are packed. So those it lets wait, and the one being made, come on top. The old ones that
// could go are counted, since Left counts them as free, though they only go once the budget is full.
std::int64_t CanvasNeeds::total(const QSize& size, const std::function<std::int64_t(const Painted&)>& newTiles) const {
    const std::int64_t picture = atPlayhead(size, newTiles);
    if (m_frames.empty())
        return picture;
    std::int64_t frames = 0, largest = 0;
    for (const Painted& frame : m_frames) {
        const std::int64_t bytes = newTiles(frame);
        frames += bytes;
        largest = std::max(largest, bytes);
    }
    const std::shared_ptr<FrameStore> store = FrameStore::shared();
    if (!store)
        return picture + frames;
    std::int64_t whole = frames + store->reclaimableBytes();
    if (const std::int64_t budget = store->budget(); budget > 0)
        whole = std::min(whole, budget + largest * std::int64_t(FrameStore::kJobsAhead + 1));
    return picture + withPackedCopy(whole);
}

std::int64_t screenBytes(const QSize& canvas) {
    return screenBytesFreed(canvas) + screenBytesFreed(canvas) / kReducedShare;
}

std::int64_t screenBytesFreed(const QSize& canvas) {
    return std::int64_t{canvas.width()} * canvas.height() * kScreenPixelBytes;
}

std::int64_t newCanvasNeeds(const QSize& canvas) {
    return fullLayerBytes(canvas) / std::int64_t(sizeof(Tile)) * kPixelTile + screenBytes(canvas) + kWorkingBytes;
}

namespace {

// The amount said to be needed is at least this many times what is said to be left: one a little over the other would be written the
// same, as they are rounded to 0.1 GB (a tenth of the smallest amount written in GB).
constexpr double kShownApart = 1.1;

QString refusal(std::int64_t needs, std::int64_t left, std::int64_t allowed) {
    left = std::max(left, std::int64_t{0});
    needs = std::max(needs, std::int64_t(double(left) * kShownApart));
    return QCoreApplication::translate("CanvasMemory",
                                       "This size needs about %1 of memory. Doodlebold has about %2 left of the %3 it may use. You can "
                                       "raise it in Options › Performance.")
        .arg(memoryAmount(needs), memoryAmount(left), memoryAmount(allowed));
}

}

bool makeRoom(std::int64_t needs) {
    const std::int64_t allowed = stroke_memory::allowedBytes();
    const auto fits = [&] { return allowed <= 0 || needs <= leftOf(allowed); };
    if (fits())
        return true;
    if (const std::shared_ptr<FrameStore> store = FrameStore::shared()) {
        store->waitForJobsAtMost(0);  // a frame not packed yet can't go
        store->giveWay();
    }
    stroke_memory::giveBackFreed();
    return fits();
}

FrameCheck::FrameCheck(const DocumentState& state, const QSize& size, std::function<std::int64_t(const Painted&)> newTiles)
    : m_newTiles(std::move(newTiles)), m_heldBefore(stroke_memory::heldBytes()) {
    DocumentState picture = state;
    picture.animation = {};
    CanvasNeeds needs(picture);
    needs.m_twoPictures = true;
    m_atPlayhead = needs.atPlayhead(size, m_newTiles);
}

bool FrameCheck::fits(const DocumentState& frame) {
    if (!frame.animation.tracks.empty())
        return true;  // the canvas's own state, whose layers are those at the playhead; a frame held out of it has no timeline
    const std::int64_t whole = m_newTiles(Painted(frame.layers.size(), frame.layers.root().children));
    const std::int64_t needs = withPackedCopy(whole) + m_atPlayhead;
    if (makeRoom(needs))
        return true;
    // Said of the whole edit so far, not of this frame.
    const std::int64_t allowed = stroke_memory::allowedBytes();
    m_whyNot = refusal(stroke_memory::heldBytes() - m_heldBefore + needs, allowed - m_heldBefore, allowed);
    return false;
}

QString Left::whyNot(std::int64_t needs) {
    const std::int64_t allowed = stroke_memory::allowedBytes();
    if (allowed <= 0)
        return {};
    const auto left = [allowed] { return leftOf(allowed) + stroke_memory::givesWayBytes(); };
    std::int64_t bytes = left();
    if (needs > bytes && !m_gaveBack) {
        m_gaveBack = true;
        stroke_memory::giveBackFreed();
        bytes = left();
    }
    if (needs <= bytes)
        return {};
    return refusal(needs, bytes, allowed);
}

}
