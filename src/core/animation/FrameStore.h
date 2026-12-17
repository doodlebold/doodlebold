#pragma once

#include "core/animation/FrameLayers.h"
#include "core/raster/TiledImage.h"

#include <QImage>
#include <QObject>
#include <QSize>
#include <QString>

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <list>
#include <memory>
#include <set>
#include <mutex>
#include <atomic>
#include <thread>
#include <unordered_map>
#include <vector>

namespace doodlebold {

struct StoredTile;
struct TileSum;
struct FrameStoreBatch;
struct FrameStoreFolder;
struct FrameStoreCounts;

// A frame's layers packed (FrameStore): the layers without their pixels, and for each layer with pixels where its tiles are in
// the store. Every tile is packed once however many frames have it, and lives as long as one of them does.
struct PackedFrame {
    struct Place {
        TileCoord at;
        std::shared_ptr<StoredTile> tile;
    };
    struct Pixels {
        std::size_t node = 0;  // which layer: its place in a walk of the layers, each before its children
        std::vector<Place> places;
    };
    FrameNodes outline;
    std::vector<Pixels> pixels;
};

// A frame's preview (research, design part 3): its own layers composited, its track alone with its transparency, at half the
// canvas's size and at most kPreviewLongSide on the long side. Made once, with the handle's packing, so it is made again exactly
// when the frame changes (a new handle). Used where reading the frame's layers back would be too slow: the timeline's cells and
// scrubbing; never for onion skins, export, saving or anything a tool reads.
struct FramePreview {
    QSize size;          // px
    bool jpeg = false;   // a JPEG, else its premultiplied 8-bit pixels deflated
    std::shared_ptr<FrameStoreBatch> bytes;  // in RAM, or in the store's folder past kPreviewBudget
    // Decoded: premultiplied RGBA8888, `size`; null if its bytes can't be read.
    QImage image() const;
};

// Where the layers of frames away from the playhead go when memory is short (frames-off-memory research, design part 2): one
// store for the whole program, as UndoDisk is for the undo steps, keeping frames in three tiers.
//   1. In memory: those used most recently, up to the budget for frames kept whole (AppOptions::kFrameMemoryShare of the
//      memory Doodlebold may use), counted by their tiles, each once however many frames share it. The frames near the
//      playhead are always among them: the document holds them (Document::keepNearFrames).
//   2. Packed in RAM: every frame is packed once, on the store's own thread, as soon as it is made; past the budget, the frames
//      used least recently let go of their layers and keep only this. Up to kPackedShare of the budget.
//   3. On disk: past that, the oldest packed tiles go to files in the store's folder (root/run-…, run_folder), and pictures
//      from video (8-bit tiles) go there as soon as they are packed, or they alone would fill memory.
// The files are scratch, like the undo files: deleted when the program ends, and at the next start if it crashed. A frame's
// packed tiles can never be let go to keep under a limit (they may be its only copy): a full disk keeps them in RAM, and the
// store says so once (diskFull).
//
// The store's thread starts no job while a stroke paints, and runs at lowered priority, so painting never waits on it. Strokes
// are never packed: the frames at the playhead are layers of the stack. An edit of the whole state seals them into a handle
// (animation_ops::sealStack) for its undo step, and that handle is packed once the canvas is idle (waitForIdleCanvas).
class FrameStore : public QObject {
    Q_OBJECT
public:
    // The share of the budget for frames kept whole that packed tiles may take in RAM before the oldest go to disk. A drawn
    // frame packs to about 5 % of its size and a video frame to 10 to 25 % (research, run 2), so a quarter keeps about five
    // times as many drawn frames packed as whole: with a 16 GB machine's budget, 3.5 GB (AppOptions::kFrameMemoryShare), about
    // 0.9 GB, nearly three minutes of hand-drawn 1080p animation at 24 drawings a second (0.3 GB a minute) without touching the
    // disk. Half was weighed: it would take as much RAM again as the frames kept whole for a minute or two more.
    static constexpr double kPackedShare = 0.25;
    // The frames each side of the playhead that the document keeps in memory on every shown track, at least: a step to the next
    // frame shows at once. Two, or the onion skins' reach where that is more (research, design part 2).
    static constexpr int kNearFrames = 2;
    // How many threads unpack one frame read back, at most: the research's knee on 1080p video (4 → 8 threads read a frame 1.5×
    // faster, 1 → 4 threads 3×).
    static constexpr int kUnpackThreads = 8;
    // How many threads pack one frame, at most, giving way to strokes: the same knee (undo packing of a 1080p video frame,
    // 8 threads: 10 to 15 ms, against 73 to 112 on one).
    static constexpr int kPackThreads = 8;
    // Jobs that work making frames faster than they pack (an edit of every frame, loading, saving) lets wait for the store's thread
    // at once (waitForJobsAtMost): frames not packed yet are kept whole whatever the budget, so this many may wait, and the work
    // overlaps packing without outrunning it. 4: a 1080p video frame packs in 10 to 15 ms on 8 threads, about as long as an edit
    // or a read of it.
    static constexpr std::size_t kJobsAhead = 4;
    // A preview is half the canvas's size, its long side at most kPreviewLongSide px (the owner's answer of 2026-12-13: half, but
    // capped, so a 16 000 px canvas doesn't make 8 000 px previews). 960 is half of 1080p's long side: playback, the use that
    // needs them most, shows them at full canvas size, where a quarter was blurry (research); a 1080p frame's preview is 32 to
    // 70 KB as JPEG.
    static constexpr int kPreviewDivisor = 2;
    static constexpr int kPreviewLongSide = 960;
    // JPEG quality, 0 to 100, for an opaque frame's preview: the research's choice, 45 to 70 KB for a 1080p video frame.
    static constexpr int kPreviewJpegQuality = 80;
    // zlib's level for a preview's pixels, a frame with transparency's: the fastest. A drawn frame's mostly transparent pixels
    // deflate to about 35 KB anyway.
    static constexpr int kPreviewDeflateLevel = 1;
    // Bytes of previews kept in RAM; past it the oldest go to the store's folder. A minute of grainy 1080p video's previews take
    // about 100 MB (research), so this keeps some two and a half minutes' at hand.
    static constexpr std::int64_t kPreviewBudget = std::int64_t(256) << 20;
    // The share of the budget for frames kept whole that frames waiting to be packed may take before the store packs them though
    // the canvas is busy (waitForIdleCanvas): a frame not packed can't be let go of, so a canvas never quiet for long enough (a
    // value held on a key, edits on a long animation coming faster than the quiet time) would keep them whole past the budget. A
    // quarter, as kPackedShare: three quarters stay for the frames near the playhead and the rest. With a 1 GB budget that is
    // about fifteen whole 1080p frames, more than a drag leaves waiting (one frame for each track it changes), so a drag never
    // reaches it; less than half was weighed, and would pack during long edits that the wait was made to spare.
    static constexpr double kWaitingShare = 0.25;

    // Opens a run's folder under `root`; without one (it can't be made or locked) packed tiles all stay in RAM.
    explicit FrameStore(const QString& root);
    // The program's store: one that always ends on the thread it lives in, the main one. Its last reference can be let go of on
    // another thread (a frame forgetting itself on a reading or packing thread just as every other owner lets go); there it is
    // deleted by an event posted to the application. A QObject can't safely be deleted off its own thread while that thread may
    // deliver its queued calls (tellOnMainThread) or its signals to the window. Without an application to post to (core tests,
    // benches), it is deleted where it is let go of, and ~FrameStore detaches its thread if that is the one.
    static std::shared_ptr<FrameStore> make(const QString& root);
    // Waits for the job running, drops the others; the folder goes once the last frame that has tiles in it does.
    ~FrameStore() override;
    FrameStore(const FrameStore&) = delete;
    FrameStore& operator=(const FrameStore&) = delete;

    bool isOpen() const;
    QString runFolder() const;

    // The budget for frames kept whole, in bytes; at most 0: no limit (nothing is let go).
    void setBudget(std::int64_t wholeBytes);
    std::int64_t budget() const;
    std::int64_t wholeBytes() const;   // the tiles of the frames kept in memory, each counted once
    std::int64_t packedBytes() const;  // packed tiles kept in RAM
    std::int64_t diskBytes() const;    // packed tiles in the store's files
    std::int64_t previewBytes() const;  // previews kept in RAM
    std::int64_t waitingBytes() const;  // the tiles of the frames kept whole until they are packed, each counted once

    // The store new handles go to (FrameLayers::make); none: every frame stays in memory. The shared store's frames give way to
    // brushes (stroke_memory::setGivesWay): reclaimableBytes() and giveWay().
    static void setShared(std::shared_ptr<FrameStore> store);
    static std::shared_ptr<FrameStore> shared();
    // Deletes the folders under `root` of runs that ended without closing.
    static void removeLeftovers(const QString& root);
    // The bytes a tile takes packed in the store's files, as packTiles packs it: for Add Video's estimate.
    static std::size_t packedTileBytes(const Tile& tile);

    // The layers of the frames kept whole that could go at once, and letting go of them, for a stroke that needs the room: those
    // packed already that nobody else holds (not near the playhead, not loaded in the stack, not being read). Counted by their
    // tiles that no other handle shares, so a little under what going frees. A frame not packed yet can't go: one made just
    // before a stroke, since the store packs nothing while one paints.
    std::int64_t reclaimableBytes() const;
    void giveWay();

    // For tests and benches: until every packing and write asked for so far is done; and a handle packed if need be and let go
    // of at once (its layers stay in memory only while someone holds them).
    void waitForWork();
    void letGo(const FrameHandle& handle);
    // Until no more than `jobs` packings and writes wait for the store's thread: for work that makes frames faster than they
    // pack (animation_ops::onEveryFrame). On the thread painting a stroke it returns at once: the writer waits for the stroke's
    // end, which only that thread can bring. (Saving waits for the stroke's end before it reads the frames waiting in the file,
    // FileController::waitForStroke; this keeps any other read there from hanging.)
    void waitForJobsAtMost(std::size_t jobs);
    // A frame could not be read from `path`, the saved file that is its copy: told once a run for each file (savedFileUnreadable).
    void tellFileUnreadable(const QString& path);

signals:
    // A frame's tiles could not be written to the store's folder (a full disk): they stay in RAM. Once a run, on the main thread.
    void diskFull();
    // A frame's tiles could not be read back from the store's files (a file gone or damaged): they show transparent, and the
    // frame says so (FrameLayers::damaged). Once a run, on the main thread.
    void readFailed();
    // Frames could not be read from `path`, the saved file that is their copy: moved, deleted or changed since it was opened or
    // saved (FrameLayers::inFile). They show without their pixels, saving refuses them, and they come back if the file does. Once
    // a run for each file, on the main thread.
    void savedFileUnreadable(const QString& path);

private:
    friend class FrameLayers;

    struct Resident {
        std::weak_ptr<const FrameLayers> handle;
        std::vector<const Tile*> tiles;  // its tiles' addresses, alive while it is resident: it holds them
        bool packed = false;  // its layers can be let go of: packed, or its copy is a file (FrameLayers::inFile)
    };

    // A handle's layers are in memory, held by the store: the most recently used. `packed`: they can be let go of at once
    // (Resident::packed); else packed later. Either way its preview is made later if it has none. The caller holds the handle's
    // lock. trim() afterwards, without it.
    void adopt(const FrameLayers& handle, const FrameNodes& nodes, bool packed);
    // A handle's copy is a file now (FrameLayers::keepIn): its layers can be let go of. The caller holds the handle's lock.
    void letGoFreely(const FrameLayers& handle);
    // A handle's copy is no longer a file (FrameLayers::dropFile): it is packed before its layers can go. The caller holds the
    // handle's lock.
    void packAgain(const FrameLayers& handle);
    void touch(const FrameLayers& handle);
    void forget(const FrameLayers* handle);
    bool keeps(const FrameLayers* handle) const;
    // Lets go of the layers of the handles used least recently, past the budget, among those packed.
    void trim();
    void release(const Resident& r);  // under m_mutex
    // Marks a resident packed or waiting to be packed, keeping the count of what waits; under m_mutex. Returns whether what waits
    // has just gone past its limit (kWaitingShare): the writer is to be woken, outside the lock.
    bool setPacked(Resident& r, bool packed);
    bool waitingPastLimit() const;  // under m_mutex
    std::vector<FrameHandle> packedResidents() const;

    void packLater(std::weak_ptr<const FrameLayers> handle);
    void packNow(const FrameHandle& handle);
    std::shared_ptr<const PackedFrame> pack(const FrameNodes& nodes);
    std::vector<TilePtr> packTiles(const std::vector<TilePtr>& fresh, const std::vector<TileSum>& sums,
                                   std::vector<std::shared_ptr<StoredTile>>& stored);
    void keepPackedWithinRam(const std::shared_ptr<FrameStoreBatch>& batch, bool toDisk);
    std::shared_ptr<const FramePreview> makePreview(const FrameNodes& nodes);
    void keepPreviewsWithinRam(const std::shared_ptr<FrameStoreBatch>& bytes);
    void writeToDisk(const std::shared_ptr<FrameStoreBatch>& batch);
    // The tiles of `packed` back in memory (shared with any frame that has them in memory already), as layers.
    // `failed` is set if any tile couldn't be read back: it is left out (transparent).
    static FrameNodes unpack(const PackedFrame& packed, FrameStore* store, bool& failed);
    void tellReadFailed();
    void tellOnMainThread(const std::function<void()>& tell);
    void registerTile(const TilePtr& tile, const std::shared_ptr<StoredTile>& stored);
    std::shared_ptr<StoredTile> storedOf(const TilePtr& tile, const TileSum& sum);  // under m_mutex

    void send(std::function<void()> job);
    // Returns once no stroke paints, or the store is ending.
    void waitForStrokes();
    // Returns once the canvas is idle (canvas_idle), the store is ending, or someone waits for its jobs.
    void waitForIdleCanvas();
    // Someone waiting for the store's jobs, while it lasts: they run without waiting for the canvas to be idle.
    class Waiting {
    public:
        explicit Waiting(FrameStore& store);
        ~Waiting();
        Waiting(const Waiting&) = delete;
        Waiting& operator=(const Waiting&) = delete;

    private:
        FrameStore& m_store;
    };
    void writerLoop();

    std::shared_ptr<FrameStoreFolder> m_folder;
    std::shared_ptr<FrameStoreCounts> m_counts;
    std::shared_ptr<FrameStoreCounts> m_previewCounts;

    mutable std::mutex m_mutex;  // the rest up to the writer's
    std::list<Resident> m_lru;   // least recently used first
    std::unordered_map<const FrameLayers*, std::list<Resident>::iterator> m_residentAt;
    std::unordered_map<const Tile*, int> m_tileUses;  // by the resident handles: the budget counts each tile once
    std::unordered_map<const Tile*, int> m_waitingTileUses;  // by the residents not packed yet, each tile once
    std::atomic<bool> m_pastWaitingLimit{false};  // waitingPastLimit(), for the writer's wait, which can't take m_mutex
    // Every packed tile by the address of its tile in memory. A freed and reused address is never mistaken for it: the tile's
    // sum, or the stored tile's own weak pointer to a tile it read back, tells (storedOf).
    std::unordered_map<const Tile*, std::weak_ptr<StoredTile>> m_byAddress;
    std::size_t m_sweepAt = 0;  // m_byAddress's size at which entries of tiles gone are swept out
    std::deque<std::weak_ptr<FrameStoreBatch>> m_inRam;  // packed tiles kept in RAM, oldest first
    std::deque<std::weak_ptr<FrameStoreBatch>> m_previewsInRam;  // previews kept in RAM, oldest first
    std::int64_t m_budget = 0;
    bool m_toldDiskFull = false;
    bool m_toldReadFailed = false;
    std::set<QString> m_toldUnreadable;  // the saved files told of (tellFileUnreadable), under m_mutex
    std::uint64_t m_lastBatch = 0;

    // The writer: one thread of std::thread's (ThreadSanitizer follows it), running its jobs in the order sent.
    std::mutex m_jobsMutex;
    std::condition_variable m_wake;
    std::condition_variable m_idle;
    std::deque<std::function<void()>> m_jobs;
    bool m_busy = false;
    bool m_stopping = false;
    int m_waiting = 0;  // callers in waitForWork or waitForJobsAtMost (Waiting)
    // False once the store has ended on its own thread (~FrameStore): the writer then returns from the job it was in without
    // touching the store again. Shared with writerLoop, so it outlives the store.
    std::shared_ptr<std::atomic<bool>> m_alive = std::make_shared<std::atomic<bool>>(true);
    std::thread m_writer;  // last: started once the rest is made
};

}
