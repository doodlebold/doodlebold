#include "core/util/StrokesPainting.h"

#include <atomic>
#include <condition_variable>
#include <mutex>

namespace doodlebold::strokes_painting {

namespace {

struct Gate {
    std::atomic<int> painting{0};
    std::mutex mutex;
    std::condition_variable changed;
};

Gate& gate() {
    static Gate shared;
    return shared;
}

}

void began() {
    Gate& g = gate();
    const std::scoped_lock lock(g.mutex);
    ++g.painting;
}

void ended() {
    Gate& g = gate();
    {
        const std::scoped_lock lock(g.mutex);
        --g.painting;
    }
    g.changed.notify_all();
}

bool any() {
    return gate().painting.load() > 0;
}

void waitWhileAny(const std::function<bool()>& stop) {
    Gate& g = gate();
    if (g.painting.load() == 0)
        return;
    std::unique_lock lock(g.mutex);
    g.changed.wait(lock, [&] { return g.painting.load() == 0 || stop(); });
}

void wakeWaiting() {
    Gate& g = gate();
    {
        const std::scoped_lock lock(g.mutex);  // so a waiter between asking `stop` and waiting can't miss it
    }
    g.changed.notify_all();
}

}
