#pragma once

#include "core/document/DocumentState.h"
#include "core/document/EditError.h"
#include "core/effects/EffectRender.h"

#include <QRect>
#include <QString>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

namespace doodlebold {

// One tile the job has finished: its new pixels, and whether they differ from the layer's.
struct EffectTile {
    TileCoord coord;
    TilePtr pixels;
    bool changed = false;
};

// An effect worked out on threads of its own, which leave the interface a core, so the window stays responsive and painting
// smooth while it runs. Finished tiles are collected with take(), in the order of orderTiles(focus). Cancelling stops it
// between tiles; the destructor cancels and waits. The threads hold the job's state, so a plugin's filter's job is the exception:
// its destructor only cancels, as its filter may be in the middle of a call for as long as its helper takes (asking the user, on
// the window's thread, after 15 s), and the window must never wait on it.
class EffectJob {
public:
    EffectJob(std::shared_ptr<const EffectSource> source, const EffectSettings& settings, const QRect& focus);
    ~EffectJob();
    EffectJob(const EffectJob&) = delete;
    EffectJob& operator=(const EffectJob&) = delete;

    const EffectSettings& settings() const { return m_state->settings; }
    void cancel();
    bool isCancelled() const { return m_state->cancel.load(); }
    // Every tile is done (or the job was cancelled, or failed, and has stopped).
    bool isFinished() const { return m_state->reached.load(); }
    // Waits until the job is finished or `timeout` passes; returns isFinished().
    bool wait(std::chrono::milliseconds timeout);
    void wait();
    // 0 … 1, the share of tiles done.
    double progress() const;
    // How many tiles the job covers: -1 until it has planned them, which it does before it works any out.
    int tileCount() const { return m_state->total.load(); }
    std::vector<EffectTile> take();
    // Why a plugin's filter failed, which stops the job: empty while none has.
    QString failure() const;

private:
    struct State {
        std::shared_ptr<const EffectSource> source;
        EffectSettings settings;
        std::atomic<bool> cancel{false};
        std::atomic<int> total{-1};
        std::atomic<int> done{0};
        std::mutex mutex;  // guards ready and failure
        std::vector<EffectTile> ready;
        QString failure;
        std::mutex endMutex;
        std::condition_variable signal;
        std::atomic<bool> reached{false};
    };

    static void run(State& state, QRect focus);
    static void parallel(State& state, int n, const std::function<void(int)>& item);

    std::shared_ptr<State> m_state = std::make_shared<State>();
};

// `settings` over the layer `id` of `s` at once, with the job's own threads, waiting for it: the pixels a session's job gives
// for the same layer and selection (a Frames command's effect, on each frame's layer). Refused where a session is: a folder, a
// text layer, a locked or hidden layer; FilterFailed when a plugin's filter fails, the layer left as it was; NoChange when no
// pixel changes. `waiting`, when given, is called every kAtOnceWaitSlice while the job runs: on the window's thread it handles
// the window's events, as a plugin's helper that has gone quiet asks the user there (PluginHost's hang handler), and the window
// must never only wait on a plugin's job.
inline constexpr std::chrono::milliseconds kAtOnceWaitSlice{10};  // under a 60 Hz frame (16.7 ms); nothing else was tried
EditResult<> applyEffectAtOnce(DocumentState& s, LayerId id, const EffectSettings& settings, const std::function<void()>& waiting = {});
}
