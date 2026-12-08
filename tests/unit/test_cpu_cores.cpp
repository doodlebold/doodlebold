#include "core/util/CpuCores.h"
#include "core/util/ParallelFor.h"
#include "core/util/WorkerPool.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#ifdef __linux__
#include <sched.h>
#endif
#include <set>
#include <thread>
#include <vector>

using namespace doodlebold;

namespace {

struct LimitGuard {
    ~LimitGuard() { cpu_cores::setLimit(0); }
};

std::size_t threadsUsed() {
    std::mutex mutex;
    std::set<std::thread::id> ids;
    parallelFor(
        2000,
        [&](int) {
            std::this_thread::yield();
            std::scoped_lock lock(mutex);
            ids.insert(std::this_thread::get_id());
        },
        1);
    return ids.size();
}

}

TEST(CpuCores, NoLimitMeansEveryCore) {
    LimitGuard guard;
    cpu_cores::setLimit(0);
    EXPECT_EQ(cpu_cores::used(), cpu_cores::available());
    EXPECT_GE(cpu_cores::available(), 1);
}

TEST(CpuCores, AvailableNeverExceedsTheMachinesCores) {
    EXPECT_LE(cpu_cores::available(), static_cast<int>(std::max(1u, std::thread::hardware_concurrency())));
}

#ifdef __linux__
// taskset, a container or a sandbox narrows the affinity: the app should start only as many threads as it may run on.
TEST(CpuCores, AvailableFollowsTheAffinityMask) {
    cpu_set_t set;
    CPU_ZERO(&set);
    ASSERT_EQ(sched_getaffinity(0, sizeof(set), &set), 0);
    EXPECT_LE(cpu_cores::available(), CPU_COUNT(&set));
}
#endif

TEST(CpuCores, ACgroupQuotaCountsAsCoresRoundedUp) {
    EXPECT_EQ(cpu_cores::coresFromCpuMax("max 100000"), 0);
    EXPECT_EQ(cpu_cores::coresFromCpuMax("200000 100000"), 2);
    EXPECT_EQ(cpu_cores::coresFromCpuMax("150000 100000"), 2);
    EXPECT_EQ(cpu_cores::coresFromCpuMax("50000 100000"), 1);
    EXPECT_EQ(cpu_cores::coresFromCpuMax(""), 0);
    EXPECT_EQ(cpu_cores::quotaAsCores(-1, 100000), 0);  // cgroup v1's "no quota"
    EXPECT_EQ(cpu_cores::quotaAsCores(400000, 100000), 4);
}

TEST(CpuCores, LimitIsClampedIntoTheAvailableCores) {
    LimitGuard guard;
    cpu_cores::setLimit(1);
    EXPECT_EQ(cpu_cores::used(), 1);
    cpu_cores::setLimit(1000000);
    EXPECT_EQ(cpu_cores::used(), cpu_cores::available());
    cpu_cores::setLimit(-3);
    EXPECT_EQ(cpu_cores::used(), cpu_cores::available());
}

TEST(CpuCores, ParallelForRunsOnASingleThreadWhenLimitedToOne) {
    LimitGuard guard;
    cpu_cores::setLimit(1);
    EXPECT_EQ(threadsUsed(), 1u);
}

TEST(CpuCores, ParallelForNeverUsesMoreThreadsThanTheLimit) {
    LimitGuard guard;
    cpu_cores::setLimit(2);
    EXPECT_LE(threadsUsed(), 2u);
}

TEST(CpuCores, WorkerPoolSizeFollowsTheLimit) {
    LimitGuard guard;
    cpu_cores::setLimit(1);
    EXPECT_EQ(WorkerPool().size(), 1);
    cpu_cores::setLimit(0);
    EXPECT_EQ(WorkerPool().size(), cpu_cores::available());
}

TEST(CpuCores, AStrokeLeavesTheInterfaceACoreFromThreeCoresUp) {
    EXPECT_EQ(cpu_cores::forStrokes(16, 16), 15);
    EXPECT_EQ(cpu_cores::forStrokes(4, 4), 3);
    EXPECT_EQ(cpu_cores::forStrokes(3, 3), 2);
    EXPECT_EQ(cpu_cores::forStrokes(2, 2), 2) << "two cores both paint, as before";
    EXPECT_EQ(cpu_cores::forStrokes(1, 1), 1);
}

TEST(CpuCores, AStrokeKeepsToALowerLimit) {
    EXPECT_EQ(cpu_cores::forStrokes(16, 4), 4) << "a limit under the machine's cores already leaves the interface some";
    EXPECT_EQ(cpu_cores::forStrokes(16, 1), 1);
    EXPECT_EQ(cpu_cores::forStrokes(2, 1), 1);
}

TEST(WorkerPool, TheStrokesPoolLeavesTheInterfaceACore) {
    LimitGuard guard;
    cpu_cores::setLimit(0);  // before the pool is made: it's made once, with the limit of the moment
    EXPECT_EQ(WorkerPool::forStrokes().size(), std::max(1, cpu_cores::forStrokes(cpu_cores::available(), cpu_cores::available())));
}

TEST(WorkerPool, NestedAndConcurrentRunsComplete) {
    WorkerPool pool(4);
    std::atomic<int> total{0};
    pool.run(8, [&](int) { pool.run(5, [&](int) { ++total; }); });
    EXPECT_EQ(total.load(), 40);
    total = 0;
    std::thread other([&] { pool.run(100, [&](int) { ++total; }); });
    pool.run(100, [&](int) { ++total; });
    other.join();
    EXPECT_EQ(total.load(), 200);
}

namespace {

// A pool's threads for the tests below, set rather than taken from the machine, so every run goes to the pool's workers even on a
// one-core machine (a pool of one thread runs every job inline, which would test nothing). 8 is more than the jobs of most runs here,
// so runs wake only some of the workers.
constexpr int kTestPoolThreads = 8;

// Each run's jobs counted, one counter a job, and the job that counts them kept alive past the run: a worker that ran a job of an
// ended run would raise a count after the run returned, and would still find its job's code to run rather than crash.
struct CountedRun {
    explicit CountedRun(int jobs) : counts(static_cast<std::size_t>(jobs)), job([this](int i) { ++counts[static_cast<std::size_t>(i)]; }) {}
    CountedRun(const CountedRun&) = delete;  // job holds this run's address
    CountedRun& operator=(const CountedRun&) = delete;
    bool eachJobRanOnce() const {
        return std::ranges::all_of(counts, [](const std::atomic<int>& count) { return count == 1; });
    }
    std::vector<std::atomic<int>> counts;
    std::function<void(int)> job;
};

// The fewest jobs a run hands to the pool's workers: a run of one job runs on its caller.
constexpr int kLeastPoolJobs = 2;

// How many small runs the back-to-back tests make: enough that workers often wake for a run after the next has begun (on a pool of 8,
// about 3,500 times in 5,000 runs, counted through setAfterWakingForTests while writing the test), and still well under a second.
constexpr int kBackToBackRuns = 5000;
// A run's jobs in those tests go from kLeastPoolJobs to this many, so some runs wake every worker and some only a few.
constexpr int kMostJobsARun = 12;

int jobsOfRun(int run) {
    return kLeastPoolJobs + run % (kMostJobsARun - kLeastPoolJobs + 1);
}

// How long a test waits for a worker that should come before calling it lost. Far longer than a worker ever takes when it is right
// (microseconds), so a busy machine or a sanitizer's slowness can't make it fail; a wrong pool ends the wait in failure, not a hang.
constexpr auto kWorkerWait = std::chrono::seconds(10);
// How often a job polls for what it waits on.
constexpr auto kPollEvery = std::chrono::milliseconds(1);

// Holds the first worker that wakes, at the pool's setAfterWakingForTests, until released.
class HeldWorker {
public:
    std::function<void(unsigned)> hook() {
        return [this](unsigned run) {
            std::unique_lock lock(m_mutex);
            if (m_heldRun != 0)
                return;  // only the first wake is held
            m_heldRun = run;
            m_changed.notify_all();
            m_changed.wait(lock, [this] { return m_released; });
        };
    }
    // The run the worker was held in, once it is held; 0 if it isn't after kWorkerWait.
    unsigned waitUntilHeld() {
        std::unique_lock lock(m_mutex);
        m_changed.wait_for(lock, kWorkerWait, [this] { return m_heldRun != 0; });
        return m_heldRun;
    }
    void release() {
        std::scoped_lock lock(m_mutex);
        m_released = true;
        m_changed.notify_all();
    }

private:
    std::mutex m_mutex;
    std::condition_variable m_changed;
    unsigned m_heldRun = 0;
    bool m_released = false;
};

// Releases the held worker when a test ends, before its pool joins its threads, however the test ends.
struct ReleaseOnExit {
    HeldWorker& held;
    ~ReleaseOnExit() { held.release(); }
};

}

TEST(WorkerPool, ThousandsOfSmallRunsRunEachJobOnce) {
    WorkerPool pool(kTestPoolThreads);
    std::deque<CountedRun> runs;  // a deque: its runs stay where they are as more are added
    int wrongWhenReturned = 0;
    for (int run = 0; run < kBackToBackRuns; ++run) {
        CountedRun& counted = runs.emplace_back(jobsOfRun(run));
        pool.run(static_cast<int>(counted.counts.size()), counted.job);
        wrongWhenReturned += counted.eachJobRanOnce() ? 0 : 1;
    }
    EXPECT_EQ(wrongWhenReturned, 0) << "runs that returned before every job had run once";
    int wrongAtTheEnd = 0;
    for (const CountedRun& counted : runs)
        wrongAtTheEnd += counted.eachJobRanOnce() ? 0 : 1;
    EXPECT_EQ(wrongAtTheEnd, 0) << "runs whose jobs ran again after they returned";
}

// A worker that wakes for a run and is held up (the processor given to another program) until that run has ended and the next has
// begun must take none of the ended run's jobs, and may help with the new run's.
TEST(WorkerPool, AWorkerHeldPastARunsEndTakesNoJobOfTheNext) {
    HeldWorker held;
    WorkerPool pool(kLeastPoolJobs);  // the caller and one worker, so the worker held is the only one
    const ReleaseOnExit releaseOnExit{held};
    pool.setAfterWakingForTests(held.hook());

    CountedRun first(kLeastPoolJobs);
    pool.run(kLeastPoolJobs, first.job);  // the caller runs both jobs: the worker is held before it can claim one
    EXPECT_TRUE(first.eachJobRanOnce());
    const unsigned heldIn = held.waitUntilHeld();
    ASSERT_NE(heldIn, 0u) << "the worker never woke for the first run";

    // The next run's first job, which the caller claims, lets the held worker go and waits for the second job to be taken: by the
    // worker, once it has seen that the run it woke for is over.
    CountedRun second(kLeastPoolJobs);
    std::atomic<std::thread::id> secondJobRanOn;
    const std::thread::id caller = std::this_thread::get_id();
    const std::function<void(int)> job = [&](int i) {
        if (i == 0) {
            held.release();
            const auto until = std::chrono::steady_clock::now() + kWorkerWait;
            while (second.counts[1] == 0 && first.counts[1] == 1 && std::chrono::steady_clock::now() < until)
                std::this_thread::sleep_for(kPollEvery);
        } else {
            secondJobRanOn = std::this_thread::get_id();
        }
        second.job(i);
    };
    pool.run(kLeastPoolJobs, job);
    EXPECT_TRUE(first.eachJobRanOnce()) << "the held worker ran a job of the run that had ended";
    EXPECT_TRUE(second.eachJobRanOnce());
    EXPECT_NE(secondJobRanOn.load(), caller) << "the held worker didn't take the new run's job, so the test didn't test it";
}

TEST(WorkerPool, NestedAndConcurrentRunsRunEachJobOnce) {
    WorkerPool pool(kTestPoolThreads);
    std::deque<CountedRun> outer, inner, other;
    std::mutex innerMutex;  // inner runs are made from inside the outer runs' jobs, on several threads
    std::thread otherCaller([&] {
        for (int run = 0; run < kBackToBackRuns; ++run) {
            CountedRun& counted = other.emplace_back(jobsOfRun(run));
            pool.run(static_cast<int>(counted.counts.size()), counted.job);
        }
    });
    for (int run = 0; run < kBackToBackRuns / kMostJobsARun; ++run) {
        CountedRun& counted = outer.emplace_back(jobsOfRun(run));
        const std::function<void(int)> job = [&](int i) {
            CountedRun* nested = nullptr;
            {
                std::scoped_lock lock(innerMutex);
                nested = &inner.emplace_back(jobsOfRun(run + i));
            }
            pool.run(static_cast<int>(nested->counts.size()), nested->job);
            counted.job(i);
        };
        pool.run(static_cast<int>(counted.counts.size()), job);
    }
    otherCaller.join();
    for (const std::deque<CountedRun>* runs : {&outer, &inner, &other}) {
        int wrong = 0;
        for (const CountedRun& counted : *runs)
            wrong += counted.eachJobRanOnce() ? 0 : 1;
        EXPECT_EQ(wrong, 0);
    }
}

// How long a pool is left after a run, for the workers it woke to go back to waiting: they take microseconds, so this is room for a
// busy machine. A worker that is still on its way back when the next run begins sees that run without being woken for it.
constexpr auto kSettle = std::chrono::milliseconds(200);

TEST(WorkerPool, ARunWakesNoMoreWorkersThanItHasJobs) {
    WorkerPool pool(kTestPoolThreads);
    std::mutex mutex;
    std::vector<unsigned> wokeFor;
    pool.setAfterWakingForTests([&](unsigned run) {
        std::scoped_lock lock(mutex);
        wokeFor.push_back(run);
    });
    // A first run of a job for every thread, and a pause, so every worker has started and is waiting again.
    CountedRun everyThread(kTestPoolThreads);
    pool.run(kTestPoolThreads, everyThread.job);
    std::this_thread::sleep_for(kSettle);
    const std::size_t before = [&] {
        std::scoped_lock lock(mutex);
        return wokeFor.size();
    }();

    CountedRun two(kLeastPoolJobs);
    pool.run(kLeastPoolJobs, two.job);
    std::this_thread::sleep_for(kSettle);  // for any worker woken but late to check in
    std::scoped_lock lock(mutex);
    EXPECT_LE(wokeFor.size() - before, 1u) << "a run of two jobs on its caller and one worker woke more workers";
    EXPECT_TRUE(two.eachJobRanOnce());
}
