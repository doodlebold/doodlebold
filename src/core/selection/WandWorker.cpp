#include "core/selection/WandWorker.h"

#include <utility>

namespace doodlebold::selection {

WandWorker::WandWorker(std::function<void()> landed) : m_landed(std::move(landed)), m_thread(&WandWorker::loop, this) {}

WandWorker::~WandWorker() {
    {
        const std::scoped_lock lock(m_mutex);
        m_ending = true;
        m_stop = true;
    }
    m_wake.notify_all();
    m_thread.join();
}

void WandWorker::want(Work work) {
    std::optional<Work> older(std::move(work));  // let go of outside the lock
    {
        const std::scoped_lock lock(m_mutex);
        m_next.swap(older);
    }
    m_wake.notify_all();
}

void WandWorker::drop() {
    std::optional<Work> waiting;
    const std::scoped_lock lock(m_mutex);
    m_next.swap(waiting);
    m_stop = true;
    for (Done& done : m_done)
        done.selection.reset();
}

std::vector<WandWorker::Done> WandWorker::takeDone() {
    const std::scoped_lock lock(m_mutex);
    return std::exchange(m_done, {});
}

void WandWorker::waitUntilDone() {
    std::unique_lock lock(m_mutex);
    m_idle.wait(lock, [this] { return !m_next && !m_running; });
}

void WandWorker::loop() {
    std::unique_lock lock(m_mutex);
    for (;;) {
        m_wake.wait(lock, [this] { return m_ending || m_next; });
        if (m_ending)
            return;
        Done done{std::move(*m_next), std::nullopt};
        m_next.reset();
        m_running = true;
        m_stop = false;
        lock.unlock();
        const Work& work = done.work;
        if (const std::optional<SelectionMask> found = magicWand(work.source, work.seed, work.options, m_stop))
            done.selection = combine(work.before, *found, work.combine);
        lock.lock();
        if (m_stop)
            done.selection.reset();
        m_done.push_back(std::move(done));
        m_running = false;
        if (!m_next)
            m_idle.notify_all();
        lock.unlock();
        m_landed();
        lock.lock();
    }
}

}
