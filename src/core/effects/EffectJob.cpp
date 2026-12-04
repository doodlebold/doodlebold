#include "core/effects/EffectJob.h"

#include "core/util/CpuCores.h"
#include "core/util/ThreadPriority.h"

#include <algorithm>
#include <thread>
#include <utility>

namespace doodlebold {

EffectJob::EffectJob(std::shared_ptr<const EffectSource> source, const EffectSettings& settings, const QRect& focus)
    : m_source(std::move(source)), m_settings(settings) {
    std::thread([this, focus, end = m_end] {
        run(focus);
        {
            std::scoped_lock lock(end->mutex);
            end->reached.store(true);
        }
        end->signal.notify_all();
    }).detach();
}

EffectJob::~EffectJob() {
    cancel();
    wait();
}

void EffectJob::cancel() {
    m_cancel.store(true);
}

bool EffectJob::wait(std::chrono::milliseconds timeout) {
    std::unique_lock lock(m_end->mutex);
    return m_end->signal.wait_for(lock, timeout, [this] { return isFinished(); });
}

void EffectJob::wait() {
    std::unique_lock lock(m_end->mutex);
    m_end->signal.wait(lock, [this] { return isFinished(); });
}

double EffectJob::progress() const {
    const int total = m_total.load();
    if (total < 0)
        return 0;
    return total == 0 ? 1.0 : static_cast<double>(m_done.load()) / total;
}

std::vector<EffectTile> EffectJob::take() {
    std::scoped_lock lock(m_mutex);
    return std::exchange(m_ready, {});
}

// On threads that give way to the interface (lowerThisThreadsPriority) and leave it a core: the job's own plus helpers, each taking
// the next item.
void EffectJob::parallel(int n, const std::function<void(int)>& item) {
    std::atomic<int> next{0};
    const auto work = [&] {
        for (int i = next++; i < n && !m_cancel.load(); i = next++)
            item(i);
    };
    const int helpers = std::clamp(cpu_cores::used() - 2, 0, std::max(0, n - 1));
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

void EffectJob::run(QRect focus) {
    lowerThisThreadsPriority();
    EffectRenderer renderer(*m_source, m_settings);
    std::vector<TileCoord> tiles = renderer.tiles();
    orderTiles(tiles, focus);
    m_total.store(static_cast<int>(tiles.size()));
    renderer.prepare([this](int n, const std::function<void(int)>& item) { parallel(n, item); });
    parallel(static_cast<int>(tiles.size()), [&](int i) {
        const TileCoord c = tiles[static_cast<std::size_t>(i)];
        const TilePtr pixels = renderer.render(c);
        const bool changed = pixels != m_source->pixels.tileShared(c.x, c.y);
        {
            std::scoped_lock lock(m_mutex);
            m_ready.push_back({c, pixels, changed});
        }
        ++m_done;
    });
}

}
