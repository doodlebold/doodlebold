#pragma once

#include "core/animation/FrameLayers.h"

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace doodlebold {

// Reads frames ahead of need on a thread of its own and holds them in memory while they are wanted (frames-off-memory research,
// design part 5): the frames near the playhead, and while playing those of the beats coming next, so moving the playhead finds
// them read. Each read unpacks on several threads itself (FrameStore::kUnpackThreads). The thread starts no read while a stroke
// paints. Its owner calls want() and the destructor from one thread at a time; `arrived` is called on the reader's thread after
// each read.
class FrameReadAhead {
public:
    // Beats of frames read ahead of the playhead while playing: half a second at 24 fps. Reading 12 1080p video frames takes
    // about 80 ms on 8 threads, far ahead of the 500 ms they cover (research, design part 2).
    static constexpr int kPlayAhead = 12;

    explicit FrameReadAhead(std::function<void()> arrived = {});
    ~FrameReadAhead();
    FrameReadAhead(const FrameReadAhead&) = delete;
    FrameReadAhead& operator=(const FrameReadAhead&) = delete;

    // The frames to hold, the most urgent first: those not held yet are read in that order, the others let go of. A null handle is
    // left out.
    void want(const std::vector<FrameHandle>& handles);
    // Until every frame wanted so far is read, for tests and benches.
    void waitUntilRead();

private:
    void readerLoop();

    std::function<void()> m_arrived;
    std::mutex m_mutex;  // the rest up to the reader
    std::condition_variable m_wake;
    std::condition_variable m_idle;
    std::deque<FrameHandle> m_queue;  // wanted, not read yet, the most urgent first
    std::unordered_map<const FrameLayers*, FrameLease> m_held;
    std::vector<FrameHandle> m_wanted;
    bool m_reading = false;
    bool m_stopping = false;
    std::thread m_reader;  // last: started once the rest is made
};

}
