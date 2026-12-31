#include "core/io/FileSwap.h"

#include <QtGlobal>

#include <condition_variable>
#include <mutex>

namespace doodlebold::io {

namespace {

std::mutex s_mutex;  // guards the two below
std::condition_variable s_changed;
int s_readers = 0;  // threads reading now
bool s_swapping = false;  // a save is replacing a file, or waits for the readers to be done so it can

// How many FileReading and FileSwap this thread is inside: only the first goes through the gate, or a thread would wait for itself.
thread_local int t_inside = 0;

}

FileReading::FileReading() {
    if (t_inside++ > 0)
        return;
    std::unique_lock lock(s_mutex);
    s_changed.wait(lock, [] { return !s_swapping; });
    ++s_readers;
}

FileReading::~FileReading() {
    if (--t_inside > 0)
        return;
    bool last = false;
    {
        const std::scoped_lock lock(s_mutex);
        last = --s_readers == 0 && s_swapping;
    }
    if (last)
        s_changed.notify_all();
}

FileSwap::FileSwap() {
    Q_ASSERT(t_inside == 0);
    std::unique_lock lock(s_mutex);
    s_changed.wait(lock, [] { return !s_swapping; });
    s_swapping = true;
    s_changed.wait(lock, [] { return s_readers == 0; });
    ++t_inside;
}

FileSwap::~FileSwap() {
    --t_inside;
    {
        const std::scoped_lock lock(s_mutex);
        s_swapping = false;
    }
    s_changed.notify_all();
}

}
