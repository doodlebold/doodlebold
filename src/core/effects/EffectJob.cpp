#include "core/effects/EffectJob.h"

#include "core/util/CpuCores.h"
#include "core/util/ThreadPriority.h"

#include <algorithm>
#include <thread>
#include <utility>

namespace doodlebold {

EffectJob::EffectJob(std::shared_ptr<const EffectSource> source, const EffectSettings& settings, const QRect& focus) {
    m_state->source = std::move(source);
    m_state->settings = settings;
    std::thread([state = m_state, focus] {
        run(*state, focus);
        {
            std::scoped_lock lock(state->endMutex);
            state->reached.store(true);
        }
        state->signal.notify_all();
    }).detach();
}

EffectJob::~EffectJob() {
    cancel();
    if (m_state->settings.kind != EffectKind::Plugin)
        wait();
}

void EffectJob::cancel() {
    m_state->cancel.store(true);
}

bool EffectJob::wait(std::chrono::milliseconds timeout) {
    std::unique_lock lock(m_state->endMutex);
    return m_state->signal.wait_for(lock, timeout, [this] { return isFinished(); });
}

void EffectJob::wait() {
    std::unique_lock lock(m_state->endMutex);
    m_state->signal.wait(lock, [this] { return isFinished(); });
}

double EffectJob::progress() const {
    const int total = m_state->total.load();
    if (total < 0)
        return 0;
    return total == 0 ? 1.0 : static_cast<double>(m_state->done.load()) / total;
}

std::vector<EffectTile> EffectJob::take() {
    std::scoped_lock lock(m_state->mutex);
    return std::exchange(m_state->ready, {});
}

QString EffectJob::failure() const {
    std::scoped_lock lock(m_state->mutex);
    return m_state->failure;
}

// On threads that give way to the interface (lowerThisThreadsPriority) and leave it a core: the job's own plus helpers, each taking
// the next item. A plugin's filter has none: its helper takes one call at a time, so more threads would only queue, ahead of the
// calls of a newer job.
void EffectJob::parallel(State& state, int n, const std::function<void(int)>& item) {
    std::atomic<int> next{0};
    const auto work = [&] {
        for (int i = next++; i < n && !state.cancel.load(); i = next++)
            item(i);
    };
    const int helpers = state.settings.kind == EffectKind::Plugin ? 0 : std::clamp(cpu_cores::used() - 2, 0, std::max(0, n - 1));
    std::vector<std::thread> pool;
    pool.reserve(static_cast<std::size_t>(helpers));
    for (int t = 0; t < helpers; ++t)
        pool.emplace_back([&] {
            lowerThisThreadsPriority();
            work();
        });
    work();
    for (std::thread& t : pool)
        t.join();
}

void EffectJob::run(State& state, QRect focus) {
    lowerThisThreadsPriority();
    EffectRenderer renderer(*state.source, state.settings, &state.cancel);
    const bool plugin = state.settings.kind == EffectKind::Plugin;
    std::vector<TileCoord> tiles = renderer.tiles();
    renderer.order(tiles, focus);
    state.total.store(static_cast<int>(tiles.size()));
    renderer.prepare([&state](int n, const std::function<void(int)>& item) { parallel(state, n, item); });
    parallel(state, static_cast<int>(tiles.size()), [&](int i) {
        const TileCoord c = tiles[static_cast<std::size_t>(i)];
        const TilePtr pixels = renderer.render(c);
        if (const QString why = plugin ? renderer.failure() : QString(); !why.isEmpty()) {
            std::scoped_lock lock(state.mutex);
            state.failure = why;
            state.cancel.store(true);  // the rest would stay as they were: the job stops at the first failure
            return;
        }
        const bool changed = pixels != state.source->pixels.tileShared(c.x, c.y);
        {
            std::scoped_lock lock(state.mutex);
            state.ready.push_back({c, pixels, changed});
        }
        ++state.done;
    });
}
EditResult<> applyEffectAtOnce(DocumentState& s, LayerId id, const EffectSettings& settings, const std::function<void()>& waiting) {
    LayerNode* n = s.layers.find(id);
    if (!n)
        return EditResult<>::failure(EditError::NoSuchLayer);
    if (n->isFolder())
        return EditResult<>::failure(EditError::NotARasterLayer);
    if (n->isText())
        return EditResult<>::failure(EditError::NotForThisLayer);
    if (n->props.locked)
        return EditResult<>::failure(EditError::LayerLocked);
    if (!n->props.visible)
        return EditResult<>::failure(EditError::LayerHidden);
    auto source = std::make_shared<EffectSource>();
    source->pixels = n->pixels;
    source->selection = s.selection;
    source->keepAlpha = n->props.preserveOpacity;
    source->canvas = s.layers.size();
    EffectJob job(source, settings, QRect());
    if (waiting) {
        while (!job.wait(kAtOnceWaitSlice))
            waiting();
    } else {
        job.wait();
    }
    if (!job.failure().isEmpty())
        return EditResult<>::failure(EditError::FilterFailed);
    bool changed = false;
    for (const EffectTile& tile : job.take()) {
        if (!tile.changed)
            continue;
        n->pixels.setTile(tile.coord.x, tile.coord.y, tile.pixels);
        changed = true;
    }
    return changed ? EditResult<>{} : EditResult<>::failure(EditError::NoChange);
}
}
