#pragma once

#include "core/raster/TiledImage.h"

#include <QObject>
#include <QString>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>
#include <vector>

class QLockFile;

namespace doodlebold {

// The undo steps of every open canvas whose pixels are kept on disk (Options › Performance › Undo), in one run's folder under
// `root` (run_folder): root/run-…/step-<n>.undo, the step's tiles packed (undo_codec). Steps are written on a thread of the
// store's own, one at a time in the order they were sent, so painting never waits on the disk; a step keeps its tiles in RAM
// until its write is done. Deleting a step's file goes through the same thread, after its write. Reading back (undo, redo) is on
// the caller's thread.
//
// Every call is from the main thread. The writer's results reach it through catchUp(), which pushUndo, undo and redo call first
// and which the event loop runs as soon as a write ends, where there is one.
//
// The store's folder goes with it (the program ending, the last canvas closing); a run that crashed leaves it, and the next
// start deletes it (removeLeftovers). The files are never offered back: they are no recovery copy.
class UndoDisk : public QObject {
    Q_OBJECT
public:
    using StepId = std::uint64_t;

    // An undo step on disk, told on the main thread, inside catchUp(), what became of it.
    class Step {
    public:
        // Its tiles are in its file (written) and it can let go of their RAM; or the write failed and its pixels must go.
        virtual void writeDone(bool written) = 0;
        // Its pixels must go, file and all: past the files' limit, or the queue's.
        virtual void mustLetGo() = 0;

    protected:
        ~Step() = default;
    };

    explicit UndoDisk(const QString& root);
    // Waits for the write running, if any, drops the others and deletes the run's folder.
    ~UndoDisk() override;
    UndoDisk(const UndoDisk&) = delete;
    UndoDisk& operator=(const UndoDisk&) = delete;

    // False if the run's folder couldn't be made or locked: then canvases keep their undo steps as RAM only does.
    bool isOpen() const;
    QString runFolder() const { return m_run; }

    // The most the files may take, and the most RAM the steps waiting to be written may keep (at first, no limit). Past the
    // first, the oldest steps on disk go; past the second, the oldest waiting. A lowered limit is kept to at the next catchUp().
    void setLimits(std::int64_t diskBytes, std::int64_t waitingBytes);
    std::int64_t bytesOnDisk() const { return m_diskBytes; }
    std::int64_t bytesWaiting() const { return m_waitingBytes; }

    // Sends a step's tiles to be written. `heldBytes` is the RAM they keep until they are.
    StepId write(Step* step, TileMap before, TileMap after, std::int64_t heldBytes);
    // One of a written step's tile maps, read back: its before or its after. Nothing if it can't be read.
    std::optional<TileMap> read(StepId id, bool before) const;
    // The step is gone: its write is called off if it hasn't begun, its file deleted, its share of the limits given back.
    void forget(StepId id);
    // Tells the steps written since the last call, and lets go of what is past the limits.
    void catchUp();
    // Until every write and deletion asked for so far is done, then catchUp() and the deletions that asks for. For tests and
    // benches.
    void waitForWrites();

    // Deletes the folders under `root` of runs that ended without closing.
    static void removeLeftovers(const QString& root);

private:
    struct Entry {
        Step* step;
        std::shared_ptr<std::atomic<bool>> calledOff;
        std::int64_t heldBytes;
        std::int64_t fileBytes = 0;
        bool written = false;
    };
    struct Done {
        StepId id;
        std::int64_t fileBytes;  // below 0: the write failed
    };

    QString fileOf(StepId id) const;
    // Gives the writer a job, to run after those sent before it.
    void send(std::function<void()> job);
    void waitForWriter();
    void writerLoop();
    void finished(Done done);
    // Lets go of the oldest step in `order` (its own, or forget() if it doesn't).
    void letGoOldest(const std::deque<StepId>& order);
    static bool erase(std::deque<StepId>& order, StepId id);

    QString m_run;
    std::unique_ptr<QLockFile> m_lock;
    std::unordered_map<StepId, Entry> m_steps;
    std::deque<StepId> m_waiting;  // sent, not yet caught up with, oldest first
    std::deque<StepId> m_written;  // on disk, in the order they were written
    std::int64_t m_waitingBytes = 0;
    std::int64_t m_diskBytes = 0;
    std::int64_t m_diskLimit = 0;
    std::int64_t m_waitingLimit = 0;
    StepId m_lastId = 0;
    std::mutex m_doneMutex;
    std::vector<Done> m_done;  // the writer's results not yet caught up with, under m_doneMutex
    // The writer: one thread of std::thread's, which ThreadSanitizer can follow (tools/sanitizer-suppressions/tsan.supp), running
    // its jobs in the order sent. The rest is under m_jobsMutex.
    std::mutex m_jobsMutex;
    std::condition_variable m_wake;
    std::condition_variable m_idle;
    std::deque<std::function<void()>> m_jobs;
    bool m_busy = false;
    bool m_stopping = false;
    std::thread m_writer;  // last: started once the rest is made
};

}
