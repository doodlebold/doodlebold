#include "core/animation/FrameStore.h"

#include "core/animation/FrameTileCodec.h"
#include "core/raster/TileSum.h"
#include "core/document/UndoTileCodec.h"
#include "core/io/Inflate.h"
#include "core/io/JpegCodec.h"
#include "core/layers/Compositor.h"
#include "core/io/RunFolder.h"
#include "core/paint/StrokeMemory.h"
#include "core/util/CanvasIdle.h"
#include "core/util/ParallelFor.h"
#include "core/util/StrokesPainting.h"
#include "core/util/ThreadPriority.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QLockFile>
#include <QThread>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>
#include <map>
#include <unordered_set>

namespace doodlebold {

// The store's run folder. It goes with the last packed tiles written in it, which may outlive the store (a frame let go keeps
// its tiles where they are).
struct FrameStoreFolder {
    QString path;
    std::unique_ptr<QLockFile> lock;

    ~FrameStoreFolder() {
        if (!lock)
            return;
        lock.reset();  // first: Windows deletes no file that is open
        QDir(path).removeRecursively();
    }
};

struct FrameStoreCounts {
    std::atomic<std::int64_t> ram{0};
    std::atomic<std::int64_t> disk{0};
};

// The tiles packed together when one frame was packed: in RAM, or once written, in a file of their own.
struct FrameStoreBatch {
    std::mutex mutex;                  // guards the three below
    std::vector<std::uint8_t> bytes;   // while in RAM
    QString file;                      // once written
    bool stays = false;                // its write failed: kept in RAM for good
    std::int64_t size = 0;
    std::shared_ptr<FrameStoreFolder> folder;
    std::shared_ptr<FrameStoreCounts> counts;

    ~FrameStoreBatch() {
        if (file.isEmpty()) {
            counts->ram -= size;
            return;
        }
        counts->disk -= size;
        QFile::remove(file);
    }
};

// One tile packed, shared by every packed frame that has it.
struct StoredTile {
    std::shared_ptr<FrameStoreBatch> batch;
    std::uint32_t offset = 0;
    std::uint32_t size = 0;
    bool eightBit = false;  // packed by frame_codec (kStorePrediction), else by undo_codec
    TileSum sum;
    std::mutex mutex;       // guards `live`; never held while taking the store's lock
    // The tile in memory while any frame has it there, only for a tile the store read back itself (unpack): that one has an
    // allocation of its own, so this keeps none of its pixels. A tile made with make_shared, as painting makes them, shares one
    // allocation with its count, and a weak pointer to it would keep its 32 KB however long after it was let go.
    std::weak_ptr<const Tile> live;
};

namespace {

// miniz's level for the store, 1 (fastest) to 10: the writer packs every frame made, so as fast as it goes. Level 6 saves only
// 1 to 11 % more on video tiles at several times the time (research, "The 8-bit packing").
constexpr int kStoreLevel = 1;
// Its 8-bit tiles' high bytes are kept as differences from the ones above (frame_codec::Prediction): 10 to 23 % less of the
// store's disk than from the left on most video, as fast (animation-storage-2 research). Only the store reads them.
constexpr frame_codec::Prediction kStorePrediction = frame_codec::Prediction::Above;
// A batch whose tiles are mostly 8-bit ones is a picture from a video: it goes to disk as soon as it is packed (more than half
// of its tiles; drawn frames have none).
constexpr int kHalf = 2;
// m_byAddress is swept of entries whose tiles are gone when it has grown to this many times its size after the last sweep, and
// never below kLeastSweep entries, so a sweep costs a fraction of the packing that grew it.
constexpr std::size_t kSweepGrowth = 2;
constexpr std::size_t kLeastSweep = 4096;
// Items a parallel loop of the store's runs at the least on more than one thread: its loops hand out chunks, one a thread.
constexpr int kLeastChunksInParallel = 2;

std::mutex s_sharedMutex;
std::shared_ptr<FrameStore> s_shared;  // under s_sharedMutex

// Every layer of the list, each before its children.
void walk(const FrameNodes& nodes, std::vector<const LayerNode*>& out) {
    for (const LayerNode& n : nodes) {
        out.push_back(&n);
        walk(n.children, out);
    }
}

void walk(FrameNodes& nodes, std::vector<LayerNode*>& out) {
    for (LayerNode& n : nodes) {
        out.push_back(&n);
        walk(n.children, out);
    }
}

std::vector<const Tile*> tilesOf(const FrameNodes& nodes) {
    std::vector<const LayerNode*> all;
    walk(nodes, all);
    std::unordered_set<const Tile*> seen;
    std::vector<const Tile*> out;
    for (const LayerNode* n : all)
        for (const auto& [coord, tile] : n->pixels.tiles())
            if (tile && seen.insert(tile.get()).second)
                out.push_back(tile.get());
    return out;
}


std::int64_t tileBytes(std::size_t tiles) {
    return static_cast<std::int64_t>(tiles) * static_cast<std::int64_t>(sizeof(Tile));
}

bool unpackTile(const std::vector<std::uint8_t>& packed, bool eightBit, Tile& into) {
    return eightBit ? frame_codec::unpackEightBit(packed.data(), packed.size(), into, kStorePrediction)
                    : undo_codec::unpack(packed.data(), packed.size(), into);
}

// The canvas's size, from the first layer that has one (folders have none of their own).
QSize canvasOf(const FrameNodes& nodes) {
    std::vector<const LayerNode*> layers;
    walk(nodes, layers);
    for (const LayerNode* n : layers)
        if (!n->pixels.size().isEmpty())
            return n->pixels.size();
    return {};
}

// Samples a preview pixel averages along each side, at most: all the canvas pixels it covers at half size (2 × 2), and as many as
// TiledImage::thumbnail takes (4 × 4) where a canvas capped at kPreviewLongSide is reduced further. Made for previews rather than
// with thumbnail(), which takes 4 × 4 everywhere on one thread: 17 ms a 1080p frame against about 2 here.
constexpr int kPreviewSamples = 4;
// Output rows a thread takes at once, so each looks its rows' tiles up together.
constexpr int kPreviewRowsInParallel = 2;

// `flat` reduced to `out`, each pixel the mean of samples spread evenly over the canvas pixels it covers: premultiplied RGBA8888.
QImage downscaled(const TiledImage& flat, QSize out) {
    QImage picture(out, QImage::Format_RGBA8888_Premultiplied);
    const double scaleX = double(flat.size().width()) / out.width();
    const double scaleY = double(flat.size().height()) / out.height();
    const int samplesX = std::clamp(int(std::ceil(scaleX)), 1, kPreviewSamples);
    const int samplesY = std::clamp(int(std::ceil(scaleY)), 1, kPreviewSamples);
    std::vector<int> columns;  // each output column's sample columns, in canvas pixels
    for (int x = 0; x < out.width(); ++x)
        for (int i = 0; i < samplesX; ++i)
            columns.push_back(std::min(flat.size().width() - 1, int((x + (i + 0.5) / samplesX) * scaleX)));
    const int count = samplesX * samplesY;
    parallelFor(out.height(), [&](int y) {
        std::vector<std::array<int, 4>> sums(std::size_t(out.width()), std::array<int, 4>{});
        std::vector<const Tile*> rowTiles(std::size_t(flat.tilesX()));
        for (int j = 0; j < samplesY; ++j) {
            const int py = std::min(flat.size().height() - 1, int((y + (j + 0.5) / samplesY) * scaleY));
            for (int tx = 0; tx < flat.tilesX(); ++tx)
                rowTiles[std::size_t(tx)] = flat.tile(tx, py / Tile::kSize);
            for (int x = 0; x < out.width(); ++x)
                for (int i = 0; i < samplesX; ++i) {
                    const int px = columns[std::size_t(x * samplesX + i)];
                    if (const Tile* t = rowTiles[std::size_t(px / Tile::kSize)]) {
                        const Channel* v = t->at(px % Tile::kSize, py % Tile::kSize);
                        for (std::size_t c = 0; c < 4; ++c)
                            sums[std::size_t(x)][c] += v[c];
                    }
                }
        }
        uchar* row = picture.scanLine(y);
        for (int x = 0; x < out.width(); ++x)
            for (std::size_t c = 0; c < 4; ++c)
                row[x * 4 + int(c)] = toUnorm8(sums[std::size_t(x)][c] / count);
    }, kPreviewRowsInParallel);
    return picture;
}

bool opaque(const QImage& picture) {
    constexpr int kAlphaByte = 3;  // of a pixel of RGBA8888
    constexpr uchar kOpaque = 0xff;
    for (int y = 0; y < picture.height(); ++y) {
        const uchar* row = picture.constScanLine(y);
        for (int x = 0; x < picture.width(); ++x)
            if (row[x * 4 + kAlphaByte] != kOpaque)
                return false;
    }
    return true;
}

// A batch's bytes, from RAM or from its file.
std::vector<std::uint8_t> bytesOf(FrameStoreBatch& batch) {
    QString file;
    {
        const std::scoped_lock lock(batch.mutex);
        if (batch.file.isEmpty())
            return batch.bytes;
        file = batch.file;  // once written a batch stays in its file
    }
    QFile in(file);
    if (!in.open(QIODevice::ReadOnly))
        return {};
    const QByteArray all = in.readAll();
    return {all.begin(), all.end()};
}

// The packed bytes of `tiles`, from RAM or from their files: each file opened once.
std::vector<std::vector<std::uint8_t>> packedBytesOf(const std::vector<StoredTile*>& tiles) {
    std::vector<std::vector<std::uint8_t>> out(tiles.size());
    std::map<QString, std::vector<std::size_t>> fromFiles;
    for (std::size_t i = 0; i < tiles.size(); ++i) {
        const StoredTile& t = *tiles[i];
        const std::scoped_lock lock(t.batch->mutex);
        if (t.batch->file.isEmpty()) {
            const auto first = t.batch->bytes.begin() + std::ptrdiff_t(t.offset);
            out[i].assign(first, first + std::ptrdiff_t(t.size));
        } else {
            fromFiles[t.batch->file].push_back(i);  // once written a batch stays in its file: no lock needed to read it
        }
    }
    for (const auto& [path, indices] : fromFiles) {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly))
            continue;  // its tiles left unread: the frame says it is damaged, once (FrameLayers::read)
        for (const std::size_t i : indices) {
            out[i].resize(tiles[i]->size);
            if (!file.seek(tiles[i]->offset) ||
                file.read(reinterpret_cast<char*>(out[i].data()), qint64(tiles[i]->size)) != qint64(tiles[i]->size))
                out[i].clear();
        }
    }
    return out;
}

}

FrameStore::FrameStore(const QString& root)
    : m_folder(std::make_shared<FrameStoreFolder>()), m_counts(std::make_shared<FrameStoreCounts>()),
      m_previewCounts(std::make_shared<FrameStoreCounts>()), m_writer(&FrameStore::writerLoop, this) {
    run_folder::Opened run = run_folder::open(root);
    m_folder->path = run.path;
    m_folder->lock = std::move(run.lock);
}

std::shared_ptr<FrameStore> FrameStore::make(const QString& root) {
    return std::shared_ptr<FrameStore>(new FrameStore(root), [](FrameStore* store) {
        QCoreApplication* app = QCoreApplication::instance();
        if (!app || QThread::currentThread() == store->thread()) {
            delete store;
            return;
        }
        QMetaObject::invokeMethod(app, [store] { delete store; }, Qt::QueuedConnection);
    });
}

FrameStore::~FrameStore() {
    std::deque<std::function<void()>> dropped;  // let go of after the writer has ended, outside the lock
    {
        const std::lock_guard<std::mutex> lock(m_jobsMutex);
        dropped.swap(m_jobs);
        m_stopping = true;
    }
    m_wake.notify_all();
    strokes_painting::wakeWaiting();  // a writer waiting for a stroke's end stops
    canvas_idle::wakeWaiting();       // and one waiting for the canvas to be idle
    // Let go of on its own thread, where there is no application to post the deletion to (FrameStore::make): a job there held the
    // last reference (a frame it packed, nobody else's, forgetting itself as it ended, while every other owner let go). A thread
    // can't join itself ("Resource deadlock avoided"); it is left to end on its own as it gets back from that job (writerLoop
    // checks m_alive).
    if (std::this_thread::get_id() == m_writer.get_id()) {
        m_alive->store(false);
        m_writer.detach();
        return;
    }
    m_writer.join();
}

bool FrameStore::isOpen() const {
    return m_folder->lock && m_folder->lock->isLocked();
}

QString FrameStore::runFolder() const {
    return m_folder->path;
}

void FrameStore::setBudget(std::int64_t wholeBytes) {
    bool wake = false;
    {
        const std::scoped_lock lock(m_mutex);
        m_budget = wholeBytes;
        const bool past = waitingPastLimit();
        const bool was = m_pastWaitingLimit.exchange(past);
        wake = past && !was;
    }
    if (wake)
        canvas_idle::wakeWaiting();
    trim();
}

std::int64_t FrameStore::budget() const {
    const std::scoped_lock lock(m_mutex);
    return m_budget;
}

std::int64_t FrameStore::wholeBytes() const {
    const std::scoped_lock lock(m_mutex);
    return tileBytes(m_tileUses.size());
}

std::int64_t FrameStore::waitingBytes() const {
    const std::scoped_lock lock(m_mutex);
    return tileBytes(m_waitingTileUses.size());
}

std::int64_t FrameStore::packedBytes() const {
    return m_counts->ram;
}

std::int64_t FrameStore::diskBytes() const {
    return m_counts->disk;
}

std::int64_t FrameStore::previewBytes() const {
    return m_previewCounts->ram;
}

void FrameStore::setShared(std::shared_ptr<FrameStore> store) {
    const std::weak_ptr<FrameStore> weak = store;
    {
        const std::scoped_lock lock(s_sharedMutex);
        s_shared = std::move(store);
    }
    if (weak.expired()) {
        stroke_memory::setGivesWay({});
        return;
    }
    stroke_memory::setGivesWay({[weak] {
                                    const std::shared_ptr<FrameStore> s = weak.lock();
                                    return s ? s->reclaimableBytes() : 0;
                                },
                                [weak] {
                                    if (const std::shared_ptr<FrameStore> s = weak.lock())
                                        s->giveWay();
                                }});
}

std::shared_ptr<FrameStore> FrameStore::shared() {
    const std::scoped_lock lock(s_sharedMutex);
    return s_shared;
}

void FrameStore::removeLeftovers(const QString& root) {
    for (const QFileInfo& run : run_folder::runs(root))
        if (!run_folder::inUse(run.absoluteFilePath()))
            QDir(run.absoluteFilePath()).removeRecursively();
}

void FrameStore::adopt(const FrameLayers& handle, const FrameNodes& nodes, bool packed) {
    bool wake = false;
    {
        const std::scoped_lock lock(m_mutex);
        if (const auto it = m_residentAt.find(&handle); it != m_residentAt.end()) {
            m_lru.splice(m_lru.end(), m_lru, it->second);
            return;
        }
        Resident r{handle.weak_from_this(), tilesOf(nodes), true};
        for (const Tile* t : r.tiles)
            ++m_tileUses[t];
        m_lru.push_back(std::move(r));
        m_residentAt[&handle] = std::prev(m_lru.end());
        wake = setPacked(m_lru.back(), packed);
    }
    if (!packed || !handle.m_preview)
        packLater(handle.weak_from_this());
    if (wake)
        canvas_idle::wakeWaiting();
}

void FrameStore::packAgain(const FrameLayers& handle) {
    bool wake = false;
    {
        const std::scoped_lock lock(m_mutex);
        if (const auto it = m_residentAt.find(&handle); it != m_residentAt.end())
            wake = setPacked(*it->second, false);
    }
    packLater(handle.weak_from_this());
    if (wake)
        canvas_idle::wakeWaiting();
}

void FrameStore::letGoFreely(const FrameLayers& handle) {
    const std::scoped_lock lock(m_mutex);
    if (const auto it = m_residentAt.find(&handle); it != m_residentAt.end())
        setPacked(*it->second, true);
}

bool FrameStore::setPacked(Resident& r, bool packed) {
    if (r.packed != packed) {
        r.packed = packed;
        for (const Tile* t : r.tiles) {
            if (!packed)
                ++m_waitingTileUses[t];
            else if (const auto it = m_waitingTileUses.find(t); it != m_waitingTileUses.end() && --it->second == 0)
                m_waitingTileUses.erase(it);
        }
    }
    const bool past = waitingPastLimit();
    const bool was = m_pastWaitingLimit.exchange(past);
    return past && !was;
}

bool FrameStore::waitingPastLimit() const {
    return m_budget > 0 && double(tileBytes(m_waitingTileUses.size())) > kWaitingShare * double(m_budget);
}

void FrameStore::touch(const FrameLayers& handle) {
    const std::scoped_lock lock(m_mutex);
    if (const auto it = m_residentAt.find(&handle); it != m_residentAt.end())
        m_lru.splice(m_lru.end(), m_lru, it->second);
}

void FrameStore::forget(const FrameLayers* handle) {
    const std::scoped_lock lock(m_mutex);
    const auto it = m_residentAt.find(handle);
    if (it == m_residentAt.end())
        return;
    release(*it->second);
    m_lru.erase(it->second);
    m_residentAt.erase(it);
}

bool FrameStore::keeps(const FrameLayers* handle) const {
    const std::scoped_lock lock(m_mutex);
    return m_residentAt.contains(handle);
}

void FrameStore::release(const Resident& r) {
    for (const Tile* t : r.tiles) {
        if (const auto it = m_tileUses.find(t); it != m_tileUses.end() && --it->second == 0)
            m_tileUses.erase(it);
        if (r.packed)
            continue;
        if (const auto it = m_waitingTileUses.find(t); it != m_waitingTileUses.end() && --it->second == 0)
            m_waitingTileUses.erase(it);
    }
    m_pastWaitingLimit = waitingPastLimit();
}

// The handles are chosen under the store's lock, and let go of under their own, never both: a handle's lock is always taken
// first (read() takes the store's inside it). Every handle locked here is let go of only after the store's lock: the last
// reference to one ending under it would forget() it, taking the lock again.
void FrameStore::trim() {
    std::vector<FrameHandle> chosen;
    std::vector<FrameHandle> passed;
    {
        const std::scoped_lock lock(m_mutex);
        if (m_budget <= 0)
            return;
        for (auto it = m_lru.begin(); it != m_lru.end() && tileBytes(m_tileUses.size()) > m_budget;) {
            FrameHandle handle = it->handle.lock();
            if (!handle || !it->packed) {
                ++it;  // a handle ending is forgotten in its destructor; one not packed yet can't be let go of
                if (handle)
                    passed.push_back(std::move(handle));
                continue;
            }
            release(*it);
            m_residentAt.erase(handle.get());
            it = m_lru.erase(it);
            chosen.push_back(std::move(handle));
        }
    }
    for (const FrameHandle& handle : chosen) {
        const std::scoped_lock lock(handle->m_mutex);
        if (!keeps(handle.get()))  // not read again meanwhile
            handle->m_resident.reset();
    }
    if (!chosen.empty())
        send([] { stroke_memory::giveBackFreed(); });  // on the writer, rather than a thread of its own each time
}

std::vector<FrameHandle> FrameStore::packedResidents() const {
    std::vector<FrameHandle> out;
    const std::scoped_lock lock(m_mutex);
    for (const Resident& r : m_lru)
        if (r.packed)
            if (FrameHandle handle = r.handle.lock())
                out.push_back(std::move(handle));
    return out;  // let go of after the lock (trim says why)
}

std::int64_t FrameStore::reclaimableBytes() const {
    const std::vector<FrameHandle> handles = packedResidents();
    std::size_t tiles = 0;
    for (const FrameHandle& handle : handles) {
        const std::scoped_lock lock(handle->m_mutex);
        if (!handle->m_resident || handle->m_resident.use_count() != 1)
            continue;  // held by someone besides the store
        std::vector<const LayerNode*> layers;
        walk(*handle->m_resident, layers);
        for (const LayerNode* n : layers)
            for (const auto& [coord, tile] : n->pixels.tiles())
                tiles += tile && tile.use_count() == 1;
    }
    return tileBytes(tiles);
}

void FrameStore::giveWay() {
    const std::vector<FrameHandle> handles = packedResidents();
    for (const FrameHandle& handle : handles) {
        const std::scoped_lock lock(handle->m_mutex);
        if (!handle->m_resident || handle->m_resident.use_count() != 1)
            continue;
        {
            const std::scoped_lock storeLock(m_mutex);
            if (const auto it = m_residentAt.find(handle.get()); it != m_residentAt.end()) {
                release(*it->second);
                m_lru.erase(it->second);
                m_residentAt.erase(it);
            }
        }
        handle->m_resident.reset();
    }
}

void FrameStore::letGo(const FrameHandle& handle) {
    waitForWork();  // packed by now, unless packing failed
    {
        const std::scoped_lock lock(m_mutex);
        const auto it = m_residentAt.find(handle.get());
        if (it == m_residentAt.end() || !it->second->packed)
            return;
        release(*it->second);
        m_lru.erase(it->second);
        m_residentAt.erase(it);
    }
    const std::scoped_lock lock(handle->m_mutex);
    if (!keeps(handle.get()))
        handle->m_resident.reset();
}

void FrameStore::packLater(std::weak_ptr<const FrameLayers> handle) {
    // The store outlives its jobs (its destructor waits for them), and a job holds the handle weakly: one let go of before its
    // turn isn't packed.
    send([this, handle = std::move(handle)] { packNow(handle.lock()); });
}

// Packs a frame and makes its preview; a frame whose copy is a file gets only its preview. A frame saved into a file meanwhile
// (keepIn) keeps the file as its copy, and the packing is dropped.
void FrameStore::packNow(const FrameHandle& handle) {
    if (!handle)
        return;
    FrameLease nodes;
    bool canGo = false;  // packed already, or its copy is a file
    bool previewed = false;
    {
        const std::scoped_lock lock(handle->m_mutex);
        canGo = handle->m_packed || handle->m_load;
        previewed = handle->m_preview != nullptr;
        if (canGo && previewed)
            return;
        nodes = handle->liveNodes();
    }
    if (!nodes)
        return;
    std::shared_ptr<const PackedFrame> packed;
    if (!canGo) {
        packed = pack(*nodes);
        if (!packed)
            return;  // miniz failed: the frame stays in memory
    }
    std::shared_ptr<const FramePreview> preview = previewed ? nullptr : makePreview(*nodes);  // from the tiles while in memory
    {
        const std::scoped_lock lock(handle->m_mutex);
        if (packed && !handle->m_load)
            handle->m_packed = std::move(packed);
        if (preview && !handle->m_preview)
            handle->m_preview = std::move(preview);
    }
    {
        const std::scoped_lock lock(m_mutex);
        if (const auto it = m_residentAt.find(handle.get()); it != m_residentAt.end())
            setPacked(*it->second, true);
    }
    trim();
}

// A tile the store read back is known for sure while it lives; any other by its sum (the address may be a tile gone, used again).
std::shared_ptr<StoredTile> FrameStore::storedOf(const TilePtr& tile, const TileSum& sum) {
    const auto it = m_byAddress.find(tile.get());
    if (it == m_byAddress.end())
        return nullptr;
    std::shared_ptr<StoredTile> stored = it->second.lock();
    if (!stored)
        return nullptr;
    {
        const std::scoped_lock lock(stored->mutex);
        if (const TilePtr live = stored->live.lock())
            return live == tile ? stored : nullptr;
    }
    return stored->sum == sum ? stored : nullptr;
}

void FrameStore::registerTile(const TilePtr& tile, const std::shared_ptr<StoredTile>& stored) {
    const std::scoped_lock lock(m_mutex);
    m_byAddress[tile.get()] = stored;
    if (m_byAddress.size() < m_sweepAt)
        return;
    std::erase_if(m_byAddress, [](const auto& entry) { return entry.second.expired(); });
    m_sweepAt = std::max(kLeastSweep, m_byAddress.size() * kSweepGrowth);
}

std::shared_ptr<const PackedFrame> FrameStore::pack(const FrameNodes& nodes) {
    auto out = std::make_shared<PackedFrame>();
    out->outline = nodes;
    std::vector<const LayerNode*> layers;
    walk(nodes, layers);
    std::vector<LayerNode*> outline;
    walk(out->outline, outline);
    // Each different tile once, found in the store by its address, or packed now.
    std::vector<TilePtr> distinct;
    std::unordered_map<const Tile*, std::shared_ptr<StoredTile>> found;
    for (const LayerNode* n : layers)
        for (const auto& [coord, tile] : n->pixels.tiles())
            if (tile && found.emplace(tile.get(), nullptr).second)
                distinct.push_back(tile);
    std::vector<TileSum> sums(distinct.size());
    for (std::size_t i = 0; i < distinct.size(); ++i)
        sums[i] = sumOf(*distinct[i]);
    std::vector<TilePtr> fresh;
    std::vector<TileSum> freshSums;
    {
        const std::scoped_lock lock(m_mutex);
        for (std::size_t i = 0; i < distinct.size(); ++i) {
            std::shared_ptr<StoredTile> stored = storedOf(distinct[i], sums[i]);
            if (!stored) {
                fresh.push_back(distinct[i]);
                freshSums.push_back(sums[i]);
            }
            found[distinct[i].get()] = std::move(stored);
        }
    }
    std::vector<std::shared_ptr<StoredTile>> stored;
    if (!fresh.empty() && packTiles(fresh, freshSums, stored).size() != fresh.size())
        return nullptr;
    for (std::size_t i = 0; i < fresh.size(); ++i) {
        found[fresh[i].get()] = stored[i];
        registerTile(fresh[i], stored[i]);
    }
    for (std::size_t i = 0; i < layers.size(); ++i) {
        const TiledImage& pixels = layers[i]->pixels;
        outline[i]->pixels = TiledImage(pixels.size());
        if (pixels.isEmpty())
            continue;
        PackedFrame::Pixels placed{i, {}};
        for (const auto& [coord, tile] : pixels.tiles())
            if (tile)
                placed.places.push_back({coord, found.at(tile.get())});
        out->pixels.push_back(std::move(placed));
    }
    return out;
}

std::size_t FrameStore::packedTileBytes(const Tile& tile) {
    thread_local frame_codec::EightBitPacker picture(kStoreLevel, kStorePrediction);  // miniz's compressor, made once a thread
    thread_local undo_codec::TilePacker painted;
    return (frame_codec::isEightBit(tile) ? picture.pack(tile) : painted.pack(tile)).size();
}

// The tiles packed into one batch, on up to kPackThreads threads giving way to strokes. Returns those packed, all of them or
// none (miniz failed); `stored` gets their stored tiles.
std::vector<TilePtr> FrameStore::packTiles(const std::vector<TilePtr>& fresh, const std::vector<TileSum>& sums,
                                           std::vector<std::shared_ptr<StoredTile>>& stored) {
    const int n = static_cast<int>(fresh.size());
    std::vector<std::vector<std::uint8_t>> packed(fresh.size());
    std::vector<char> eightBit(fresh.size());
    const int chunks = std::min(kPackThreads, n);
    parallelForGivingWay(
        chunks,
        [&](int chunk) {
            undo_codec::TilePacker painted;
            frame_codec::EightBitPacker picture(kStoreLevel, kStorePrediction);
            for (int i = chunk; i < n; i += chunks) {
                waitForStrokes();  // a stroke begun since the job did: paused within a tile
                const Tile& t = *fresh[std::size_t(i)];
                eightBit[std::size_t(i)] = frame_codec::isEightBit(t);
                packed[std::size_t(i)] = eightBit[std::size_t(i)] ? picture.pack(t) : painted.pack(t);
            }
        },
        kLeastChunksInParallel);
    if (std::ranges::any_of(packed, [](const auto& p) { return p.empty(); }))
        return {};
    auto batch = std::make_shared<FrameStoreBatch>();
    batch->folder = m_folder;
    batch->counts = m_counts;
    int eightBitTiles = 0;
    for (std::size_t i = 0; i < fresh.size(); ++i) {
        auto t = std::make_shared<StoredTile>();
        t->batch = batch;
        t->offset = static_cast<std::uint32_t>(batch->bytes.size());
        t->size = static_cast<std::uint32_t>(packed[i].size());
        t->eightBit = eightBit[i] != 0;
        t->sum = sums[i];  // no weak pointer to the tile: see StoredTile::live
        batch->bytes.insert(batch->bytes.end(), packed[i].begin(), packed[i].end());
        eightBitTiles += eightBit[i];
        stored.push_back(std::move(t));
    }
    batch->size = static_cast<std::int64_t>(batch->bytes.size());
    m_counts->ram += batch->size;
    keepPackedWithinRam(batch, eightBitTiles * kHalf > n);
    return fresh;
}

void FrameStore::keepPackedWithinRam(const std::shared_ptr<FrameStoreBatch>& batch, bool toDisk) {
    if (toDisk) {
        writeToDisk(batch);
        return;
    }
    std::int64_t allowed = 0;
    bool limited = false;
    {
        const std::scoped_lock lock(m_mutex);
        m_inRam.push_back(batch);
        limited = m_budget > 0;
        allowed = static_cast<std::int64_t>(static_cast<double>(m_budget) * kPackedShare);
    }
    while (limited && m_counts->ram > allowed) {
        std::shared_ptr<FrameStoreBatch> oldest;
        {
            const std::scoped_lock lock(m_mutex);
            if (m_inRam.empty())
                return;
            oldest = m_inRam.front().lock();
            m_inRam.pop_front();
        }
        if (oldest)
            writeToDisk(oldest);
    }
}

void FrameStore::writeToDisk(const std::shared_ptr<FrameStoreBatch>& batch) {
    QString path;
    {
        const std::scoped_lock lock(m_mutex);
        path = m_folder->path + QStringLiteral("/frames-%1.pack").arg(++m_lastBatch);
    }
    const std::scoped_lock lock(batch->mutex);
    if (!batch->file.isEmpty() || batch->stays || !isOpen())
        return;  // without a folder, packed tiles stay in RAM
    QFile file(path);
    const auto size = qint64(batch->bytes.size());
    bool ok = file.open(QIODevice::WriteOnly) && file.write(reinterpret_cast<const char*>(batch->bytes.data()), size) == size &&
              file.flush();
    file.close();
    if (!ok || file.error() != QFileDevice::NoError) {
        QFile::remove(path);
        batch->stays = true;
        qWarning().noquote() << "A frame's tiles could not be written to disk, so they stay in memory:" << path;
        bool tell = false;
        {
            const std::scoped_lock storeLock(m_mutex);
            tell = !std::exchange(m_toldDiskFull, true);
        }
        if (tell)
            tellOnMainThread([this] { emit diskFull(); });
        return;
    }
    batch->file = path;
    batch->counts->ram -= batch->size;
    batch->counts->disk += batch->size;
    std::vector<std::uint8_t>().swap(batch->bytes);
}

QImage FramePreview::image() const {
    const std::vector<std::uint8_t> data = bytesOf(*bytes);
    if (data.empty())
        return {};
    if (jpeg)
        return QImage::fromData(data.data(), int(data.size()), "JPEG").convertToFormat(QImage::Format_RGBA8888_Premultiplied);
    QImage out(size, QImage::Format_RGBA8888_Premultiplied);
    if (out.isNull())
        return {};
    const std::optional<QByteArray> pixels = io::unpackQCompressed(data.data(), data.size(), std::size_t(out.sizeInBytes()));
    if (!pixels || pixels->size() != out.sizeInBytes())
        return {};
    std::memcpy(out.bits(), pixels->constData(), std::size_t(pixels->size()));
    return out;
}

// JPEG for an opaque frame (a drawn frame on a filled layer, a picture from a video), else the pixels deflated, which keep the
// transparency that compositing tracks over one another needs. The research picked whichever was smaller; for an opaque frame
// that was always the JPEG (45 to 70 KB against 0.9 to 1.5 MB for video), and deflating its 2 MB of pixels only to throw them away
// took 22 ms a 1080p frame, half of what a preview cost.
std::shared_ptr<const FramePreview> FrameStore::makePreview(const FrameNodes& nodes) {
    const QSize canvas = canvasOf(nodes);
    if (canvas.isEmpty())
        return nullptr;
    std::vector<const LayerNode*> top;
    for (const LayerNode& n : nodes)
        top.push_back(&n);
    const int longSide = std::max(1, std::min(kPreviewLongSide, std::max(canvas.width(), canvas.height()) / kPreviewDivisor));
    const double scale = double(longSide) / std::max(canvas.width(), canvas.height());
    const QSize size(std::max(1, int(std::lround(canvas.width() * scale))), std::max(1, int(std::lround(canvas.height() * scale))));
    const QImage picture = downscaled(Compositor::flatten(top, canvas), size);
    QByteArray encoded;
    bool jpeg = false;
    if (opaque(picture)) {
        io::JpegSettings settings;
        settings.quality = kPreviewJpegQuality;
        if (const auto made = io::encodeJpeg(picture, settings)) {
            encoded = made.value();
            jpeg = true;
        }
    }
    if (!jpeg)
        encoded = qCompress(picture.constBits(), picture.sizeInBytes(), kPreviewDeflateLevel);
    auto bytes = std::make_shared<FrameStoreBatch>();
    bytes->folder = m_folder;
    bytes->counts = m_previewCounts;
    bytes->bytes.assign(encoded.begin(), encoded.end());
    bytes->size = encoded.size();
    m_previewCounts->ram += bytes->size;
    keepPreviewsWithinRam(bytes);
    auto preview = std::make_shared<FramePreview>();
    preview->size = picture.size();
    preview->jpeg = jpeg;
    preview->bytes = std::move(bytes);
    return preview;
}

void FrameStore::keepPreviewsWithinRam(const std::shared_ptr<FrameStoreBatch>& bytes) {
    {
        const std::scoped_lock lock(m_mutex);
        m_previewsInRam.push_back(bytes);
    }
    while (m_previewCounts->ram > kPreviewBudget) {
        std::shared_ptr<FrameStoreBatch> oldest;
        {
            const std::scoped_lock lock(m_mutex);
            if (m_previewsInRam.empty())
                return;
            oldest = m_previewsInRam.front().lock();
            m_previewsInRam.pop_front();
        }
        if (oldest)
            writeToDisk(oldest);
    }
}

FrameNodes FrameStore::unpack(const PackedFrame& packed, FrameStore* store, bool& failed) {
    FrameNodes nodes = packed.outline;
    std::vector<LayerNode*> layers;
    walk(nodes, layers);
    // The tiles some frame has in memory already are shared; the others are unpacked, each once.
    std::unordered_map<StoredTile*, TilePtr> tiles;
    std::vector<StoredTile*> missing;
    std::unordered_map<StoredTile*, std::shared_ptr<StoredTile>> owners;
    for (const PackedFrame::Pixels& p : packed.pixels)
        for (const PackedFrame::Place& place : p.places) {
            StoredTile* t = place.tile.get();
            if (tiles.contains(t))
                continue;
            owners[t] = place.tile;
            TilePtr live;
            {
                const std::scoped_lock lock(t->mutex);
                live = t->live.lock();
            }
            if (!live)
                missing.push_back(t);
            tiles[t] = std::move(live);
        }
    const std::vector<std::vector<std::uint8_t>> bytes = packedBytesOf(missing);
    std::vector<std::shared_ptr<Tile>> unpacked(missing.size());
    const int n = static_cast<int>(missing.size());
    const int chunks = std::min(kUnpackThreads, n);
    parallelFor(
        chunks,
        [&](int chunk) {
            for (int i = chunk; i < n; i += chunks) {
                // An allocation of its own, not make_shared's: StoredTile::live keeps no pixels of it.
                std::shared_ptr<Tile> tile(new Tile(Tile::Unset{}));
                if (unpackTile(bytes[std::size_t(i)], missing[std::size_t(i)]->eightBit, *tile))
                    unpacked[std::size_t(i)] = std::move(tile);
            }
        },
        kLeastChunksInParallel);
    for (std::size_t i = 0; i < missing.size(); ++i) {
        StoredTile* t = missing[i];
        if (!unpacked[i]) {
            failed = true;  // left transparent; said once for the frame (FrameLayers::read)
            continue;
        }
        TilePtr tile;
        {
            const std::scoped_lock lock(t->mutex);
            tile = t->live.lock();  // read back meanwhile by another frame: shared
            if (!tile) {
                tile = std::move(unpacked[i]);
                t->live = tile;
            }
        }
        tiles[t] = tile;
        if (store)
            store->registerTile(tile, owners.at(t));  // found by its address when a frame copied from this one is packed
    }
    for (const PackedFrame::Pixels& p : packed.pixels)
        for (const PackedFrame::Place& place : p.places)
            if (const TilePtr& tile = tiles.at(place.tile.get()))
                layers[p.node]->pixels.setTile(place.at.x, place.at.y, tile);
    return nodes;
}

void FrameStore::tellReadFailed() {
    {
        const std::scoped_lock lock(m_mutex);
        if (std::exchange(m_toldReadFailed, true))
            return;
    }
    tellOnMainThread([this] { emit readFailed(); });
}

void FrameStore::tellFileUnreadable(const QString& path) {
    {
        const std::scoped_lock lock(m_mutex);
        if (!m_toldUnreadable.insert(path).second)
            return;
    }
    tellOnMainThread([this, path] { emit savedFileUnreadable(path); });
}

void FrameStore::tellOnMainThread(const std::function<void()>& tell) {
    if (QCoreApplication::instance())
        QMetaObject::invokeMethod(this, tell, Qt::QueuedConnection);
    else
        tell();  // no event loop to reach (tests)
}

void FrameStore::waitForStrokes() {
    strokes_painting::waitWhileAny([this] {
        const std::lock_guard<std::mutex> lock(m_jobsMutex);
        return m_stopping;
    });
}

void FrameStore::waitForWork() {
    const Waiting waiting(*this);
    std::unique_lock<std::mutex> lock(m_jobsMutex);
    m_idle.wait(lock, [this] { return m_jobs.empty() && !m_busy; });
}

void FrameStore::waitForJobsAtMost(std::size_t jobs) {
    // A stroke begins on the thread that ends it, so one that isn't painting here as this starts can't begin while it waits.
    if (strokes_painting::anyHere())
        return;
    const Waiting waiting(*this);
    std::unique_lock<std::mutex> lock(m_jobsMutex);
    m_idle.wait(lock, [this, jobs] { return m_jobs.size() <= jobs || m_stopping; });
}

// Counted outside the jobs' lock, then the writer woken: it asks whether anyone waits while holding the idle canvas's lock.
FrameStore::Waiting::Waiting(FrameStore& store) : m_store(store) {
    {
        const std::lock_guard<std::mutex> lock(m_store.m_jobsMutex);
        ++m_store.m_waiting;
    }
    canvas_idle::wakeWaiting();
}

FrameStore::Waiting::~Waiting() {
    const std::lock_guard<std::mutex> lock(m_store.m_jobsMutex);
    --m_store.m_waiting;
}

// The jobs come from edits (a frame sealed, its preview made from it) and wait for the canvas to be idle, as the previews do: a drag
// of a layer's opacity sealed a frame at every step, and packing and previewing each took 1.5 cores of the 1.8 the drag cost
// (opacity_drag_bench). Whoever waits for the jobs (loading, Add Video, the read-ahead, saving) has them run at once: it may be the
// main thread, which alone can end what makes the canvas busy. So do the jobs once the frames waiting for them take more than
// kWaitingShare of the budget: a canvas busy for long can't keep its frames whole past it.
void FrameStore::waitForIdleCanvas() {
    canvas_idle::waitUntilIdle([this] {
        if (m_pastWaitingLimit.load())
            return true;
        const std::lock_guard<std::mutex> lock(m_jobsMutex);
        return m_stopping || m_waiting > 0;
    });
}

void FrameStore::send(std::function<void()> job) {
    {
        const std::lock_guard<std::mutex> lock(m_jobsMutex);
        if (m_stopping)
            return;
        m_jobs.push_back(std::move(job));
    }
    m_wake.notify_one();
}

// Gives way to the painting threads, so a stroke never waits on the store: no job starts while a stroke paints, and packing
// pauses between tiles when one begins. With jobs run anyway, on a thread of lowered priority, the stroke speed bench painted
// 3 to 15 % slower at the median and up to half as slow again at the 99th percentile while 1080p frames packed
// (--while-packing, 2026-12-13); frames are made by edits, never during a stroke, so they wait for its end at no cost.
void FrameStore::writerLoop() {
    lowerThisThreadsPriority();
    const std::shared_ptr<std::atomic<bool>> alive = m_alive;  // outlives the store, should it end in a job (~FrameStore)
    std::unique_lock<std::mutex> lock(m_jobsMutex);
    for (;;) {
        m_wake.wait(lock, [this] { return m_stopping || !m_jobs.empty(); });
        if (m_stopping)
            return;
        lock.unlock();
        waitForStrokes();
        waitForIdleCanvas();
        lock.lock();
        if (m_stopping)
            return;
        std::function<void()> job = std::move(m_jobs.front());
        m_jobs.pop_front();
        m_busy = true;
        lock.unlock();
        job();
        job = nullptr;  // what it held let go of before the writer counts as idle
        if (!alive->load())
            return;  // the store ended in that job, on this thread: nothing of it is left to touch (`lock` holds nothing)
        lock.lock();
        m_busy = false;
        m_idle.notify_all();  // waitForJobsAtMost waits for fewer jobs, waitForWork for none
    }
}

}
