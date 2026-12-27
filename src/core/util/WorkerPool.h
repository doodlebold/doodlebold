#pragma once

#include "core/util/CpuCores.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace doodlebold {

// Fixed worker threads for jobs too frequent for parallelFor's per-call threads (a frame of a stroke). Not reentrant: one run() at a
// time.
class WorkerPool {
public:
    enum class Priority {
        Normal,
        PaintsStrokes  // lowerThisThreadsPriority
    };

    explicit WorkerPool(int threads = cpu_cores::used(), Priority priority = Priority::Normal);
    ~WorkerPool();
    WorkerPool(const WorkerPool&) = delete;
    WorkerPool& operator=(const WorkerPool&) = delete;

    int size() const { return int(m_threads.size()) + 1; }
    // Callable from inside a job or from other threads: only one job uses the pool, the others run on their caller.
    void run(int n, const std::function<void(int)>& job);

    static WorkerPool& shared();
    // For painting a stroke, which can run at the same time as a frame is being composited on shared(). It paints on every core but the
    // interface's (cpu_cores::forStrokes; on two cores or fewer, on all of them), its workers giving way to the interface
    // except on Windows (lowerThisThreadsPriority).
    static WorkerPool& forStrokes();

    // Tests only: called on a worker each time it wakes for a run, with the run's number, before it claims any of the run's jobs, so
    // a test can hold a worker there past the run's end. Set it before the pool's first run, and only once.
    void setAfterWakingForTests(std::function<void(unsigned run)> afterWaking);
    // Tests only: how many runs woke the workers so far, to check that work was shared out, or wasn't.
    unsigned runsForTests();

private:
    void work();
    void claimJobs(unsigned run, const std::function<void(int)>* job, int count);

    std::vector<std::thread> m_threads;
    std::mutex m_mutex;
    std::condition_variable m_wake, m_done;
    const std::function<void(int)>* m_job = nullptr;
    int m_count = 0;
    unsigned m_generation = 0;  // the run's number: a worker wakes when it isn't the last one it saw
    std::atomic<std::uint64_t> m_claim{0};  // the run's number and its next job to claim, together (claimWord)
    std::atomic<int> m_left{0};  // the run's jobs not yet finished: the run ends at 0, whichever threads ran them
    std::function<void(unsigned)> m_afterWaking;  // setAfterWakingForTests
    std::atomic<bool> m_running{false};  // a job is being run: further calls run inline instead of replacing it
    bool m_stop = false;
};

}
