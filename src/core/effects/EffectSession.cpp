#include "core/effects/EffectSession.h"

#include "core/document/Document.h"

#include <algorithm>
#include <utility>
#include <vector>

namespace doodlebold {

namespace {

std::chrono::milliseconds wholeWithin = EffectSession::kWholeWithin;
int wholeMostTiles = EffectSession::kWholeMostTiles;

// The mask as an opaque grey picture of the canvas. Every tile of the canvas is there, those the mask hides and doesn't keep as
// black: a blur then reads them as hidden, not as nothing, and Invert shows them.
TiledImage greyPicture(const SelectionMask& mask) {
    static const TilePtr hidden = TiledImage::uniformTile({0, 0, 0, kChannelOne});
    static const TilePtr shown = TiledImage::uniformTile({kChannelOne, kChannelOne, kChannelOne, kChannelOne});
    TiledImage picture(mask.size());
    for (int ty = 0; ty < mask.tilesY(); ++ty)
        for (int tx = 0; tx < mask.tilesX(); ++tx) {
            const SelectionTile* values = mask.tile(tx, ty);
            if (!values || SelectionMask::isFull(values)) {
                picture.setTile(tx, ty, values ? shown : hidden);
                continue;
            }
            auto grey = std::make_shared<Tile>(Tile::Unset{});
            for (std::size_t i = 0; i < values->v.size(); ++i) {
                std::fill_n(grey->px.begin() + static_cast<std::ptrdiff_t>(i * 4), 3, static_cast<Channel>(values->v[i]));
                grey->px[i * 4 + 3] = kChannelOne;
            }
            picture.setTile(tx, ty, std::move(grey));
        }
    return picture;
}

// Whether the layer is on a locked track, by the top-level layer it is in.
bool onLockedTrack(const Document& doc, LayerId id) {
    LayerId top = id;
    for (const LayerNode* n = doc.layers().parentOf(id); n && n->props.id; n = doc.layers().parentOf(n->props.id))
        top = n->props.id;
    return doc.animation().lockedLayer(top);
}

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
    const bool onMask = doc.maskTarget() && id == doc.currentLayerId();
    if (onMask && onLockedTrack(doc, id))
        return R::failure(EditError::TrackLocked);
    const EditResult<TiledImage*> target = onMask ? doc.maskPaintTarget(id) : doc.paintTarget(id);
    if (!target)
        return R::failure(target.error());
    const SelectionMask mask = onMask ? *doc.layer(id)->mask : SelectionMask();
    if (onMask)
        *target.value() = greyPicture(mask);
    auto source = std::make_shared<EffectSource>();
    source->pixels = *target.value();
    source->selection = doc.selection();
    source->keepAlpha = onMask || doc.layer(id)->props.preserveOpacity;
    source->canvas = doc.size();
    std::shared_ptr<EffectSession> session(new EffectSession(doc, id, std::move(source), settings));
    if (onMask) {
        session->m_maskPicture = target.value();
        session->m_maskBefore = mask;
    }
    return session;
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
    if (changes.empty())
        return;
    if (m_maskPicture)
        applyToMask(changes);
    else
        m_doc.restoreTiles(m_layer, changes);
}

// The document copies the rectangles it is told of from its picture into the mask: a run of changed tiles side by side is one, so
// tiles that didn't change aren't copied and a whole canvas takes one call a row of tiles, not one a tile.
void EffectSession::applyToMask(const TileMap& changes) {
    std::vector<TileCoord> tiles;
    tiles.reserve(changes.size());
    for (const auto& [c, pixels] : changes) {
        m_maskPicture->setTile(c.x, c.y, pixels);
        tiles.push_back(c);
    }
    std::ranges::sort(tiles, {}, [](TileCoord c) { return std::pair(c.y, c.x); });
    QRect run;
    for (const TileCoord c : tiles) {
        const QRect r = c.pixelRect();
        if (!run.isEmpty() && (r.top() != run.top() || r.left() != run.right() + 1)) {
            m_doc.notifyMaskPainted(m_layer, run);
            run = QRect();
        }
        run |= r;
    }
    m_doc.notifyMaskPainted(m_layer, run);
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
    if (m_maskPicture)
        return commitMask();
    if (m_shown.empty())
        return EditResult<>::failure(EditError::NoChange);
    TileMap before;
    for (const auto& [c, pixels] : m_shown)
        before[c] = m_source->pixels.tileShared(c.x, c.y);
    m_doc.commitPixelEdit(m_layer, before, effectTitle(m_settings));
    return {};
}

// The document records the step, or none when the mask came out as it was.
EditResult<> EffectSession::commitMask() {
    m_doc.endMaskPaint(m_layer, true, effectTitle(m_settings));
    return *m_doc.layer(m_layer)->mask == m_maskBefore ? EditResult<>::failure(EditError::NoChange) : EditResult<>{};
}

void EffectSession::cancel() {
    if (m_job)
        m_job->cancel();
    if (!m_maskPicture)
        restoreAll();
    else if (!m_done)
        m_doc.endMaskPaint(m_layer, false, {});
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
