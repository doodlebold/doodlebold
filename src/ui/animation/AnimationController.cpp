#include "ui/animation/AnimationController.h"

#include "core/animation/AnimationOps.h"
#include "core/animation/FrameReadAhead.h"
#include "core/document/Document.h"
#include "core/io/FileLimits.h"
#include "ui/Components.h"
#include "ui/FrameProgress.h"
#include "ui/animation/FrameStrip.h"
#include "ui/animation/SoundPlayback.h"
#include "ui/animation/CompositesPopup.h"
#include "ui/animation/TimelinePanel.h"

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QMessageBox>
#include <QProgressDialog>
#include <QPushButton>
#include <QStandardPaths>
#include <QTemporaryDir>

#include <algorithm>
#include <chrono>
#include <optional>

namespace doodlebold {

namespace {

// The export's frames read ahead of the encoder: those of the next FrameReadAhead::kPlayAhead beats it shows, held while they are
// near, so memory stays bounded however long the animation (frames-off-memory design, part 5). `beats` is the plan's, in order.
// `clear`: over clear, not on the paper (a transparent GIF).
std::function<QImage(int)> readingAhead(const DocumentState& state, const std::vector<int>& beats, FrameReadAhead& ahead,
                                        bool clear = false) {
    return [&state, &beats, &ahead, clear, at = std::size_t(0)](int beat) mutable {
        while (at < beats.size() && beats[at] < beat)
            ++at;
        std::vector<FrameHandle> wanted;
        int distinct = 0;  // a beat repeats in the plan for as long as its picture shows
        for (std::size_t i = at; i < beats.size() && distinct < FrameReadAhead::kPlayAhead; ++i) {
            if (i > at && beats[i] == beats[i - 1])
                continue;
            ++distinct;
            for (const FrameHandle& h : animation_ops::handlesAt(state, beats[i]))
                if (std::ranges::find(wanted, h) == wanted.end())
                    wanted.push_back(h);
        }
        ahead.want(wanted);
        return clear ? animation_ops::exportedBeatClear(state, beat) : animation_ops::exportedBeat(state, beat);
    };
}

// A copy, not a reference: an edit replaces the document's state, and with it the clip list a reference would point into.
std::optional<SoundClip> soundClip(const Animation& a, int id) {
    for (const SoundClip& c : a.sounds)
        if (c.id == id)
            return c;
    return std::nullopt;
}

// The canvas's own timeline, with its sounds, whatever is open.
DocumentState wholeCanvas(const Document& doc) {
    return doc.openCompositeId() ? animation_ops::withoutCopies(doc.state()) : doc.state();
}

// The clips that play and are exported: none of a hidden sound track, and no muted one.
std::vector<SoundClip> heardSounds(const Animation& a) {
    std::vector<SoundClip> out;
    std::ranges::copy_if(a.sounds, std::back_inserter(out), [&](const SoundClip& c) { return a.heard(c); });
    return out;
}

std::vector<double> gainsOf(const Animation& a, const std::vector<SoundClip>& clips) {
    std::vector<double> out;
    out.reserve(clips.size());
    for (const SoundClip& c : clips)
        out.push_back(a.gainOf(c));
    return out;
}

constexpr qint64 kMaxSoundBytes = 512LL << 20;

class WaitCursor {
public:
    WaitCursor() { QApplication::setOverrideCursor(Qt::WaitCursor); }
    ~WaitCursor() { QApplication::restoreOverrideCursor(); }
    WaitCursor(const WaitCursor&) = delete;
    WaitCursor& operator=(const WaitCursor&) = delete;
};

}

AnimationController::AnimationController(TimelinePanel* panel, ToolsSource tools, QWidget* dialogParent, QObject* parent)
    : QObject(parent),
      m_panel(panel),
      m_tools(std::move(tools)),
      m_parent(dialogParent),
      m_sound(std::make_unique<SoundPlayback>([this](const SoundClip& clip) { return decodedSound(clip); })) {
    m_playTimer.setTimerType(Qt::PreciseTimer);
    connect(&m_playTimer, &QTimer::timeout, this, &AnimationController::playTick);
    m_prepareTimer.setSingleShot(true);
    m_prepareTimer.setInterval(0);
    connect(&m_prepareTimer, &QTimer::timeout, this, [this] {
        if (m_doc && !isPlaying())
            m_sound->prepare(m_doc->animation().sounds);
    });
    connect(panel, &TimelinePanel::onionSettingsRequested, this, &AnimationController::showOnionSettings);
    connect(panel, &TimelinePanel::addFramesRequested, this, &AnimationController::addFrames);
    connect(panel, &TimelinePanel::previousRequested, this, &AnimationController::previousFrame);
    connect(panel, &TimelinePanel::nextRequested, this, &AnimationController::nextFrame);
    connect(panel, &TimelinePanel::playRequested, this, &AnimationController::togglePlay);
    connect(panel, &TimelinePanel::newFrameRequested, this, &AnimationController::newFrame);
    connect(panel, &TimelinePanel::duplicateRequested, this, [this] { duplicateFrames(); });
    connect(panel, &TimelinePanel::repeatRequested, this, &AnimationController::repeatFrames);
    connect(panel, &TimelinePanel::holdSetRequested, this, &AnimationController::setHold);
    connect(panel, &TimelinePanel::holdAlwaysRequested, this, &AnimationController::setHoldAlways);
    connect(panel, &TimelinePanel::addTrackRequested, this, &AnimationController::addTrack);
    connect(panel, &TimelinePanel::deleteTrackRequested, this, &AnimationController::deleteTrack);
    connect(panel, &TimelinePanel::clearTrackRequested, this, &AnimationController::clearTrack);
    connect(panel, &TimelinePanel::trackHiddenRequested, this, &AnimationController::setTrackHidden);
    connect(panel, &TimelinePanel::trackLockedRequested, this, &AnimationController::setTrackLocked);
    connect(panel, &TimelinePanel::clearFramesRequested, this, &AnimationController::clearFrames);
    connect(panel, &TimelinePanel::soundEndRequested, this, &AnimationController::setSoundEnd);
    connect(panel, &TimelinePanel::loopRequested, this, &AnimationController::setLoop);
    connect(panel, &TimelinePanel::soundStartRequested, this, &AnimationController::setSoundStart);
    connect(panel, &TimelinePanel::deleteRequested, this, [this] { deleteFrames(); });
    connect(panel->strip(), &FrameStrip::deleteFramesRequested, this, &AnimationController::deleteSelected);
    connect(panel->strip(), &FrameStrip::copyFramesRequested, this, &AnimationController::copyFrames);
    connect(panel->strip(), &FrameStrip::cutFramesRequested, this, &AnimationController::cutFrames);
    connect(panel->strip(), &FrameStrip::pasteFramesRequested, this, &AnimationController::pasteFrames);
    connect(panel, &TimelinePanel::addSoundRequested, this, &AnimationController::addSound);
    connect(panel, &TimelinePanel::addVideoRequested, this, &AnimationController::addVideo);
    connect(panel, &TimelinePanel::removeSoundRequested, this, [this](int id) {
        if (m_doc)
            report(m_doc->removeSound(id));
    });
    connect(panel, &TimelinePanel::removeSoundsRequested, this, [this](const std::vector<int>& ids) {
        if (m_doc)
            report(m_doc->removeSounds(ids));
    });
    connect(panel, &TimelinePanel::firstRequested, this, [this] {
        stop();
        if (m_doc)
            report(m_doc->goToFrame(0));
    });
    connect(panel, &TimelinePanel::lastRequested, this, [this] {
        stop();
        if (m_doc)
            report(m_doc->goToFrame(m_doc->frameCount() - 1));
    });
    connect(panel, &TimelinePanel::duplicateTrackRequested, this, [this](int track) {
        if (m_doc)
            report(m_doc->duplicateTrack(track));
    });
    connect(panel, &TimelinePanel::exportRequested, this, &AnimationController::exportVideo);
    connect(panel, &TimelinePanel::keepOnlyRequested, this, &AnimationController::keepOnlyThisFrame);
    connect(panel, &TimelinePanel::hideRequested, this, [this] { setTimelineShown(false); });
    connect(panel, &TimelinePanel::refused, this, &AnimationController::refused);
    connectComposites();
    panel->strip()->setSoundPeaks([this](const SoundClip& clip) { return soundPeaks(clip); });
}

AnimationController::~AnimationController() {
    m_playTimer.stop();
    for (std::thread& t : m_measurers)
        t.join();
}

void AnimationController::setDocument(Document* doc) {
    if (doc == m_doc)
        return;
    stop();
    for (const QMetaObject::Connection& c : m_docConnections)
        disconnect(c);
    m_docConnections.clear();
    m_doc = doc;
    m_panel->setDocument(doc);
    if (m_popup) {
        m_popup->setDocument(doc);
        if (!doc)
            m_popup->hide();
    }
    if (doc) {
        m_docConnections = {connect(doc, &Document::animationChanged, this, &AnimationController::syncSound)};
        if (!m_known.contains(doc)) {
            m_known.insert(doc);
            connect(doc, &QObject::destroyed, this, [this, doc] { forget(doc); });
        }
    }
    syncSound();
    emit timelineShownChanged(timelineShown());
    if (doc)
        putInOlderVideo(doc);
}

bool AnimationController::timelineShown() const {
    return m_doc && m_doc->animation().view.timelineShown;
}

void AnimationController::setTimelineShown(bool shown) {
    setTimelineShown(m_doc, shown);
}

void AnimationController::setTimelineShown(Document* doc, bool shown) {
    if (!doc || doc->animation().view.timelineShown == shown)
        return;
    TimelineView view = doc->animation().view;
    view.timelineShown = shown;
    doc->setTimelineView(view);
    if (doc == m_doc)
        emit timelineShownChanged(shown);
}

std::vector<int> AnimationController::targetFrames() const {
    if (!m_doc)
        return {};
    if (timelineShown())
        return m_panel->selectedFrames();
    return {m_doc->currentFrame()};
}

std::vector<animation_ops::FrameCell> AnimationController::targetCells() const {
    if (!m_doc)
        return {};
    if (!timelineShown())
        return {{m_doc->animation().currentTrack, m_doc->currentFrame()}};
    std::vector<animation_ops::FrameCell> out;
    for (const FrameStrip::Cell& c : m_panel->strip()->selectedCells())
        out.push_back({c.track, c.frame});
    return out;
}

void AnimationController::newFrame() {
    if (!m_doc)
        return;
    stop();
    report(m_doc->newFrame());
}

void AnimationController::addFrames() {
    if (!m_doc)
        return;
    stop();
    if (const std::optional<int> count = askFrameCount(); count && m_doc)
        report(m_doc->addFrames(*count));
}

void AnimationController::duplicateFrames(bool selection) {
    if (!m_doc)
        return;
    stop();
    if (!selection) {
        report(m_doc->duplicateFrames({m_doc->currentFrame()}));
        return;
    }
    report(m_doc->changeEachTrack(tr("Duplicate Frame"), targetCells(), [](DocumentState& s, std::vector<int> frames) -> EditResult<> {
        const EditResult<int> copied = animation_ops::duplicateFrames(s, std::move(frames));
        return copied ? EditResult<>{} : EditResult<>::failure(copied.error());
    }));
}

void AnimationController::repeatFrames() {
    if (!m_doc)
        return;
    stop();
    const std::vector<animation_ops::FrameCell> cells = targetCells();
    if (cells.size() == 1 && m_panel->strip()->isBlock(cells.front().track, cells.front().frame)) {
        repeatBlock(cells.front());
        return;
    }
    std::set<int> tracks;
    for (const animation_ops::FrameCell& c : cells)
        tracks.insert(c.track);
    const std::optional<int> times = askRepeatTimes(static_cast<int>(cells.size()), static_cast<int>(tracks.size()));
    if (!times || !m_doc)
        return;
    const EditResult<> repeated = m_doc->repeatFrames(cells, *times);
    if (!repeated && repeated.error() == EditError::TooManyLayers)  // its own text advises on a video
        emit refused(
            tr("That would make more layers than a file holds (%1): repeat fewer frames, or fewer times.").arg(file_limits::kMaxLayers));
    else
        report(repeated);
}

void AnimationController::deleteFrames(bool selection) {
    if (!m_doc)
        return;
    stop();
    if (!selection) {
        report(m_doc->deleteFrames({m_doc->currentFrame()}));
        return;
    }
    report(m_doc->changeEachTrack(tr("Delete Frame"), targetCells(), &animation_ops::deleteFrames));
}

void AnimationController::changeHold(int delta) {
    if (m_doc)
        report(m_doc->changeEachTrack(
            delta > 0 ? tr("Hold More") : tr("Hold Less"), targetCells(),
            [delta](DocumentState& s, std::vector<int> frames) { return animation_ops::changeHold(s, std::move(frames), delta); }));
}

void AnimationController::addTrack() {
    if (!m_doc)
        return;
    stop();
    report(m_doc->addTrack());
}

void AnimationController::deleteTrack(int track) {
    if (!m_doc)
        return;
    stop();
    report(m_doc->deleteTrack(track));
}

void AnimationController::clearTrack(int track) {
    if (!m_doc)
        return;
    stop();
    report(m_doc->clearTrack(track));
}

void AnimationController::setTrackHidden(int track, bool hidden) {
    if (m_doc)
        report(m_doc->setTrackHidden(track, hidden));
}

void AnimationController::setTrackLocked(int track, bool locked) {
    if (m_doc)
        report(m_doc->setTrackLocked(track, locked));
}

// Delete for the timeline: the selected clips go, else the selected frames of every track; a track with every frame selected,
// keeping one, is cleared instead (Clear Track), but with a block among them they go, an empty frame left. One undo step.
void AnimationController::deleteSelected() {
    if (!m_doc)
        return;
    if (const std::vector<int> clips = m_panel->strip()->selectedSounds(); !clips.empty()) {
        report(m_doc->removeSounds(clips));
        return;
    }
    stop();
    report(m_doc->changeEachTrack(tr("Delete Frame"), targetCells(), [](DocumentState& s, std::vector<int> frames) {
        const bool clears = static_cast<int>(frames.size()) >= s.animation.frameCount() && !animation_ops::holdsBlock(s.animation, frames);
        return clears ? animation_ops::clearFrames(s, std::move(frames)) : animation_ops::deleteFrames(s, std::move(frames));
    }));
}

void AnimationController::copyFrames() {
    if (!m_doc)
        return;
    keepCopied(m_doc->copyFrames(targetFrames()));
}

void AnimationController::keepCopied(animation_ops::CopiedFrames copied) {
    m_copiedFrames = std::move(copied);
    m_copiedComposites = {};
    if (m_popup)
        m_popup->setCanPaste(false);
}

void AnimationController::cutFrames() {
    if (!m_doc)
        return;
    stop();
    animation_ops::CopiedFrames copied = m_doc->copyFrames(targetFrames());
    const EditResult<> cut = m_doc->deleteFrames(targetFrames());
    if (cut)
        keepCopied(std::move(copied));
    report(cut);
}

void AnimationController::pasteFrames() {
    if (!m_doc)
        return;
    if (!m_copiedComposites.composites.empty()) {
        stop();
        report(m_doc->pasteCompositesAt(m_copiedComposites, m_doc->animation().currentTrack, targetFrames().back() + 1));
        return;
    }
    if (m_copiedFrames.frames.empty()) {
        emit refused(tr("No frames have been copied."));
        return;
    }
    stop();
    report(m_doc->pasteFrames(m_copiedFrames, targetFrames().back()));
}

// Clear Frame: the selected frames' drawings go (all of the track's: Clear Track).
void AnimationController::clearFrames() {
    if (!m_doc)
        return;
    stop();
    report(m_doc->clearFrames(targetFrames()));
}

void AnimationController::setHold(int hold) {
    if (m_doc)
        report(m_doc->changeEachTrack(tr("Hold"), targetCells(), [hold](DocumentState& s, std::vector<int> frames) {
            return animation_ops::setHolds(s, std::move(frames), hold);
        }));
}

void AnimationController::setHoldAlways(bool always) {
    if (m_doc)
        report(m_doc->changeEachTrack(tr("Hold Always"), targetCells(), [always](DocumentState& s, std::vector<int> frames) {
            return animation_ops::setHoldAlways(s, frames.back(), always);
        }));
}

void AnimationController::setLoop(bool loop) {
    if (m_doc)
        report(m_doc->setPlayback(m_doc->animation().fps, loop));
}

void AnimationController::setSoundStart(int id, double seconds) {
    if (!m_doc)
        return;
    const std::optional<SoundClip> c = soundClip(m_doc->animation(), id);
    if (!c)
        return;
    report(m_doc->moveSound(id, static_cast<int>(std::lround(std::max(0.0, seconds) * m_doc->animation().fps)), c->track));
}

// End At: the clip stops at `seconds` from the first frame (trimming its end, or giving back what was trimmed); at least a
// beat after it starts and no later than the file's end.
void AnimationController::setSoundEnd(int id, double seconds) {
    if (!m_doc)
        return;
    const std::optional<SoundClip> found = soundClip(m_doc->animation(), id);
    if (!found)
        return;
    const SoundClip& c = *found;
    const double fps = m_doc->animation().fps;
    const double played = seconds - c.startSeconds(fps);
    if (played * fps < 1.0 - 1e-6) {
        emit refused(tr("A sound ends at least a beat after it starts (%1 s).").arg(c.startSeconds(fps) + 1.0 / fps, 0, 'f', 2));
        return;
    }
    const double trimEnd = std::max(0.0, c.seconds - c.trimStart - played);
    report(m_doc->trimSound(id, c.startBeat, c.trimStart, trimEnd));
}

bool AnimationController::keepOnlyThisFrame() {
    if (!m_doc || !m_doc->animation().isAnimation())
        return false;
    stop();
    if (!confirmKeepOnly(m_doc->frameCount(), m_doc->currentFrame()))
        return false;
    const auto kept = m_doc->keepOnlyCurrentFrame();
    report(kept);
    return kept.ok();
}

void AnimationController::previousFrame() {
    if (!m_doc)
        return;
    stop();
    const int f = m_doc->currentFrame();
    if (f > 0)
        report(m_doc->goToFrame(f - 1));
    else if (m_doc->animation().loop && m_doc->frameCount() > 1)
        report(m_doc->goToFrame(m_doc->frameCount() - 1));
}

void AnimationController::nextFrame() {
    if (!m_doc)
        return;
    stop();
    const int f = m_doc->currentFrame();
    if (f + 1 < m_doc->frameCount())
        report(m_doc->goToFrame(f + 1));
    else if (m_doc->animation().loop && m_doc->frameCount() > 1)
        report(m_doc->goToFrame(0));
}

void AnimationController::togglePlay() {
    if (isPlaying()) {
        stop();
        return;
    }
    if (!m_doc || m_doc->animation().totalBeats() < 2 || m_doc->isPainting())
        return;
    const Animation& a = m_doc->animation();
    const int first = a.playFirst(), last = a.playLast();
    if (last <= first)
        return;  // a play range of one beat
    m_playStartBeat = a.beat;
    if (a.beat < first || a.beat > last || (!a.loop && a.beat >= last))
        m_playStartBeat = first;  // outside the play range, or at its end without a loop: from its start
    m_beat = m_playStartBeat;
    m_doc->setPlaying(true);  // before the playhead moves: the Layers panel stays as it was when Play was pressed
    (void)m_doc->goToBeat(m_playStartBeat);  // at once, not at the first tick
    m_beat = m_playStartBeat;
    m_playClock.start();
    m_playTimer.start(std::max(1, static_cast<int>(1000.0 / (a.fps * a.view.speed) / 2)));
    retryWithFfmpeg();
    const std::vector<SoundClip> heard = heardSounds(a);
    m_sound->play(heard, gainsOf(a, heard), a.fps, m_playStartBeat, a.view.speed);
    m_panel->setPlaying(true);
    emit playingChanged(true);
}

// Hiding or showing a sound track, muting a clip or a track's volume, while the animation plays, changes what is heard at
// once. While it doesn't play, the clips are made ready to play.
void AnimationController::syncSound() {
    if (!m_doc)
        return;
    if (!isPlaying()) {
        m_prepareTimer.start();
        return;
    }
    const std::vector<SoundClip> heard = heardSounds(m_doc->animation());
    std::vector<int> ids;
    ids.reserve(heard.size());
    for (const SoundClip& c : heard)
        ids.push_back(c.id);
    const std::vector<double> gains = gainsOf(m_doc->animation(), heard);
    if (ids != m_sound->playing())
        m_sound->play(heard, gains, m_doc->animation().fps, m_beat, m_doc->animation().view.speed);
    else
        m_sound->setGains(heard, gains);
}

const std::vector<int>& AnimationController::playingSounds() const {
    return m_sound->playing();
}

void AnimationController::stop() {
    if (!isPlaying())
        return;
    m_playTimer.stop();
    m_sound->stop();
    if (m_doc) {
        m_doc->endScrub();  // a beat showing from previews is read, as a drag's end reads it
        m_doc->setPlaying(false);
    }
    m_panel->setPlaying(false);
    emit playingChanged(false);
}

// The beat follows the clock, so a slow frame is skipped rather than slowing the animation down.
void AnimationController::playTick() {
    if (!m_doc || m_doc->isPainting()) {
        stop();
        return;
    }
    const Animation& a = m_doc->animation();
    int beat = m_playStartBeat + static_cast<int>(static_cast<double>(m_playClock.elapsed()) * a.fps * a.view.speed / 1000.0);
    if (beat > a.playLast()) {  // past the play range's end
        if (!a.loop) {
            playTo(a.playLast());  // a late tick skips beats, and it ends on the last one all the same
            stop();
            return;
        }
        m_playStartBeat = a.playFirst();
        m_playClock.start();
        beat = m_playStartBeat;
        const std::vector<SoundClip> heard = heardSounds(a);
        m_sound->play(heard, gainsOf(a, heard), a.fps, beat, a.view.speed);
    }
    playTo(beat);
}

// A beat whose frames aren't read yet shows from their previews and plays on, never waiting for the disk; they take the previews'
// place as the read-ahead brings them (Document::scrubTo).
void AnimationController::playTo(int beat) {
    if (beat == m_beat)
        return;
    m_beat = beat;
    (void)m_doc->scrubTo(beat);
}

const SoundPeaks* AnimationController::soundPeaks(const SoundClip& clip) {
    const std::shared_ptr<const DecodedSound> sound = decodedSound(clip);
    return sound && !sound->peaks().peaks.empty() ? &sound->peaks() : nullptr;
}

// Decoded once per clip's bytes, on a thread, by the external FFmpeg where it is set up (never asked for here: without it a clip
// has no waveform and plays silently); the waveform and playback share it.
std::shared_ptr<const DecodedSound> AnimationController::decodedSound(const SoundClip& clip) {
    if (!clip.data)
        return nullptr;
    if (const auto it = m_sounds.find(clip.data); it != m_sounds.end())
        return it->second;
    const auto tools = m_tools(false);
    m_sounds[clip.data] = nullptr;  // asked: decoded once, on a thread
    if (!tools) {
        m_withoutFfmpeg.insert(clip.data);
        return nullptr;
    }
    ++m_measuring;
    m_measurers.emplace_back([this, data = clip.data, seconds = clip.seconds, t = *tools] {
        auto decoded = DecodedSound::decode(t, *data, seconds);
        std::shared_ptr<const DecodedSound> sound = decoded ? std::move(decoded).value() : nullptr;
        QMetaObject::invokeMethod(
            this,
            [this, data, sound] {
                m_sounds[data] = sound;
                --m_measuring;
                if (sound)
                    m_sound->soundsReady();
                m_panel->strip()->update();
            },
            Qt::QueuedConnection);
    });
    return nullptr;
}

// Clips asked for while FFmpeg wasn't set up are decoded once it is (found without asking: set up in Options, or for another
// task since), from the next Play; looking for it at every paint of the waveforms would be too often.
void AnimationController::retryWithFfmpeg() {
    if (m_withoutFfmpeg.empty() || !m_tools(false))
        return;
    for (const auto& data : m_withoutFfmpeg)
        m_sounds.erase(data);
    m_withoutFfmpeg.clear();
}

void AnimationController::waitForPeaks() {
    while (m_measuring > 0)
        QApplication::processEvents(QEventLoop::AllEvents, 20);
}

// What only a closed canvas used goes with it: with no canvas shown, its clips' players (another canvas shown prepares its own
// in their place); and the waveforms of clips nothing else holds, which kept the clips' sound.
void AnimationController::forget(Document* doc) {
    m_known.erase(doc);
    if (!m_doc) {
        m_sound->stop();
        m_sound->prepare({});
    }
    std::erase_if(m_withoutFfmpeg, [](const auto& data) { return data.use_count() <= 2; });  // here and in m_sounds only
    std::erase_if(m_sounds, [](const auto& decoded) { return decoded.first.use_count() == 1; });
}

// A file from before a video's pictures were frames (0.1.4 and earlier), as it first becomes the current canvas: its video's
// pictures read with FFmpeg and put into their frames as raster layers at the bottom, at the video's opacity (decided
// 2026-12-13). Without the video file or FFmpeg the frames keep their drawings, and the user is told.
void AnimationController::putInOlderVideo(Document* doc) {
    const std::optional<OlderVideo> older = doc->takeOlderVideo();
    if (!older)
        return;
    std::optional<VideoFrames> pictures;
    QString why;
    if (!QFileInfo::exists(older->video.path))
        why = tr("The video file is missing: %1").arg(QDir::toNativeSeparators(older->video.path));
    else if (const auto tools = m_tools(true)) {
        pictures.emplace(older->video, doc->size(), VideoFrames::defaultCacheRoot());
        if (!readVideoPictures(*pictures, *tools, older->video.path)) {
            QDir(pictures->folder()).removeRecursively();  // cancelled or failed partway
            pictures.reset();
            why = tr("Its pictures couldn't be read.");
        }
    } else {
        why = tr("FFmpeg is needed to read it.");
    }
    const Animation& a = doc->animation();
    const int track = a.indexOfTrack(older->track);
    const int frames = track < 0 ? 0 : a.tracks[static_cast<std::size_t>(track)].frameCount();
    // Part of opening the file, which goes on to the end: no Cancel.
    (void)withFrameProgress(
        m_parent, tr("Add Video"), tr("Adding the video's pictures to %1 frames"), frames,
        [&](const Document::FrameProgress& progress) {
            doc->putOlderPictures(*older, [&pictures](int i) { return pictures ? pictures->picture(i) : QImage(); }, progress);
            return EditResult<>{};
        },
        FrameCancel::Uncancellable);
    if (pictures)
        QDir(pictures->folder()).removeRecursively();  // the canvas's own now
    else
        showError(tr("Video"), tr("This file is from an earlier Doodlebold that showed a video under its frames. The video's pictures "
                                  "could not be added to the frames, which keep their drawings.\n\n%1")
                                   .arg(why));
}

bool AnimationController::addVideo() {
    if (!m_doc)
        return false;
    const QString file = askVideoFile();
    return !file.isEmpty() && addVideoFile(m_doc, file);
}

bool AnimationController::addVideoFile(Document* doc, const QString& file, VideoInto into) {
    stop();
    if (gifPictureCount(file) > 0) {  // read by Doodlebold's own reader, not FFmpeg
        const std::optional<GifInfo> info = readGif(file, tr("Add Video"));
        if (!info)
            return false;
        const auto choice = askAddGif(file, *info, doc->animation(), doc->size(), into);
        return choice && putInGif(doc, file, *info, *choice, into);
    }
    const auto tools = m_tools(true);
    if (!tools)
        return false;
    Result<VideoInfo, QString> info = Result<VideoInfo, QString>::failure({});
    {
        WaitCursor wait;
        info = probeVideo(*tools, file);
    }
    if (!info) {
        showError(tr("Add Video"), tr("“%1” could not be used.\n\n%2").arg(QFileInfo(file).fileName(), info.error()));
        return false;
    }
    const auto choice = askAddVideo(file, info.value(), *tools, *doc, into);
    if (!choice)
        return false;
    VideoReference v;
    v.path = QFileInfo(file).absoluteFilePath();
    v.sourceSize = info.value().size;
    v.sourceFps = info.value().fps;
    v.seconds = info.value().seconds;
    if (choice->spliced) {
        v.spliced = true;
        v.start = choice->start;
        v.seconds = choice->end - choice->start;
    }
    v.hasSound = info.value().hasSound;
    v.fps = choice->follow ? choice->fps : doc->animation().fps;
    v.scale = choice->scale;
    v.lossless = choice->lossless;
    // The video's pictures, read into the disk cache at the timeline's rate, become the frames of a drawn track: ordinary raster
    // layers, the canvas's own, so the cache goes once they are made (frames-off-memory design, part 7).
    VideoFrames pictures(v, doc->size(), VideoFrames::defaultCacheRoot());
    const QString cache = pictures.folder();
    if (!readVideoPictures(pictures, *tools, file)) {
        QDir(cache).removeRecursively();  // cancelled or failed partway
        return false;
    }
    animation_ops::PictureTrack spec;
    spec.name = QFileInfo(file).completeBaseName();
    spec.pictureName = QFileInfo(file).fileName();
    spec.pictures = v.pictureCount();
    spec.step = v.step;
    spec.beats = v.beatCount();
    spec.startBeat = choice->startBeat(doc->animation());
    spec.opacity = choice->opacity;
    spec.follow = choice->follow;
    spec.fps = v.fps;
    if (choice->keepSound) {
        WaitCursor wait;
        if (const auto sound = extractVideoSound(*tools, v)) {
            SoundClip clip;
            clip.name = QFileInfo(file).completeBaseName() + QStringLiteral(".wav");
            clip.data = std::make_shared<const QByteArray>(sound.value());
            clip.seconds = v.seconds;
            clip.startBeat = spec.startBeat;
            spec.sound = clip;
        }
    }
    const EditResult<> added = withFrameProgress(
        m_parent, tr("Add Video"), tr("Adding the video's %1 frames"), spec.pictures, [&](const Document::FrameProgress& progress) {
            const EditResult<int> made = doc->addPictureTrack(spec, [&pictures](int i) { return pictures.picture(i); }, progress);
            return made ? EditResult<>{} : EditResult<>::failure(made.error());
        });
    QDir(cache).removeRecursively();
    report(added);
    if (added)
        setTimelineShown(doc, true);
    return added.ok();
}

// The video's pictures written into the disk cache by FFmpeg, with a progress bar and Cancel as Export Video has. False if
// cancelled or they couldn't be read (said so).
bool AnimationController::readVideoPictures(const VideoFrames& pictures, const FfmpegTools& tools, const QString& file) {
    if (pictures.isCached())
        return true;
    std::atomic<int> done{0};
    std::atomic<int> total{0};
    std::atomic<bool> cancel{false};
    std::atomic<bool> finished{false};
    Result<int, QString> read = Result<int, QString>::failure({});
    std::thread worker([&] {
        read = pictures.extract(tools, [&](int n, int of) {
            done = n;
            total = of;
            return !cancel.load();
        });
        finished = true;
    });
    QProgressDialog progress(tr("Reading the video …"), tr("Cancel"), 0, 0, m_parent);
    progress.setWindowTitle(tr("Add Video"));
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(kProgressShowsAfterMs);
    while (!finished) {
        progress.setMaximum(std::max(1, total.load()));
        progress.setValue(std::min(done.load(), std::max(0, total.load() - 1)));
        if (progress.wasCanceled())
            cancel = true;
        QApplication::processEvents(QEventLoop::AllEvents, kProgressEventsMs);
        std::this_thread::sleep_for(std::chrono::milliseconds(kProgressPollMs));
    }
    worker.join();
    progress.reset();
    if (cancel)
        return false;
    if (!read) {
        showError(tr("Add Video"), tr("“%1” could not be read.\n\n%2").arg(QFileInfo(file).fileName(), read.error()));
        return false;
    }
    return true;
}

std::optional<GifInfo> AnimationController::readGif(const QString& file, const QString& title) {
    Result<GifInfo, QString> info = Result<GifInfo, QString>::failure({});
    {
        WaitCursor wait;
        info = readGifInfo(file);
    }
    if (!info) {
        showError(title, tr("“%1” could not be used.\n\n%2").arg(QFileInfo(file).fileName(), info.error()));
        return std::nullopt;
    }
    return info.value();
}

// A GIF's new canvas is made only once the dialog is answered: Cancel (File › Open on a GIF too) opens nothing.
bool AnimationController::newFromGif(const QString& file) {
    stop();
    const std::optional<GifInfo> info = readGif(file, tr("New from File"));
    if (!info)
        return false;
    const auto choice = askAddGif(file, *info, Animation{}, info->size, VideoInto::NewCanvas);
    if (!choice)
        return false;
    auto* doc = new Document(info->size, Qt::white);
    doc->setSourceName(QFileInfo(file).completeBaseName());
    emit documentCreated(doc);
    if (m_doc != doc)
        setDocument(doc);
    putInGif(doc, file, *info, *choice, VideoInto::NewCanvas);
    return true;
}

bool AnimationController::putInGif(Document* doc, const QString& file, const GifInfo& info, const AddVideoChoice& choice,
                                   VideoInto into) {
    const double fps = choice.follow ? choice.fps : doc->animation().fps;
    const std::vector<GifFrame> frames = gifFrames(info, fps);
    VideoReference v;
    v.sourceSize = info.size;
    v.scale = choice.scale;
    const QSize readSize = pictureSize(v, doc->size());
    animation_ops::PictureTrack spec;
    spec.name = QFileInfo(file).completeBaseName();
    spec.pictureName = QFileInfo(file).fileName();
    spec.pictures = static_cast<int>(frames.size());
    for (const GifFrame& f : frames) {
        spec.holds.push_back(f.hold);
        spec.beats += f.hold;
    }
    spec.startBeat = choice.startBeat(doc->animation());
    spec.opacity = choice.opacity;
    spec.follow = choice.follow;
    spec.fps = fps;
    if (into == VideoInto::NewCanvas)
        spec.loop = choice.loop;
    GifPictureReader reader(file, info);
    const auto picture = [&](int frame) {
        const QImage read = reader.picture(frames[static_cast<std::size_t>(frame)].picture);
        return read.isNull() ? read
                             : pictureOnCanvas(read.size() == readSize ? read : read.scaled(readSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation),
                                               doc->size());
    };
    const EditResult<> added = withFrameProgress(
        m_parent, into == VideoInto::NewCanvas ? tr("New from File") : tr("Add Video"), tr("Adding the GIF's %1 frames"), spec.pictures,
        [&](const Document::FrameProgress& progress) {
            const EditResult<int> made = doc->addPictureTrack(spec, picture, progress);
            return made ? EditResult<>{} : EditResult<>::failure(made.error());
        });
    report(added);
    if (added)
        setTimelineShown(doc, true);
    return added.ok();
}

bool AnimationController::newFromFile() {
    const QString file = askVideoFile();
    return !file.isEmpty() && newFromFile(file);
}

bool AnimationController::newFromFile(const QString& file) {
    if (gifPictureCount(file) > 0)
        return newFromGif(file);
    const auto tools = m_tools(true);
    if (!tools)
        return false;
    Result<VideoInfo, QString> info = Result<VideoInfo, QString>::failure({});
    {
        WaitCursor wait;
        info = probeVideo(*tools, file);
    }
    if (!info) {
        showError(tr("New from File"), tr("“%1” could not be used.\n\n%2").arg(QFileInfo(file).fileName(), info.error()));
        return false;
    }
    auto* doc = new Document(info.value().size, Qt::white);
    doc->setSourceName(QFileInfo(file).completeBaseName());
    emit documentCreated(doc);
    if (m_doc != doc)
        setDocument(doc);
    addVideoFile(doc, file, VideoInto::NewCanvas);
    return true;
}

bool AnimationController::addSound() {
    if (!m_doc)
        return false;
    const QString file = askSoundFile();
    if (file.isEmpty())
        return false;
    QFile f(file);
    if (!f.open(QIODevice::ReadOnly) || f.size() > kMaxSoundBytes) {
        showError(tr("Add Sound"), tr("“%1” could not be read.").arg(QFileInfo(file).fileName()));
        return false;
    }
    const QByteArray bytes = f.readAll();
    const auto tools = m_tools(true);
    if (!tools)
        return false;
    Result<double, QString> length = Result<double, QString>::failure({});
    {
        WaitCursor wait;
        length = probeSoundDuration(*tools, file);
    }
    if (!length) {
        showError(tr("Add Sound"), tr("“%1” could not be used as a sound.\n\n%2").arg(QFileInfo(file).fileName(), length.error()));
        return false;
    }
    return addSoundFile(file, bytes, length.value());
}

bool AnimationController::addSoundFile(const QString& file, const QByteArray& bytes, double seconds) {
    if (!m_doc)
        return false;
    SoundClip clip;
    clip.name = QFileInfo(file).fileName();
    clip.data = std::make_shared<const QByteArray>(bytes);
    clip.seconds = seconds;
    clip.startBeat = m_doc->animation().startBeat(m_doc->currentFrame());
    const auto added = m_doc->addSound(clip);
    report(added);
    return added.ok();
}

bool AnimationController::exportVideo() {
    if (!m_doc)
        return false;
    stop();
    const auto ffmpeg = m_tools(true);
    if (!ffmpeg)
        return false;
    const QString encoder = chooseVideoEncoder(*ffmpeg);
    if (encoder.isEmpty()) {
        showError(tr("Export Video"), tr("This FFmpeg (%1) has no H.264 or MPEG-4 encoder.").arg(ffmpeg->ffmpeg));
        return false;
    }
    const QString base = QFileInfo(m_doc->displayName()).completeBaseName();
    const QString dir = !m_doc->filePath().isEmpty() ? QFileInfo(m_doc->filePath()).absolutePath()
                                                     : QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
    QString path = askExportPath(QDir(dir.isEmpty() ? QDir::homePath() : dir).filePath(base + QStringLiteral(".mp4")));
    if (path.isEmpty())
        return false;
    if (QFileInfo(path).suffix().compare(QLatin1String("mp4"), Qt::CaseInsensitive) != 0)
        path += QStringLiteral(".mp4");

    // Tiles are shared and never change: safe to read on the worker. With a composite open, the whole canvas is still exported.
    const DocumentState state = wholeCanvas(*m_doc);
    const AnimationExportPlan plan = planAnimationExport(state.animation, m_doc->size());
    QTemporaryDir soundDir;
    const std::vector<SoundClip> heard = heardSounds(state.animation);
    const AudioPlan audio = soundClipsPlan(heard, gainsOf(state.animation, heard), state.animation.fps, plan.seconds(), soundDir.path());
    EncodeSettings settings;
    settings.output = path;
    std::atomic<int> done{0};
    std::atomic<bool> cancel{false};
    std::atomic<bool> finished{false};
    AnimationExportResult result;
    const FfmpegTools& tools = *ffmpeg;
    FrameReadAhead ahead;
    std::thread worker([&] {
        result = exportAnimation(
            tools, plan, settings, audio, readingAhead(state, plan.beats, ahead),
            [&](int n, int) {
                done = n;
                return !cancel.load();
            });
        finished = true;
    });
    const int total = static_cast<int>(plan.beats.size());
    QProgressDialog progress(tr("Writing the video …"), tr("Cancel"), 0, total, m_parent);
    progress.setWindowTitle(tr("Export Video"));
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(kProgressShowsAfterMs);
    while (!finished) {
        progress.setValue(std::min(done.load(), std::max(0, total - 1)));
        if (progress.wasCanceled())
            cancel = true;
        QApplication::processEvents(QEventLoop::AllEvents, kProgressEventsMs);
        std::this_thread::sleep_for(std::chrono::milliseconds(kProgressPollMs));
    }
    worker.join();
    progress.reset();
    if (result.cancelled) {
        emit message(tr("Export cancelled"));
        return false;
    }
    if (!result.ok) {
        showError(tr("Export Video"), tr("The export failed.\n\n%1").arg(result.error));
        return false;
    }
    emit message(tr("Exported “%1”").arg(QFileInfo(path).fileName()));
    return true;
}

bool AnimationController::exportGif() {
    if (!m_doc)
        return false;
    stop();
    const auto ffmpeg = m_tools(true);
    if (!ffmpeg)
        return false;
    const std::optional<GifExportSettings> settings = askExportGif(*m_doc);
    if (!settings)
        return false;
    const QString base = QFileInfo(m_doc->displayName()).completeBaseName();
    const QString dir = !m_doc->filePath().isEmpty() ? QFileInfo(m_doc->filePath()).absolutePath()
                                                     : QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
    QString path = askGifPath(QDir(dir.isEmpty() ? QDir::homePath() : dir).filePath(base + QStringLiteral(".gif")));
    if (path.isEmpty())
        return false;
    if (QFileInfo(path).suffix().compare(QLatin1String("gif"), Qt::CaseInsensitive) != 0)
        path += QStringLiteral(".gif");

    // The pictures are written on disk, in the program's cache folder, not the temporary folder: that can be memory (tmpfs).
    const QString cacheRoot = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    QDir().mkpath(cacheRoot);
    QTemporaryDir work(QDir(cacheRoot).filePath(QStringLiteral("gif-export-XXXXXX")));
    if (!work.isValid()) {
        showError(tr("Export GIF"), tr("No folder for the GIF's pictures in %1.").arg(QDir::toNativeSeparators(cacheRoot)));
        return false;
    }
    const DocumentState state = wholeCanvas(*m_doc);  // as exportVideo's
    const GifExportPlan plan = planGifExport(state.animation, m_doc->size(), *settings);
    std::vector<int> beats;
    for (const GifPicture& p : plan.pictures)
        beats.push_back(p.beat);
    std::atomic<int> done{0};
    std::atomic<int> total{static_cast<int>(plan.pictures.size()) + kGifFfmpegSteps};
    std::atomic<bool> cancel{false};
    std::atomic<bool> finished{false};
    AnimationExportResult result;
    const FfmpegTools& tools = *ffmpeg;
    FrameReadAhead ahead;
    std::thread worker([&] {
        result = doodlebold::exportGif(tools, plan, *settings, path, work.path(), readingAhead(state, beats, ahead, settings->transparent),
                           [&](int n, int of) {
                               done = n;
                               total = of;
                               return !cancel.load();
                           });
        finished = true;
    });
    QProgressDialog progress(tr("Writing the GIF …"), tr("Cancel"), 0, total.load(), m_parent);
    progress.setWindowTitle(tr("Export GIF"));
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(kProgressShowsAfterMs);
    while (!finished) {
        progress.setValue(std::min(done.load(), std::max(0, total.load() - 1)));
        if (progress.wasCanceled())
            cancel = true;
        QApplication::processEvents(QEventLoop::AllEvents, kProgressEventsMs);
        std::this_thread::sleep_for(std::chrono::milliseconds(kProgressPollMs));
    }
    worker.join();
    progress.reset();
    if (result.cancelled) {
        emit message(tr("Export cancelled"));
        return false;
    }
    if (!result.ok) {
        showError(tr("Export GIF"), tr("The export failed.\n\n%1").arg(result.error));
        return false;
    }
    emit message(tr("Exported “%1”").arg(QFileInfo(path).fileName()));
    return true;
}

std::optional<GifExportSettings> AnimationController::askExportGif(const Document& doc) {
    ExportGifDialog dialog(wholeCanvas(doc).animation, doc.size(), m_parent);
    return dialog.exec() == QDialog::Accepted ? std::optional(dialog.settings()) : std::nullopt;
}

QString AnimationController::askGifPath(const QString& suggested) {
    return QFileDialog::getSaveFileName(m_parent, tr("Export GIF"), suggested, tr("GIF animation (*.gif)"));
}

void AnimationController::showOnionSettings() {
    if (!m_doc)
        return;
    if (const std::optional<TimelineView> view = askOnionSkin(m_doc->animation().view))
        m_doc->setTimelineView(*view);
}

std::optional<TimelineView> AnimationController::askOnionSkin(const TimelineView& now) {
    OnionSkinDialog dialog(now, m_parent);
    return dialog.exec() == QDialog::Accepted ? std::optional(dialog.view()) : std::nullopt;
}

std::optional<int> AnimationController::askFrameCount() {
    AddFramesDialog dialog(m_parent);
    return dialog.exec() == QDialog::Accepted ? std::optional(dialog.count()) : std::nullopt;
}

std::optional<int> AnimationController::askRepeatTimes(int frames, int tracks) {
    RepeatFramesDialog dialog(frames, tracks, m_parent);
    return dialog.exec() == QDialog::Accepted ? std::optional(dialog.times()) : std::nullopt;
}

bool AnimationController::confirmKeepOnly(int frameCount, int currentFrame) {
    QMessageBox box(QMessageBox::Question, tr("Keep Only This Frame"), keepOnlyQuestion(frameCount, currentFrame), QMessageBox::NoButton,
                    m_parent);
    QPushButton* keep = box.addButton(keepOnlyButtonText(currentFrame), QMessageBox::AcceptRole);
    box.addButton(QMessageBox::Cancel);
    box.setDefaultButton(keep);
    box.exec();
    return box.clickedButton() == keep;
}

QString AnimationController::askVideoFile() {
    return QFileDialog::getOpenFileName(m_parent, tr("Choose a Video or GIF"),
                                        QStandardPaths::writableLocation(QStandardPaths::MoviesLocation),
                                        tr("Videos and GIFs (*.mp4 *.mov *.m4v *.mkv *.webm *.avi *.gif);;All files (*)"));
}

std::optional<AddVideoChoice> AnimationController::askAddGif(const QString& file, const GifInfo& info, const Animation& animation,
                                                             const QSize& canvas, VideoInto into) {
    VideoInfo shown;
    shown.size = info.size;
    shown.fps = gifFrameRate(info);
    shown.seconds = info.seconds();
    AddVideoDialog dialog(QFileInfo(file).fileName(), shown, animation, canvas, m_parent, {}, into, &info);
    dialog.estimateWith([file, info, canvas]() -> std::optional<FrameCosts> {
        const std::vector<int> scales(std::begin(AddVideoDialog::kScales), std::end(AddVideoDialog::kScales));
        return estimateGifFrameCosts(file, info, canvas, scales);
    });
    if (dialog.exec() != QDialog::Accepted)
        return std::nullopt;
    return dialog.choice();
}

std::optional<AddVideoChoice> AnimationController::askAddVideo(const QString& file, const VideoInfo& info, const FfmpegTools& tools,
                                                               const Document& doc, VideoInto into) {
    VideoReference v;
    v.path = file;
    v.sourceSize = info.size;
    v.seconds = info.seconds;
    AddVideoDialog dialog(QFileInfo(file).fileName(), info, doc.animation(), doc.size(), m_parent, {}, into);
    dialog.estimateWith([tools, v, canvas = doc.size()]() -> std::optional<FrameCosts> {
        const std::vector<int> scales(std::begin(AddVideoDialog::kScales), std::end(AddVideoDialog::kScales));
        auto estimated = estimateFrameCosts(tools, v, canvas, scales);
        return estimated ? std::optional(estimated.value()) : std::nullopt;  // none read: the dialog leaves the estimate out
    });
    if (dialog.exec() != QDialog::Accepted)
        return std::nullopt;
    return dialog.choice();
}

QString AnimationController::askSoundFile() {
    return QFileDialog::getOpenFileName(m_parent, tr("Choose a Sound"), QStandardPaths::writableLocation(QStandardPaths::MusicLocation),
                                        tr("Sounds (*.wav *.mp3 *.ogg *.oga *.flac *.m4a *.aac *.opus);;All files (*)"));
}

QString AnimationController::askExportPath(const QString& suggested) {
    return QFileDialog::getSaveFileName(m_parent, tr("Export Video"), suggested, tr("MP4 video (*.mp4)"));
}

void AnimationController::showError(const QString& title, const QString& text) {
    components::plainMessage(m_parent, QMessageBox::Warning, title, text);
}

}
