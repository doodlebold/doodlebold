#pragma once

#include "core/raster/TiledImage.h"
#include "core/selection/MagicWand.h"
#include "core/selection/SelectionOps.h"

#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace doodlebold::selection {

// Works a Magic Wand click out again on a thread of its own as its settings change, so a slow search never holds the panel. Only the
// newest settings wait: a search under way is finished, so a long drag of a slider still shows its way there. Its owner calls
// everything from one thread; `landed` is called on the worker's after each search.
class WandWorker {
public:
    struct Work {
        TiledImage source;
        QPoint seed;
        WandOptions options;
        std::optional<SelectionMask> before;  // the selection the click is combined with
        CombineMode combine = CombineMode::Replace;
    };
    struct Done {
        Work work;  // handed back, so every tile read here is let go of on the owner's thread
        std::optional<SelectionMask> selection;  // none when it was dropped
    };

    explicit WandWorker(std::function<void()> landed);
    ~WandWorker();
    WandWorker(const WandWorker&) = delete;
    WandWorker& operator=(const WandWorker&) = delete;

    void want(Work work);
    // The click is over: what waits, runs or has landed isn't wanted any more.
    void drop();
    // What was finished or stopped since, the newest last.
    std::vector<Done> takeDone();
    void waitUntilDone();

private:
    void loop();

    std::function<void()> m_landed;
    std::mutex m_mutex;  // the rest up to the thread
    std::condition_variable m_wake;
    std::condition_variable m_idle;
    std::optional<Work> m_next;
    std::vector<Done> m_done;
    std::atomic<bool> m_stop = false;  // the one running
    bool m_running = false;
    bool m_ending = false;
    std::thread m_thread;  // last: started once the rest is made
};

}
