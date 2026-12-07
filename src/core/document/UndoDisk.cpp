#include "core/document/UndoDisk.h"

#include "core/document/UndoTileCodec.h"
#include "core/io/RunFolder.h"
#include "core/paint/StrokeMemory.h"
#include "core/util/ThreadPriority.h"

#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QLockFile>

#include <algorithm>
#include <limits>

namespace doodlebold {

namespace {

// A step file's first four bytes, "DBU1", so a file of any other kind is never read as one.
constexpr quint32 kFileMark = 0x31554244;
// Which of the step's tile maps a place is in: the tiles undo puts back, or those redo does.
constexpr std::uint8_t kBeforeMap = 0;
constexpr std::uint8_t kAfterMap = 1;
constexpr std::int32_t kNullTile = -1;  // a place whose tile is none (the layer had nothing there)
constexpr std::int64_t kNoLimit = std::numeric_limits<std::int64_t>::max();

// Where one of a step's tiles goes: its tile map, its place in the layer, and which of the file's tiles it is.
struct Place {
    std::int32_t x;
    std::int32_t y;
    std::uint8_t map;
    std::int32_t tile;
};
constexpr qint64 kPlaceBytes = sizeof(Place::x) + sizeof(Place::y) + sizeof(Place::map) + sizeof(Place::tile);

// The file is read back only by the run that wrote it, on the same machine, so numbers are as the machine holds them.
template <typename T> bool put(QFile& file, const T& value) {
    return file.write(reinterpret_cast<const char*>(&value), sizeof value) == qint64(sizeof value);
}

template <typename T> bool get(QFile& file, T& value) {
    return file.read(reinterpret_cast<char*>(&value), sizeof value) == qint64(sizeof value);
}

bool putPlace(QFile& file, const Place& p) {
    return put(file, p.x) && put(file, p.y) && put(file, p.map) && put(file, p.tile);
}

bool getPlace(QFile& file, Place& p) {
    return get(file, p.x) && get(file, p.y) && get(file, p.map) && get(file, p.tile);
}

// The places of both maps, and each different tile once: a tile in both maps, or at several places (a fill's one tile), is
// written once, and read back as one tile again.
void gather(const TileMap& map, std::uint8_t which, std::vector<Place>& places, std::vector<const Tile*>& tiles,
            std::unordered_map<const Tile*, std::int32_t>& index) {
    for (const auto& [coord, tile] : map) {
        std::int32_t i = kNullTile;
        if (tile) {
            const auto [found, added] = index.try_emplace(tile.get(), std::int32_t(tiles.size()));
            if (added)
                tiles.push_back(tile.get());
            i = found->second;
        }
        places.push_back({coord.x, coord.y, which, i});
    }
}

// The step's file: the mark, the places, then the tiles, each packed after its size. Its size, or -1 if it wasn't written whole
// (a full disk, a folder that can't be written), and then no file is left.
std::int64_t writeStep(const QString& path, const TileMap& before, const TileMap& after) {
    std::vector<Place> places;
    std::vector<const Tile*> tiles;
    std::unordered_map<const Tile*, std::int32_t> index;
    gather(before, kBeforeMap, places, tiles, index);
    gather(after, kAfterMap, places, tiles, index);
    QFile file(path);
    bool ok = file.open(QIODevice::WriteOnly) && put(file, kFileMark) && put(file, quint32(places.size()));
    for (std::size_t i = 0; ok && i < places.size(); ++i)
        ok = putPlace(file, places[i]);
    ok = ok && put(file, quint32(tiles.size()));
    undo_codec::TilePacker packer;
    for (std::size_t i = 0; ok && i < tiles.size(); ++i) {
        const std::vector<std::uint8_t>& packed = packer.pack(*tiles[i]);
        ok = !packed.empty() && put(file, quint32(packed.size())) &&
             file.write(reinterpret_cast<const char*>(packed.data()), qint64(packed.size())) == qint64(packed.size());
    }
    ok = ok && file.flush();
    const qint64 size = file.size();
    file.close();
    if (ok && file.error() == QFileDevice::NoError)
        return size;
    QFile::remove(path);
    return -1;
}

std::optional<TileMap> readStep(const QString& path, bool before) {
    QFile file(path);
    quint32 mark = 0;
    quint32 placeCount = 0;
    if (!file.open(QIODevice::ReadOnly) || !get(file, mark) || mark != kFileMark || !get(file, placeCount) ||
        qint64(placeCount) * kPlaceBytes > file.size())
        return std::nullopt;
    const std::uint8_t wanted = before ? kBeforeMap : kAfterMap;
    std::vector<Place> places(placeCount);
    for (Place& p : places)
        if (!getPlace(file, p))
            return std::nullopt;
    quint32 tileCount = 0;
    if (!get(file, tileCount) || qint64(tileCount) > file.size())
        return std::nullopt;
    std::vector<bool> needed(tileCount);
    std::int64_t lastNeeded = -1;
    for (const Place& p : places) {
        if (p.tile >= std::int32_t(tileCount) || p.tile < kNullTile)
            return std::nullopt;
        if (p.map == wanted && p.tile != kNullTile) {
            needed[std::size_t(p.tile)] = true;
            lastNeeded = std::max<std::int64_t>(lastNeeded, p.tile);
        }
    }
    // Only the wanted map's tiles are unpacked; the others are skipped over.
    std::vector<TilePtr> tiles(tileCount);
    std::vector<std::uint8_t> packed;
    for (std::int64_t i = 0; i <= lastNeeded; ++i) {
        quint32 size = 0;
        if (!get(file, size))
            return std::nullopt;
        if (!needed[std::size_t(i)]) {
            if (file.skip(size) != qint64(size))
                return std::nullopt;
            continue;
        }
        packed.resize(size);
        auto tile = std::make_shared<Tile>(Tile::Unset{});
        if (file.read(reinterpret_cast<char*>(packed.data()), qint64(size)) != qint64(size) ||
            !undo_codec::unpack(packed.data(), packed.size(), *tile))
            return std::nullopt;
        tiles[std::size_t(i)] = std::move(tile);
    }
    TileMap map;
    for (const Place& p : places)
        if (p.map == wanted)
            map[TileCoord{p.x, p.y}] = p.tile == kNullTile ? nullptr : tiles[std::size_t(p.tile)];
    return map;
}

}

UndoDisk::UndoDisk(const QString& root) : m_diskLimit(kNoLimit), m_waitingLimit(kNoLimit), m_writer(&UndoDisk::writerLoop, this) {
    run_folder::Opened run = run_folder::open(root);
    m_run = run.path;
    m_lock = std::move(run.lock);
}

UndoDisk::~UndoDisk() {
    std::deque<std::function<void()>> dropped;  // let go of after the writer has ended, outside the lock
    {
        const std::lock_guard<std::mutex> lock(m_jobsMutex);
        dropped.swap(m_jobs);
        m_stopping = true;
    }
    m_wake.notify_all();
    m_writer.join();
    if (!m_lock)
        return;
    m_lock.reset();  // first: Windows deletes no file that is open
    QDir(m_run).removeRecursively();
}

bool UndoDisk::isOpen() const {
    return m_lock && m_lock->isLocked();
}

void UndoDisk::setLimits(std::int64_t diskBytes, std::int64_t waitingBytes) {
    m_diskLimit = diskBytes;
    m_waitingLimit = waitingBytes;
}

QString UndoDisk::fileOf(StepId id) const {
    return m_run + QStringLiteral("/step-%1.undo").arg(id);
}

UndoDisk::StepId UndoDisk::write(Step* step, TileMap before, TileMap after, std::int64_t heldBytes) {
    const StepId id = ++m_lastId;
    auto calledOff = std::make_shared<std::atomic<bool>>(false);
    m_steps.emplace(id, Entry{step, calledOff, heldBytes});
    m_waiting.push_back(id);
    m_waitingBytes += heldBytes;
    // The store outlives its jobs (its destructor waits for them), so they hold `this` and never a reference that could end it on
    // the writer's thread.
    send([this, id, calledOff, path = fileOf(id), before = std::move(before), after = std::move(after)] {
        if (calledOff->load())
            return;
        const std::int64_t bytes = writeStep(path, before, after);
        {
            const std::lock_guard<std::mutex> lock(m_doneMutex);
            m_done.push_back({id, bytes});
        }
        if (QCoreApplication::instance())
            QMetaObject::invokeMethod(this, &UndoDisk::catchUp, Qt::QueuedConnection);
    });
    return id;
}

std::optional<TileMap> UndoDisk::read(StepId id, bool before) const {
    const auto it = m_steps.find(id);
    if (it == m_steps.end() || !it->second.written)
        return std::nullopt;
    return readStep(fileOf(id), before);
}

void UndoDisk::forget(StepId id) {
    const auto it = m_steps.find(id);
    if (it == m_steps.end())
        return;
    Entry& e = it->second;
    e.calledOff->store(true);
    if (e.written) {
        m_diskBytes -= e.fileBytes;
        erase(m_written, id);
    } else if (erase(m_waiting, id)) {
        m_waitingBytes -= e.heldBytes;
    }
    m_steps.erase(it);
    send([path = fileOf(id)] { QFile::remove(path); });
}

bool UndoDisk::erase(std::deque<StepId>& order, StepId id) {
    const auto found = std::find(order.begin(), order.end(), id);
    if (found == order.end())
        return false;
    order.erase(found);
    return true;
}

void UndoDisk::catchUp() {
    std::vector<Done> done;
    {
        const std::lock_guard<std::mutex> lock(m_doneMutex);
        done.swap(m_done);
    }
    bool freed = !done.empty();
    for (const Done& d : done)
        finished(d);
    while (m_diskBytes > m_diskLimit && !m_written.empty()) {
        letGoOldest(m_written);
        freed = true;
    }
    while (m_waitingBytes > m_waitingLimit && !m_waiting.empty()) {
        letGoOldest(m_waiting);
        freed = true;
    }
    // On the writer's thread rather than one of giveBackFreedSoon's own: no thread is started for each step written, and the
    // painting thread doesn't wait.
    if (freed)
        send([] { stroke_memory::giveBackFreed(); });
}

void UndoDisk::finished(Done done) {
    const auto it = m_steps.find(done.id);
    if (it == m_steps.end())
        return;  // forgotten meanwhile: its file is deleted after the write
    Entry& e = it->second;
    Step* step = e.step;
    if (erase(m_waiting, done.id))
        m_waitingBytes -= e.heldBytes;
    if (done.fileBytes < 0) {
        qWarning().noquote() << "An undo step could not be written to disk, so its pixels are let go:" << fileOf(done.id);
        step->writeDone(false);
        forget(done.id);  // if the step didn't
        return;
    }
    e.written = true;
    e.fileBytes = done.fileBytes;
    m_diskBytes += done.fileBytes;
    m_written.push_back(done.id);
    step->writeDone(true);
}

void UndoDisk::letGoOldest(const std::deque<StepId>& order) {
    const StepId id = order.front();
    m_steps.at(id).step->mustLetGo();
    if (!order.empty() && order.front() == id)
        forget(id);
}

void UndoDisk::waitForWrites() {
    waitForWriter();
    catchUp();
    waitForWriter();  // the deletions the catching up asked for
}

void UndoDisk::send(std::function<void()> job) {
    {
        const std::lock_guard<std::mutex> lock(m_jobsMutex);
        m_jobs.push_back(std::move(job));
    }
    m_wake.notify_one();
}

void UndoDisk::waitForWriter() {
    std::unique_lock<std::mutex> lock(m_jobsMutex);
    m_idle.wait(lock, [this] { return m_jobs.empty() && !m_busy; });
}

// Gives way to the painting threads, so a stroke never waits on the writer.
void UndoDisk::writerLoop() {
    lowerThisThreadsPriority();
    std::unique_lock<std::mutex> lock(m_jobsMutex);
    for (;;) {
        m_wake.wait(lock, [this] { return m_stopping || !m_jobs.empty(); });
        if (m_jobs.empty())
            return;  // stopping: what was left was dropped
        std::function<void()> job = std::move(m_jobs.front());
        m_jobs.pop_front();
        m_busy = true;
        lock.unlock();
        job();
        job = nullptr;  // its tiles let go before the writer counts as idle
        lock.lock();
        m_busy = false;
        if (m_jobs.empty())
            m_idle.notify_all();
    }
}

void UndoDisk::removeLeftovers(const QString& root) {
    for (const QFileInfo& run : run_folder::runs(root))
        if (!run_folder::inUse(run.absoluteFilePath()))
            QDir(run.absoluteFilePath()).removeRecursively();
}

}
