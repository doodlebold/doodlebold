#pragma once

#include "core/util/CpuCores.h"
#include "core/util/StrokesPainting.h"

#include <algorithm>
#include <atomic>
#include <thread>
#include <vector>

namespace doodlebold {

// Hands out one index at a time, so uneven items balance themselves; small jobs run inline.
template <typename F> void parallelFor(int n, F&& f, int minParallel = 8) {
    const int threads = std::min<int>(n, cpu_cores::used());
    if (n < minParallel || threads <= 1) {
        for (int i = 0; i < n; ++i)
            f(i);
        return;
    }
    std::atomic<int> next{0};
    auto worker = [&] {
        for (int i = next++; i < n; i = next++)
            f(i);
    };
    std::vector<std::thread> pool;
    pool.reserve(static_cast<std::size_t>(threads - 1));
    for (int t = 1; t < threads; ++t)
        pool.emplace_back(worker);
    worker();
    for (std::thread& t : pool)
        t.join();
}

// parallelFor for work in the background that a stroke must never wait for, such as a recovery copy: on every core while no stroke
// paints, and on the calling thread alone while one does, the others waiting for the stroke's end or for the items to run out.
// Saving a 15000 px canvas (one painted layer, 0.85 s on 16 threads) while a bristle Brush crossed it left the ink 660 ms
// behind, against 8 ms with no save; giving way, 12 ms, and the save took 2.6 s. Saving on 4 threads left it 340 ms behind, on 2
// 140 ms, on 1 11 ms; the save's priority hardly mattered (SCHED_IDLE: 560 ms), nor did holding its tiles unwritten (7 ms).
template <typename F> void parallelForGivingWay(int n, F&& f, int minParallel = 8) {
    const int threads = std::min<int>(n, cpu_cores::used());
    if (n < minParallel || threads <= 1) {
        for (int i = 0; i < n; ++i)
            f(i);
        return;
    }
    std::atomic<int> next{0};
    const auto runOut = [&] { return next.load() >= n; };
    auto helper = [&] {
        for (;;) {
            strokes_painting::waitWhileAny(runOut);
            const int i = next++;
            if (i >= n)
                return;
            f(i);
        }
    };
    std::vector<std::thread> pool;
    pool.reserve(static_cast<std::size_t>(threads - 1));
    for (int t = 1; t < threads; ++t)
        pool.emplace_back(helper);
    for (int i = next++; i < n; i = next++)
        f(i);
    strokes_painting::wakeWaiting();  // the items have run out: helpers waiting for a stroke's end can stop
    for (std::thread& t : pool)
        t.join();
}

}
