#pragma once

#include "core/raster/TiledImage.h"

#include <QSize>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <unordered_map>

// What a file Doodlebold opens may hold, the same for every format, checked before anything is allocated for it. Each writer
// refuses what its reader would refuse under the fixed limits, so nothing is saved that no machine opens again. The decode budget
// depends on the machine, so a writer doesn't check it: what doesn't fit here may open elsewhere, and refusing to save would lose
// the work. A format may keep a stricter limit of its own (PSD's layers, for Photoshop).
namespace doodlebold {

// The largest canvas side Doodlebold opens or creates, the baseline. A canvas also costs a full-size display
// image (4 bytes per pixel).
inline constexpr int kMaxCanvasSide = 16384;

namespace file_limits {

// Layers and folders in a file, the canvas's and every animation frame's together: far past what a painting uses (Clip Studio
// Paint allows 10,000, Photoshop about 8,000), and a bound on the file's layer list, which is read before any pixel. 30,000, half
// as many again as the 20,000 it was (2026-12-13), for animations: Add Video makes a layer a picture, so a video of about 40
// minutes at 12 pictures a second, or 16 at 30, fits with its drawings. Opening a file at the limit reads the list and keeps each
// away frame's outline only (frames are read from the file when wanted): its cost is in the frame store's checkpoint 3 report.
inline constexpr int kMaxLayers = 30000;

// Frames in a .doodle, the tracks' and the composites' together: over an hour at 24 a second, and a bound on the file's list of
// them, which is read before any pixel.
inline constexpr int kMaxFrames = 100000;

// Beats a track may last: kMaxFrames of the longest blocks (AnimationFrame::kMaxBlockBeats), which is what a file could always say.
// It bounds what the holds past AnimationFrame::kMaxHold add up to, copied over and over, so a track's beats still count in an int
// (which ends at about 2,147 million). 694 days at 24 a second.
inline constexpr int kMaxTrackBeats = 1'440'000'000;

// Composites in a .doodle: far past what an animation uses, and a bound on their list.
inline constexpr int kMaxComposites = 1000;

// The next id a .doodle may give its tracks, and its composites. A deleted one's id isn't used again, so this bounds how many a canvas
// has ever had: a thousand million, which no painter reaches, only a damaged file. It is under half of what an int holds, so the ids
// one edit hands out before it is refused (pastFileLimits) can't run past that.
inline constexpr int kMaxNextId = 1'000'000'000;

// The largest layer, in pixels: a layer as large as the largest canvas.
inline constexpr std::int64_t kMaxLayerPixels = std::int64_t{kMaxCanvasSide} * kMaxCanvasSide;

// A canvas's resolution, in pixels per inch: the range a .doodle file holds (its reader refuses others). What opens another format,
// a plugin included, and Image Size keep to it, so a canvas can always be saved and opened again: infinity or 1e300 would be
// written where JSON can't hold it, and overflow the dots per metre a picture file stores. The most is far past any printer's.
inline constexpr double kLeastResolution = 1.0;
inline constexpr double kMostResolution = 100000.0;

// What a file's pictures may take once decoded, in bytes: what this process may use (stroke_memory::allowedBytes), as a file past
// it couldn't open anyway and would take the machine's memory first. 0 if it can't say, and then only the limits above hold.
std::int64_t decodeBudgetBytes();

// In place of decodeBudgetBytes(), for tests: 0 is the machine's own.
inline std::atomic<std::int64_t>& decodeBudgetOverride() {
    static std::atomic<std::int64_t> value{0};
    return value;
}

// The decoded bytes of one file as it is read, taken before each is allocated. What is only needed while a layer is decoded is
// given back after it, so a file counts for what it keeps: the empty tiles a layer reaches over cost nothing, and equal ones are kept
// once. Any thread may call it.
class DecodeBudget {
public:
    DecodeBudget() : m_left(decodeBudgetBytes()), m_unlimited(m_left <= 0) {}
    // For reading back a file just written, to check it (DoodleFormat's safe save): no limit, as a writer checks none (above).
    struct ReadingBack {};
    explicit DecodeBudget(ReadingBack) : m_left(0), m_unlimited(true) {}
    // False once the file's pictures would take more than the budget; nothing is taken then.
    bool take(std::int64_t bytes) {
        if (m_unlimited)
            return true;
        std::int64_t left = m_left;
        while (bytes <= left)
            if (m_left.compare_exchange_weak(left, left - bytes))
                return true;
        return false;
    }
    void giveBack(std::int64_t bytes) { m_left += bytes; }
    // The tile to put in a layer for `tile`, whose sizeof(Tile) was taken: one equal to it that the file already holds, and then the
    // bytes are given back, or else `tile`. A file lists every layer's tiles in full, so the copies of a layer or of an animation
    // frame, which shared theirs when they were saved, would otherwise each take the memory of the first.
    TilePtr kept(TilePtr tile);
    // Lets go of the tiles kept to share: a reading that lets each layer go once it is compared (a save's read-back) then frees it,
    // its equal tiles shared within it (a fill's thousands as one) but not with the layers after.
    void forgetKept();

private:
    std::atomic<std::int64_t> m_left;
    const bool m_unlimited;
    std::mutex m_mutex;                               // guards m_kept
    std::unordered_map<std::size_t, TilePtr> m_kept;  // by the hash of their pixels
};

}

}
