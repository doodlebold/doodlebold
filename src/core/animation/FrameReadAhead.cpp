#include "core/animation/FrameReadAhead.h"

#include "core/animation/FrameStore.h"
#include "core/util/StrokesPainting.h"

#include <algorithm>

namespace doodlebold {

FrameReadAhead::FrameReadAhead(std::function<void()> arrived)
    : m_arrived(std::move(arrived)), m_reader(&FrameReadAhead::readerLoop, this) {}

FrameReadAhead::~FrameReadAhead() {
    std::unordered_map<const FrameLayers*, FrameLease> held;  // let go of after the reader has ended, outside the lock
    {
        const std::scoped_lock lock(m_mutex);
        m_stopping = true;
        m_queue.clear();
        held.swap(m_held);
    }
    m_wake.notify_all();
    strokes_painting::wakeWaiting();  // a reader waiting for a stroke's end stops
    m_reader.join();
}

void FrameReadAhead::want(const std::vector<FrameHandle>& handles) {
    std::vector<FrameLease> dropped;  // let go of outside the lock: the last lease may free a frame's layers
    {
        const std::scoped_lock lock(m_mutex);
        m_wanted.clear();
        for (const FrameHandle& h : handles)
            if (h)
                m_wanted.push_back(h);
        const auto wanted = [this](const FrameLayers* h) {
            return std::ranges::any_of(m_wanted, [h](const FrameHandle& w) { return w.get() == h; });
        };
        for (auto it = m_held.begin(); it != m_held.end();) {
            if (wanted(it->first)) {
                ++it;
                continue;
            }
            dropped.push_back(std::move(it->second));
            it = m_held.erase(it);
        }
        m_queue.clear();
        for (const FrameHandle& h : m_wanted)
            if (!m_held.contains(h.get()))
                m_queue.push_back(h);
    }
    m_wake.notify_one();
}

void FrameReadAhead::waitUntilRead() {
    std::unique_lock lock(m_mutex);
    m_idle.wait(lock, [this] { return (m_queue.empty() && !m_reading) || m_stopping; });
}

void FrameReadAhead::readerLoop() {
    std::unique_lock lock(m_mutex);
    for (;;) {
        m_wake.wait(lock, [this] { return m_stopping || !m_queue.empty(); });
        if (m_stopping)
            return;
        lock.unlock();
        strokes_painting::waitWhileAny([this] {
            const std::scoped_lock stopping(m_mutex);
            return m_stopping;
        });
        lock.lock();
        if (m_stopping)
            return;
        if (m_queue.empty())
            continue;
        const FrameHandle next = m_queue.front();
        m_queue.pop_front();
        m_reading = true;
        lock.unlock();
        FrameLease read = next->read();
        // A frame read from the file it was opened from is whole until packed: reads go no faster than the store packs them.
        if (const std::shared_ptr<FrameStore> store = FrameStore::shared())
            store->waitForJobsAtMost(FrameStore::kJobsAhead);
        lock.lock();
        m_reading = false;
        const bool stillWanted = std::ranges::any_of(m_wanted, [&](const FrameHandle& w) { return w == next; });
        if (stillWanted)
            m_held.emplace(next.get(), std::move(read));
        if (m_queue.empty())
            m_idle.notify_all();
        if (m_arrived && stillWanted) {
            lock.unlock();
            read.reset();  // not held: let go of outside the lock (moved into m_held when wanted)
            m_arrived();
            lock.lock();
        } else if (read) {
            lock.unlock();
            read.reset();
            lock.lock();
        }
    }
}

}
