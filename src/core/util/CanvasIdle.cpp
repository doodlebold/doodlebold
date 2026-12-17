#include "core/util/CanvasIdle.h"

#include <QCoreApplication>
#include <QTimer>

#include <atomic>
#include <condition_variable>
#include <limits>
#include <mutex>

namespace doodlebold::canvas_idle {

namespace {

using Clock = std::chrono::steady_clock;

// Added to what is left of the quiet time, which is cut to whole milliseconds, so the timer fires once it has passed, not a fraction
// of a millisecond before.
constexpr std::chrono::milliseconds kRoundedUp{1};

struct Gate {
    std::atomic<int> holds{0};
    // When the last change came, in Clock ticks; long ago at first, so the canvas starts idle.
    std::atomic<Clock::rep> lastChange{std::numeric_limits<Clock::rep>::min() / 2};
    std::mutex mutex;
    std::condition_variable woken;
};

Gate& gate() {
    static Gate shared;
    return shared;
}

Clock::duration sinceChange() {
    return Clock::now().time_since_epoch() - Clock::duration(gate().lastChange.load());
}

// Without an application there is no event loop to say so on (core tests, benches): only idle() and waitUntilIdle() tell.
QTimer* quietTimer() {
    if (!QCoreApplication::instance())
        return nullptr;
    static QTimer* timer = [] {
        auto* t = new QTimer(&notifier());
        t->setSingleShot(true);
        QObject::connect(t, &QTimer::timeout, &notifier(), [t] {
            if (idle())
                emit notifier().becameIdle();
            else if (gate().holds.load() == 0)
                t->start(std::chrono::duration_cast<std::chrono::milliseconds>(kQuietTime - sinceChange()) + kRoundedUp);
            // else the hold's release starts it again
        });
        return t;
    }();
    return timer;
}

void startWaitingForQuiet() {
    if (QTimer* t = quietTimer())
        t->start(kQuietTime);
}

}

void changed() {
    gate().lastChange.store(Clock::now().time_since_epoch().count());
    startWaitingForQuiet();
}

void hold() {
    ++gate().holds;
}

// The change is noted before the hold ends, so whoever sees no holds sees the wait for quiet started too.
void release() {
    Gate& g = gate();
    g.lastChange.store(Clock::now().time_since_epoch().count());
    {
        const std::scoped_lock lock(g.mutex);  // so a waiter between asking and waiting can't miss it
        --g.holds;
    }
    g.woken.notify_all();
    startWaitingForQuiet();
}

bool idle() {
    return gate().holds.load() == 0 && sinceChange() >= kQuietTime;
}

void waitUntilIdle(const std::function<bool()>& stop) {
    Gate& g = gate();
    std::unique_lock lock(g.mutex);
    while (!stop() && !idle()) {
        if (g.holds.load() > 0)
            g.woken.wait(lock);  // until a release, or wakeWaiting()
        else
            g.woken.wait_for(lock, kQuietTime - sinceChange());
    }
}

void wakeWaiting() {
    Gate& g = gate();
    {
        const std::scoped_lock lock(g.mutex);
    }
    g.woken.notify_all();
}

Notifier& notifier() {
    static auto* shared = new Notifier;  // lives as long as the program, as the application's own objects may outlive statics
    return *shared;
}

}
