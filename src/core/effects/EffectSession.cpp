#include "core/effects/EffectSession.h"

#include "core/document/Document.h"

#include <algorithm>
#include <utility>

namespace doodlebold {

namespace {

std::chrono::milliseconds wholeWithin = EffectSession::kWholeWithin;
int wholeMostTiles = EffectSession::kWholeMostTiles;

}

void EffectSession::setWholeWithinForTesting(std::chrono::milliseconds limit) {
    wholeWithin = limit;
}

void EffectSession::setWholeMostTilesForTesting(int tiles) {
    wholeMostTiles = tiles;
}

EditResult<std::shared_ptr<EffectSession>> EffectSession::begin(Document& doc, const EffectSettings& settings) {
    using R = EditResult<std::shared_ptr<EffectSession>>;
    const LayerId id = doc.reachLayer(doc.currentLayerId());  // the current track's own layer, shown (Document::reachLayer)
    const EditResult<TiledImage*> target = doc.paintTarget(id);
    if (!target)
        return R::failure(target.error());
    auto source = std::make_shared<EffectSource>();
    source->pixels = *target.value();
    source->selection = doc.selection();
    source->keepAlpha = doc.layer(id)->props.preserveOpacity;
    source->canvas = doc.size();
    return std::shared_ptr<EffectSession>(new EffectSession(doc, id, std::move(source), settings));
}

EffectSession::EffectSession(Document& doc, LayerId layer, std::shared_ptr<const EffectSource> source, const EffectSettings& settings)
    : m_doc(doc), m_layer(layer), m_source(std::move(source)), m_settings(settings) {}

EffectSession::~EffectSession() {
    if (!m_done)
        cancel();
}

void EffectSession::setSettings(const EffectSettings& settings) {
    if (settings == m_waiting.value_or(m_settings))
        return;
    if (holdsBack()) {
        m_waiting = settings == m_settings ? std::nullopt : std::optional<EffectSettings>(settings);
        return;
    }
    m_waiting.reset();
    m_settings = settings;
    retireJob();
    if (m_preview)
        compute();
}

// A young job, or one finished but not shown yet, that has planned few enough tiles: its result goes up whole before the newer
// values' job starts. One that hasn't planned its tiles yet may be large, so a new value stops it, as every value did before;
// nothing of it is shown yet, so that shows nothing partial. Values that come back to the job's own meanwhile leave nothing
// waiting (setSettings).
bool EffectSession::holdsBack() const {
    return m_preview && m_job && !m_complete && !m_progressive && !m_job->isCancelled() && m_job->tileCount() >= 0 && !large() &&
           (m_job->isFinished() || !pastLimit());
}

// Past kWholeMostTiles: such a job is as every job was before, its tiles going up as they finish.
bool EffectSession::large() const {
    return m_job->tileCount() > wholeMostTiles;
}

int EffectSession::tileCount() const {
    return m_job ? m_job->tileCount() : -1;
}

void EffectSession::startWaiting() {
    m_settings = *std::exchange(m_waiting, std::nullopt);
    retireJob();
    if (m_preview)
        compute();
}

bool EffectSession::pastLimit() const {
    return std::chrono::steady_clock::now() - m_jobStarted >= wholeWithin;
}

void EffectSession::setPreview(bool on) {
    if (on == m_preview)
        return;
    m_preview = on;
    if (on) {
        showAll();
        compute();
    } else {
        if (m_waiting) {  // nothing is shown now, so nothing to wait for
            m_settings = *std::exchange(m_waiting, std::nullopt);
            retireJob();
        }
        restoreAll();
    }
}

void EffectSession::compute() {
    if (!m_job && !m_done) {
        m_job = std::make_unique<EffectJob>(m_source, m_settings, m_focus);
        m_jobStarted = std::chrono::steady_clock::now();
        m_progressive = false;
    }
}

// The old job stops in its own time; the tiles it showed stay until the new job's replace them, so the canvas never flashes
// back to the old pixels between two slider positions.
void EffectSession::retireJob() {
    if (m_job) {
        m_job->cancel();
        m_retired.push_back(std::move(m_job));
    }
    m_results.clear();
    m_complete = false;
}

void EffectSession::show(TileMap& changes, TileCoord c, const TilePtr& pixels) {
    const TilePtr old = m_source->pixels.tileShared(c.x, c.y);
    const auto shown = m_shown.find(c);
    const TilePtr current = shown == m_shown.end() ? old : shown->second;
    if (pixels == current)
        return;
    changes[c] = pixels;
    if (pixels == old)
        m_shown.erase(c);
    else
        m_shown[c] = pixels;
}

void EffectSession::apply(const TileMap& changes) {
    if (!changes.empty())
        m_doc.restoreTiles(m_layer, changes);
}

bool EffectSession::update() {
    std::erase_if(m_retired, [](const std::unique_ptr<EffectJob>& j) { return j->isFinished(); });
    if (!m_job)
        return false;
    const bool finished = m_job->isFinished();  // before take(): every tile taken after it is in
    TileMap changes;
    if (!finished && !m_progressive && (large() || pastLimit())) {
        m_progressive = true;
        if (m_preview)
            for (const auto& [c, pixels] : m_results)
                show(changes, c, pixels);
        if (m_waiting) {  // past the limit a new value stops the job, as it always did, once its tiles so far are up
            apply(changes);
            startWaiting();
            return false;
        }
    }
    for (const EffectTile& t : m_job->take()) {
        if (t.changed)
            m_results[t.coord] = t.pixels;
        if (m_preview && m_progressive)
            show(changes, t.coord, t.pixels);
    }
    apply(changes);
    const bool whole = finished && !m_job->isCancelled();
    if (whole && m_preview)
        showAll();  // all of it at once; also puts back the tiles an earlier job changed and this one doesn't
    if (whole && m_waiting) {
        startWaiting();
        return false;
    }
    m_complete = whole;
    return m_complete;
}

double EffectSession::progress() const {
    return m_job ? m_job->progress() : 0.0;
}

QString EffectSession::failure() const {
    return m_job ? m_job->failure() : QString();
}

bool EffectSession::waitForResult(std::chrono::milliseconds timeout) {
    const auto until = std::chrono::steady_clock::now() + timeout;
    compute();
    for (;;) {
        if (m_job)
            m_job->wait(std::max(std::chrono::duration_cast<std::chrono::milliseconds>(until - std::chrono::steady_clock::now()),
                                 std::chrono::milliseconds(0)));
        if (update())
            return true;
        // update() has started the waiting values' job, unless this one stopped (cancelled, failed) or time is up.
        if (!m_job || m_job->isFinished() || std::chrono::steady_clock::now() >= until)
            return false;
    }
}

// The layer shows the current job's results and its old pixels everywhere else.
void EffectSession::showAll() {
    TileMap changes;
    const TileMap shown = m_shown;
    for (const auto& [c, pixels] : shown)
        if (!m_results.contains(c))
            show(changes, c, m_source->pixels.tileShared(c.x, c.y));
    for (const auto& [c, pixels] : m_results)
        show(changes, c, pixels);
    apply(changes);
}

void EffectSession::restoreAll() {
    TileMap changes;
    const TileMap shown = m_shown;
    for (const auto& [c, pixels] : shown)
        show(changes, c, m_source->pixels.tileShared(c.x, c.y));
    apply(changes);
}

EditResult<> EffectSession::commit() {
    if (!failure().isEmpty())
        return EditResult<>::failure(EditError::FilterFailed);
    if (m_done || !update())
        return EditResult<>::failure(EditError::NoChange);
    showAll();
    m_done = true;
    if (m_shown.empty())
        return EditResult<>::failure(EditError::NoChange);
    TileMap before;
    for (const auto& [c, pixels] : m_shown)
        before[c] = m_source->pixels.tileShared(c.x, c.y);
    m_doc.commitPixelEdit(m_layer, before, effectTitle(m_settings));
    return {};
}

void EffectSession::cancel() {
    if (m_job)
        m_job->cancel();
    restoreAll();
    m_done = true;
}

}

namespace doodlebold {

void EffectSession::abandon() {
    if (m_job)
        m_job->cancel();
    m_done = true;
}

}
