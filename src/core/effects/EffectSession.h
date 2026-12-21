#pragma once

#include "core/document/EditError.h"
#include "core/effects/EffectJob.h"
#include "core/layers/LayerId.h"

#include <QRect>

#include <chrono>
#include <memory>
#include <optional>
#include <vector>

namespace doodlebold {

class Document;

// An effect on the current layer, or on its mask while that is the target, from its dialog opening to OK or Cancel. While
// Preview is on the layer shows the effect;
// the layer itself holds the preview, so the canvas, the Navigator and the layer's thumbnail all show it. A job that finishes
// within kWholeWithin, over at most kWholeMostTiles tiles, shows its result whole, so a slider dragged quickly shows one value at
// a time, never one value's middle over another's edges; a longer or larger job shows its tiles as they finish, so a large layer
// shows its progress, and never puts so many up at once that the window waits.
// commit() keeps the result as one undo step; cancel(), or destroying the session uncommitted, puts the layer back as it
// was. The document must outlive the session and must not be edited meanwhile (the dialog is modal).
// A mask is worked on as an opaque grey picture of the canvas, its values the grey and hidden black, so the effects do to it what
// they do to a layer; what it keeps past the canvas stays, as when it is painted or filled.
class EffectSession {
public:
    // How long a job may run and still have its result shown whole, in ms. Past it the job's tiles go up as they finish
    // (every EffectController::kUpdateMs), and a new value stops it, as every job did before. A Brightness/Contrast preview
    // of a 1848 x 4000 layer showed whole 26–46 ms after a slider was let go on a 16-thread desktop (the job and up to one
    // check), so it is shown whole with room for a computer a few times slower; a job much longer than this would leave the
    // canvas still for that long while a slider is dragged, where its progress tells more. With 150, a rapid drag over that
    // layer showed no partial frame, against about half of the frames when every value restarted the job. No other value
    // was tried; kWholeMostTiles keeps larger layers, whose jobs come near this, as before.
    static constexpr std::chrono::milliseconds kWholeWithin{150};
    // Tests set another limit, so a job counts as young (or not) whatever the machine's speed; nothing else calls it.
    static void setWholeWithinForTesting(std::chrono::milliseconds limit);
    // The most tiles a job may cover and still have its result shown whole: a 4096 x 4096 canvas. A larger job is as every job
    // was before, its tiles going up as they finish and a new value stopping it, whatever its time: putting a large result up
    // at once holds the window. In a rapid 2 s Brightness/Contrast drag on a 16-thread desktop, a 2772 x 6000 layer (4,136
    // tiles) shown whole held the window no more than tile by tile (no gap over 50 ms between the slider's values); 3696 x 8000
    // (7,250 tiles) and up held it more (0.2–0.4 s of the 2 s, and 15–20 % fewer values sent), and 6930 x 15000 (25,615
    // tiles) 0.9 s. 4096 is a round size just under the largest that held nothing; sizes between 4,136 and 7,250 tiles were
    // not tried.
    static constexpr int kWholeMostTiles = 4096;
    // Tests set another limit, so a small layer's job counts as large; nothing else calls it.
    static void setWholeMostTilesForTesting(int tiles);

    // Refused where painting is: a folder, a text layer, a locked or hidden layer. On a mask, a folder's and a text layer's too, a
    // locked or hidden layer and a mask switched off are.
    static EditResult<std::shared_ptr<EffectSession>> begin(Document& doc, const EffectSettings& settings);
    ~EffectSession();
    EffectSession(const EffectSession&) = delete;
    EffectSession& operator=(const EffectSession&) = delete;

    // The values of the job running or shown: the newest values once a waiting one's job has started.
    const EffectSettings& settings() const { return m_settings; }
    // New values from the dialog. While previewing, a young job whose result isn't shown yet (holdsBack) runs on, and the
    // newest values wait for it; otherwise the old job stops and a job for them starts at once.
    void setSettings(const EffectSettings& settings);
    // Values wait for the running job: update() shows its result and starts theirs once it finishes, or stops it and starts
    // theirs once it runs past the limit.
    bool isWaiting() const { return m_waiting.has_value(); }
    // How many tiles the running job covers: -1 before it has planned them, or with no job. Until it has, a new value stops it.
    int tileCount() const;
    // Off, the layer shows its old pixels and nothing is worked out until OK.
    void setPreview(bool on);
    // The part of the canvas on screen, which a preview fills first.
    void setFocus(const QRect& focus) { m_focus = focus; }

    // Starts the job for the current settings, if it isn't running.
    void compute();
    // Puts on the layer what the job has finished (while previewing): all of it once it has finished, or what it has so far
    // once it has run past the limit; then starts the waiting values' job. Call it often, from a timer. Returns isComplete().
    bool update();
    // The job for the newest values has finished every tile.
    bool isComplete() const { return m_complete; }
    // 0 … 1.
    double progress() const;
    // Why the current job's plugin filter failed, which stops it: empty while it hasn't.
    QString failure() const;
    // Blocks until the result is complete or the timeout passes, computing it if needed; returns isComplete().
    bool waitForResult(std::chrono::milliseconds timeout);

    // Needs the complete result. One undo step named after the effect; NoChange when no pixel changed (none is recorded),
    // FilterFailed after failure().
    EditResult<> commit();
    // The layer back as it was.
    void cancel();
    // The document is gone: stop without touching it.
    void abandon();

private:
    EffectSession(Document& doc, LayerId layer, std::shared_ptr<const EffectSource> source, const EffectSettings& settings);
    void retireJob();
    bool holdsBack() const;
    bool pastLimit() const;
    bool large() const;
    void startWaiting();
    void show(TileMap& changes, TileCoord c, const TilePtr& pixels);
    void apply(const TileMap& changes);
    void applyToMask(const TileMap& changes);
    EditResult<> commitMask();
    void showAll();
    void restoreAll();

    Document& m_doc;
    LayerId m_layer;
    // On a mask: the document's picture of it (Document::maskPaintTarget), and the mask as it was. Null on a layer.
    TiledImage* m_maskPicture = nullptr;
    SelectionMask m_maskBefore;
    std::shared_ptr<const EffectSource> m_source;
    EffectSettings m_settings;
    bool m_preview = true;
    bool m_done = false;      // committed or cancelled
    bool m_complete = false;  // every tile of the current job is in m_results
    QRect m_focus;
    std::unique_ptr<EffectJob> m_job;
    std::vector<std::unique_ptr<EffectJob>> m_retired;  // cancelled jobs still stopping, so nothing waits for them
    TileMap m_results;  // the current job's finished tiles that differ from the layer's
    TileMap m_shown;    // what the layer shows that differs from its old pixels
    std::optional<EffectSettings> m_waiting;  // the newest values, waiting for the young job to finish
    std::chrono::steady_clock::time_point m_jobStarted;
    bool m_progressive = false;  // the job ran past the limit, so its tiles go up as they finish
};

}
