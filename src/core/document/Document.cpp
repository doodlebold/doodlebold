#include "core/document/Document.h"

#include "core/animation/AnimationOps.h"
#include "core/animation/Composites.h"
#include "core/animation/FrameReadAhead.h"
#include "core/animation/FrameStore.h"

#include "core/document/DocumentCommands.h"
#include "core/document/LayerOps.h"
#include "core/document/SelectionEdits.h"
#include "core/document/TransformEdits.h"
#include "core/document/UndoDisk.h"
#include "core/io/FileLimits.h"
#include "core/layers/Compositor.h"
#include "core/layers/StyleRender.h"
#include "core/paint/StrokeMemory.h"
#include "core/timelapse/TimelapseRecorder.h"
#include "core/util/CanvasIdle.h"
#include "core/util/StrokesPainting.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QPainter>
#include <QTimer>

#include <algorithm>
#include <tuple>
#include <atomic>
#include <utility>

namespace doodlebold {

int Document::s_untitledCounter = 0;
int Document::s_documentCounter = 0;

namespace {

// A Layers panel command, acting on the chosen frame's layers alone (animation_ops::inFrame): it never reaches another track's.
template <typename Op> auto framed(Op op) {
    return [op = std::move(op)](DocumentState& s) { return animation_ops::inFrame(s, op); };
}

// A command that adds a layer, refused while the chosen track is hidden: none of its frames is in the stack to take the layer, which
// would belong to no frame, and a file can't hold that. Paste and Import Layer too, so one rule holds for them all.
template <typename Op> auto addingLayer(Op op) {
    return [op = std::move(op)](DocumentState& s) {
        using R = decltype(op(s));
        const AnimationTrack* t = s.animation.track();
        return t && t->hidden ? R::failure(EditError::TrackHidden) : op(s);
    };
}

// The longer side of a thumbnail `height` pixels high.
int thumbnailSide(const QSize& canvas, int height) {
    return std::max(1, height * std::max(canvas.width(), canvas.height()) / std::max(1, canvas.height()));
}

// Each layer's thumbnail, `maxSide` pixels at most, drawn at its opacity over the paper (Document::cellThumbnail).
QImage layerThumbnails(const std::vector<LayerNode>& nodes, const QSize& canvas, int maxSide, int height, const QColor& paper) {
    QImage out;
    for (const LayerNode& n : nodes) {
        const bool flattened = n.isFolder() || n.props.styles.shows();
        const QImage layer = flattened ? Compositor::flatten({&n}, canvas).thumbnail(maxSide) : n.pixels.thumbnail(maxSide);
        if (out.isNull()) {
            out = QImage(layer.size(), QImage::Format_RGBA8888_Premultiplied);
            out.fill(paper);
        }
        QPainter p(&out);
        p.setOpacity(flattened ? 1.0 : n.props.opacity / 100.0);  // a flattened picture has it already
        p.drawImage(0, 0, layer);
    }
    if (out.isNull()) {
        out = QImage(QSize(maxSide, maxSide).scaled(canvas, Qt::KeepAspectRatio).boundedTo(QSize(maxSide, height)),
                     QImage::Format_RGBA8888_Premultiplied);
        out.fill(paper);
    }
    return out;
}

// A frame's preview drawn over the paper at the size layerThumbnails gives (TiledImage::thumbnail's: the canvas scaled so its long
// side is `maxSide` at most).
QImage previewThumbnail(const QImage& preview, const QSize& canvas, int maxSide, const QColor& paper) {
    const double scale = std::min(1.0, double(maxSide) / std::max(canvas.width(), canvas.height()));
    const QSize size(std::max(1, int(std::lround(canvas.width() * scale))), std::max(1, int(std::lround(canvas.height() * scale))));
    QImage out(size, QImage::Format_RGBA8888_Premultiplied);
    out.fill(paper);
    QPainter p(&out);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    p.drawImage(out.rect(), preview);
    return out;
}

std::atomic<int> s_undoSteps{Document::kUndoLimit};
std::atomic<AppOptions::UndoPlace> s_undoPlace{AppOptions::UndoPlace::RamOnly};
std::shared_ptr<UndoDisk> s_undoDisk;  // main thread only

DocumentContent blankContent(const QSize& size, const CanvasBackground& background, double resolution) {
    DocumentContent c;
    c.state.background = background;
    c.resolution = resolution;
    c.state.layers = LayerStack(size);
    c.state.current = c.state.layers.insert(c.state.layers.makeRaster(c.state.layers.nextLayerName()), kNoLayer, -1);
    return c;
}

}

void Document::setUndoSteps(int steps) {
    s_undoSteps = std::max(1, steps);
}

int Document::undoSteps() {
    return s_undoSteps;
}

void Document::setUndoPlace(AppOptions::UndoPlace place) {
    s_undoPlace = place;
}

AppOptions::UndoPlace Document::undoPlace() {
    return s_undoPlace;
}

void Document::setUndoDisk(std::shared_ptr<UndoDisk> disk) {
    s_undoDisk = std::move(disk);
}

std::shared_ptr<UndoDisk> Document::undoDisk() {
    return s_undoDisk;
}

void Document::catchUpUndoDisk() {
    if (s_undoDisk)
        s_undoDisk->catchUp();
}

Document::Document(const QSize& size, const CanvasBackground& background, double resolution, QObject* parent)
    : Document(blankContent(size, background, resolution), parent) {
    m_untitledNumber = ++s_untitledCounter;
}

Document::Document(const QSize& size, const QColor& paper, QObject* parent)
    : Document(size, CanvasBackground::fromPaper(paper), kDefaultResolution, parent) {}

Document::Document(DocumentContent content, QObject* parent)
    : QObject(parent),
      m_state(std::move(content.state)),
      m_projection(m_state.layers.size(), m_state.background),
      m_display(m_state.layers.size(), m_state.background) {
    m_state.resolution = content.resolution > 0 ? content.resolution : kDefaultResolution;
    if (!m_state.layers.find(m_state.current)) {
        const auto order = m_state.layers.displayOrder();
        m_state.current = order.empty() ? kNoLayer : order.front()->props.id;
    }
    if (content.view)
        m_view = *content.view;
    m_olderVideo = std::move(content.olderVideo);
    animation_ops::normalize(m_state);
    rebuildUnderlay();
    readAhead();
    m_undo.setUndoLimit(undoSteps());
    m_frameTimer = new QTimer(this);
    m_frameTimer->setInterval(kStrokeFrameMs);
    connect(m_frameTimer, &QTimer::timeout, this, &Document::captureStrokeFrame);
    connect(&m_undo, &QUndoStack::cleanChanged, this, [this](bool clean) { emit modifiedChanged(!clean); });
    connect(&m_undo, &QUndoStack::indexChanged, this, [this](int index) {
        const bool undone = index < m_undoIndex;
        m_undoIndex = index;
        if (!m_pushing) {
            canvas_idle::changed();
            recordStep(undone ? TimelapseStep::Kind::Undo : TimelapseStep::Kind::Redo);
        }
    });
    // A paused recording may end at another size (timelapse_file::read); its next step is whole, at this one.
    if (content.timelapse && !content.timelapse->isEmpty() && (content.timelapse->paused || content.timelapse->finalSize() == size())) {
        m_recorder = std::make_unique<TimelapseRecorder>(*content.timelapse);
        // The picture is the recording's last one, so nothing is dirty until something is drawn.
    }
}

Document::~Document() {
    m_readAhead.reset();  // its reader ended first: it tells this canvas of each frame it reads
    // The undo stack empties itself when it goes (and says so): by then there must be nothing left to record into.
    disconnect(&m_undo, nullptr, this, nullptr);
    m_recorder.reset();
    if (m_painting) {
        strokes_painting::ended();  // gone in the middle of a stroke: background work mustn't go on waiting for it
        canvas_idle::release();
    }
}

void Document::startRecording() {
    if (m_recorder)
        return;
    m_recorder = std::make_unique<TimelapseRecorder>(m_state.layers, m_state.background);
    syncFrameTimer();
    emit recordingChanged();
}

bool Document::isRecordingPaused() const {
    return m_recorder && m_recorder->isPaused();
}

void Document::setRecordingPaused(bool paused) {
    if (!m_recorder || m_recorder->isPaused() == paused)
        return;
    m_recorder->setPaused(paused);
    syncFrameTimer();
    emit recordingChanged();
}

void Document::deleteRecording() {
    if (!m_recorder)
        return;
    m_recorder.reset();
    syncFrameTimer();
    emit recordingChanged();
}

int Document::recordedSteps() const {
    return m_recorder ? m_recorder->stepCount() : 0;
}

std::int64_t Document::recordedPaintingMs() const {
    return m_recorder ? m_recorder->paintedMs() : 0;
}

std::int64_t Document::recordingStartedMs() const {
    return m_recorder ? m_recorder->startedMs() : 0;
}

std::int64_t Document::recordedBytes() const {
    return m_recorder ? m_recorder->byteSize() : 0;
}

std::shared_ptr<const Timelapse> Document::timelapse() const {
    return m_recorder ? std::make_shared<const Timelapse>(m_recorder->snapshot()) : nullptr;
}

void Document::syncFrameTimer() {
    const bool wanted = m_painting && m_recorder && !m_recorder->isPaused();
    if (wanted == m_frameTimer->isActive())
        return;
    if (wanted)
        m_frameTimer->start();
    else
        m_frameTimer->stop();
}

void Document::captureStrokeFrame() {
    if (!m_painting || m_strokeFramesHeld || !m_recorder || m_recorder->isPaused())
        return;
    // Zoomed out, a stroke shows as the view's reduced blocks and reaches the layer only at its end: its frames are those
    // blocks enlarged (softer than the canvas; the step ending the stroke stores it exactly).
    const TimelapseRecorder::TileImages over = m_projection.takeStrokeFrameTiles(shownLayers());
    m_recorder->record(TimelapseStep::Kind::Partial, m_projection.image(shownLayers()), over.empty() ? nullptr : &over);
}

void Document::dropStrokeFrames() {
    if (m_recorder)
        m_recorder->abandonStroke();
}

void Document::recordStep(TimelapseStep::Kind kind) {
    if (!m_recorder || m_recorder->isPaused())
        return;
    if (m_recorder->record(kind, m_projection.image(shownLayers())))
        emit recordingChanged();
}

// Pushes a finished step on the undo stack and records the picture it left (a merged step too: the picture changed).
void Document::pushUndo(QUndoCommand* command) {
    canvas_idle::changed();
    catchUpUndoDisk();
    m_pushing = true;
    m_undo.push(command);
    m_pushing = false;
    m_undoIndex = m_undo.index();
    keepUndoWithinMemory();
    recordStep(TimelapseStep::Kind::Edit);
}

// The step just pushed is always kept in RAM, so one step can still be undone at once. Past the budget the oldest steps in RAM
// go to disk, or with RAM only (or no disk to go to) are let go; Disk only sends every other step.
void Document::keepUndoWithinMemory() {
    const AppOptions::UndoPlace place = s_undoPlace;
    const bool toDisk = place != AppOptions::UndoPlace::RamOnly && s_undoDisk && s_undoDisk->isOpen();
    const bool diskOnly = toDisk && place == AppOptions::UndoPlace::DiskOnly;
    const std::int64_t allowed = stroke_memory::allowedBytes();
    if (allowed <= 0 && !diskOnly)
        return;  // the machine can't say: only the step limit holds
    const auto budget = diskOnly ? 0 : static_cast<std::int64_t>(static_cast<double>(allowed) * kUndoMemoryShare);
    std::vector<TileEditCommand*> held;
    std::int64_t bytes = 0;
    for (int i = 0; i + 1 < m_undo.count(); ++i)
        if (TileEditCommand* step = tileStep(i); step && step->inMemory()) {
            held.push_back(step);
            bytes += step->heldBytes();
        }
    if (const TileEditCommand* last = tileStep(m_undo.count() - 1); last && last->inMemory())
        bytes += last->heldBytes();
    bool freed = false;
    for (TileEditCommand* step : held) {
        if (bytes <= budget)
            break;
        bytes -= step->heldBytes();
        if (toDisk) {
            step->sendToDisk(s_undoDisk);
            continue;
        }
        letUndoGoThrough(step);  // older steps on disk, from before RAM only was chosen, go with it
        freed = true;
    }
    if (freed)
        stroke_memory::giveBackFreedSoon();
    if (toDisk)
        s_undoDisk->catchUp();  // the limit on what waits to be written
}

TileEditCommand* Document::tileStep(int index) const {
    return index >= 0 && index < m_undo.count() ? dynamic_cast<TileEditCommand*>(const_cast<QUndoCommand*>(m_undo.command(index)))
                                                : nullptr;
}

void Document::letUndoGoThrough(const QUndoCommand* step) {
    int through = -1;
    for (int i = 0; i < m_undo.count() && through < 0; ++i)
        if (m_undo.command(i) == step)
            through = i;
    for (int i = 0; i <= through; ++i)
        if (TileEditCommand* older = tileStep(i); older && !older->pixelsLetGo())
            older->letPixelsGo();
}

StepChanges Document::stepChanges(int index) const {
    const auto* step = dynamic_cast<const StateCommand*>(m_undo.command(index));
    return step ? step->changes() : StepChanges::Any;
}

// The edit straight under the Deselects on top, undone with them; else the one step on top. An edit whose pixels were let go isn't
// reached: the Deselect is undone alone, and undo stops there, as at any let-go step.
int Document::undoTarget() const {
    const int index = m_undo.index();
    int edit = index - 1;
    while (edit >= 0 && stepChanges(edit) == StepChanges::Deselect)
        --edit;
    if (edit < 0 || edit == index - 1 || stepChanges(edit) != StepChanges::Any)
        return index - 1;
    const TileEditCommand* step = tileStep(edit);
    return step && step->pixelsLetGo() ? index - 1 : edit;
}

// The mirror of undoTarget: an edit and the Deselects straight after it; any other step alone.
int Document::redoTarget() const {
    const int index = m_undo.index();
    int after = index + 1;
    if (stepChanges(index) != StepChanges::Any)
        return after;
    while (after < m_undo.count() && stepChanges(after) == StepChanges::Deselect)
        ++after;
    return after;
}

DocumentContent Document::content() const {
    return {m_state, m_state.resolution, m_view, timelapse(), std::nullopt};  // its older video was taken as the document was made
}

QString Document::displayName() const {
    if (!m_filePath.isEmpty())
        return QFileInfo(m_filePath).fileName();
    if (!m_sourceName.isEmpty())
        return m_sourceName;
    return QStringLiteral("Untitled-%1").arg(m_untitledNumber);
}

void Document::setFilePath(const QString& path) {
    m_filePath = path;
    emit displayNameChanged(displayName());
}

void Document::setSourceName(const QString& fileName) {
    m_sourceName = fileName;
    emit displayNameChanged(displayName());
}

void Document::markSaved(const QString& path, bool lostData) {
    m_lostData = lostData;
    m_undo.setClean();
    setFilePath(path);  // also refreshes the title, whether or not the clean state changed
}

QString Document::titleText() const {
    QString marks;
    if (isModified())
        marks += QLatin1Char('*');
    if (m_lostData)
        marks += QLatin1Char('!');
    return marks + displayName();
}

std::vector<LayerId> Document::frameLayers() const {
    return animation_ops::frameLayers(m_state);
}

int Document::frameLayerCount() const {
    int count = 0;
    const auto add = [&count](const auto& self, const LayerNode& n) -> void {
        ++count;
        for (const LayerNode& c : n.children)
            self(self, c);
    };
    for (const LayerId id : frameLayers())
        add(add, *m_state.layers.find(id));
    return count;
}

bool Document::inChosenFrame(LayerId id) const {
    return animation_ops::inChosenFrame(m_state, id);
}

void Document::setCurrentLayer(LayerId id) {
    const LayerNode* n = m_state.layers.find(id);
    if (id == m_state.current || !n)
        return;
    const bool wasMask = m_state.maskTarget;
    m_state.current = id;
    m_state.maskTarget = wasMask && n->mask && !n->isFolder();
    const int track = m_state.animation.currentTrack;
    animation_ops::followLayer(m_state, id);
    emit currentLayerChanged(id);
    if (m_state.animation.currentTrack != track)
        emit currentFrameChanged(m_state.animation.currentFrame());
    if (m_state.maskTarget != wasMask)
        emit maskTargetChanged(m_state.maskTarget);
}

void Document::setMaskTarget(bool mask) {
    const LayerNode* n = currentLayer();
    mask = mask && n && n->mask;
    if (mask == m_state.maskTarget || m_painting)
        return;
    m_state.maskTarget = mask;
    emit maskTargetChanged(mask);
}

// A step on disk is read back before the stack moves: one that can't be read is let go, with the steps under it, and undo is
// refused there as for any let-go step.
EditResult<> Document::undo() {
    if (m_painting)
        return EditResult<>::failure(EditError::StrokeInProgress);
    catchUpUndoDisk();
    const int to = undoTarget();
    if (TileEditCommand* step = tileStep(to)) {
        if (step->pixelsLetGo())
            return EditResult<>::failure(EditError::UndoLetGo);
        if (!step->bringBack(true)) {
            letUndoGoThrough(step);
            return EditResult<>::failure(EditError::UndoLetGo);
        }
    }
    if (to >= 0)
        m_undo.setIndex(to);  // one indexChanged, so one timelapse step, however many steps it passes
    return {};
}

// A step let go is refused too: the disk's limit can reach steps undone, above the current one.
EditResult<> Document::redo() {
    if (m_painting)
        return EditResult<>::failure(EditError::StrokeInProgress);
    catchUpUndoDisk();
    if (TileEditCommand* step = tileStep(m_undo.index()); step && (step->pixelsLetGo() || !step->bringBack(false))) {
        letUndoGoThrough(step);
        return EditResult<>::failure(EditError::UndoLetGo);
    }
    if (m_undo.canRedo())
        m_undo.setIndex(redoTarget());
    return {};
}

void Document::invalidate(const QRect& rect) {
    if (rect.isEmpty())
        return;
    m_projection.invalidate(rect);
    m_display.invalidate(rect);
    if (m_recorder)
        m_recorder->markChanged(rect);
    emit imageChanged(rect.intersected(this->rect()));
}

void Document::installState(DocumentState s) {
    const bool resized = s.layers.size() != m_state.layers.size();
    const QRect area = resized ? QRect() : changedArea(shownLayers(), s.layers);
    const QRect selectionArea = selectionChangedArea(m_state.selection, s.selection);
    const LayerId oldCurrent = m_state.current;
    const bool oldMaskTarget = m_state.maskTarget;
    const bool bgChanged = !(s.background == m_state.background);
    const bool newResolution = s.resolution != m_state.resolution;
    const bool turned = s.canvasTurns != m_state.canvasTurns;
    const auto playhead = [](const Animation& a) { return std::tuple(a.currentFrame(), a.beat, a.currentTrack); };
    const auto oldPlayhead = playhead(m_state.animation);
    s.animation.view = m_state.animation.view;  // the timeline's view is not part of an undo step
    // Nor are the composites' ids handed out: one undone is never another's, so a block copied before the undo can't play that one.
    s.animation.nextCompositeId = std::max(s.animation.nextCompositeId, m_state.animation.nextCompositeId);
    m_state = std::move(s);
    m_stylesPreview.reset();
    if (!m_state.layers.find(m_state.current)) {
        const auto order = m_state.layers.displayOrder();
        m_state.current = order.empty() ? kNoLayer : order.front()->props.id;
    }
    if (const LayerNode* n = m_state.layers.find(m_state.current); !n || !n->mask)
        m_state.maskTarget = false;
    if (resized) {
        m_projection = Projection(size(), m_state.background);
        m_display = Projection(size(), m_state.background);
        if (m_recorder)
            m_recorder->markResized(size());
        emit canvasResized(size());
        invalidate(rect());
        if (bgChanged)
            emit backgroundChanged();
    } else if (bgChanged) {
        m_projection.setBackground(m_state.background);
        m_display.setBackground(m_state.background);
        invalidate(rect());
        emit backgroundChanged();
    } else {
        invalidate(area);
    }
    rebuildUnderlay();
    readAhead();
    if (newResolution)
        emit resolutionChanged();
    if (turned)
        emit canvasTurned();
    emit layersChanged();
    emit animationChanged();
    if (playhead(m_state.animation) != oldPlayhead)
        emit currentFrameChanged(m_state.animation.currentFrame());
    if (!selectionArea.isEmpty())
        emit selectionChanged(selectionArea);
    if (m_state.current != oldCurrent)
        emit currentLayerChanged(m_state.current);
    if (m_state.maskTarget != oldMaskTarget)
        emit maskTargetChanged(m_state.maskTarget);
}

// What the read-ahead holds in memory, the most urgent first (frames-off-memory design, part 5): the frames of the beat the canvas
// shows, which a scrub or playback showing previews waits for; while playing, those of the next FrameReadAhead::kPlayAhead beats
// in play order; then each shown track's pictures near its picture there (FrameStore::kNearFrames, or as far as the onion skins
// reach where that is more), nearest first, so stepping to the next frame finds it read. Only with a frame store: without one every
// frame is in memory.
void Document::readAhead() {
    if (!FrameStore::shared()) {
        m_readAhead.reset();
        return;
    }
    if (!m_readAhead)
        m_readAhead = std::make_unique<FrameReadAhead>([this] {
            if (QCoreApplication::instance())  // without one (core tests), waitForReadAhead handles the arrivals
                QMetaObject::invokeMethod(this, &Document::framesArrived, Qt::QueuedConnection);
        });
    const Animation& a = m_state.animation;
    const int shown = shownBeat();
    std::vector<FrameHandle> wanted = animation_ops::handlesAt(m_state, shown);
    const auto add = [&wanted](const FrameHandle& h) {
        if (h && std::ranges::find(wanted, h) == wanted.end())
            wanted.push_back(h);
    };
    if (m_playing) {
        const int first = a.playFirst(), last = a.playLast();
        for (int ahead = 1, beat = shown; ahead <= FrameReadAhead::kPlayAhead; ++ahead) {
            beat = beat >= last ? (a.loop ? first : last) : beat + 1;
            for (const FrameHandle& h : animation_ops::handlesAt(m_state, beat))
                add(h);
        }
    }
    const int reach = std::max({FrameStore::kNearFrames, a.view.onionBefore, a.view.onionAfter});
    std::vector<std::vector<std::vector<animation_ops::ShownFrame>>> beside;  // each shown track's pictures before, then after
    for (const AnimationTrack& t : a.tracks)
        if (!t.hidden && t.hasFrames()) {
            beside.push_back(animation_ops::picturesBefore(a, t, shown, reach));
            beside.push_back(animation_ops::picturesAfter(a, t, shown, reach));
        }
    for (std::size_t d = 0; d < std::size_t(reach); ++d)
        for (const auto& pictures : beside)
            if (d < pictures.size())
                for (const animation_ops::ShownFrame& neighbour : pictures[d])
                    add(neighbour.frame->layers);
    m_readAhead->want(wanted);
}

void Document::waitForReadAhead() {
    if (m_readAhead)
        m_readAhead->waitUntilRead();
    framesArrived();
}

// A frame the read-ahead held arrived: where the canvas shows the beat from previews (a scrub, or playback ahead of the reads)
// and all its frames are in memory now, they take the previews' place (decided 2026-12-13).
void Document::framesArrived() {
    if (m_scrubBeat < 0 || !inMemoryAt(m_scrubBeat) || m_painting)
        return;
    const int beat = std::exchange(m_scrubBeat, -1);
    m_scrubPicture = QImage();
    (void)goToBeat(beat);
    m_display.invalidate(rect());
    emit imageChanged(rect());
    emit shownBeatChanged();
}

void Document::restoreState(const DocumentState& s) {
    installState(s);
}

template <typename Op> auto Document::apply(const QString& text, Op&& op, int mergeKey, LayerId mergeLayer, StepChanges changes) {
    using R = decltype(op(m_state));
    if (m_painting)
        return R::failure(EditError::StrokeInProgress);
    DocumentState next = m_state;
    R result = op(next);
    if (!result)
        return result;  // `next` may be half-modified; it is dropped
    // Whatever the edit is, it changes no copy of a composite's layers; and after normalize, that no layer it made joined one.
    if (!animation_ops::blocksUntouched(next))
        return R::failure(EditError::InComposite);
    animation_ops::normalize(next);
    if (!animation_ops::blocksUntouched(next))
        return R::failure(EditError::InComposite);
    canvas_idle::changed();  // before the frames it sealed reach the frame store, which waits for quiet
    animation_ops::sealStack(next);
    if (const std::optional<EditError> past = animation_ops::pastFileLimits(next.animation))
        return R::failure(*past);
    DocumentState before = m_state;
    installState(next);
    pushUndo(new StateCommand(this, std::move(before), std::move(next), text, mergeKey, mergeLayer, changes));
    return result;
}

template <typename Op> EditResult<> Document::applySelection(const QString& text, Op&& op, StepChanges changes, int mergeKey) {
    return apply(text, std::forward<Op>(op), mergeKey, kNoLayer, changes);
}

EditResult<> Document::setBackground(const CanvasBackground& background) {
    if (background == m_state.background)
        return EditResult<>::failure(EditError::NoChange);
    return apply(tr("Canvas Background"), [&](DocumentState& s) {
        s.background = background;
        return EditResult<>{};
    });
}

LayerId Document::reachLayer(LayerId id) {
    const AnimationTrack* t = m_state.animation.track();
    if (!t || t->hidden || t->frameCount() == 0 || t->showsAt(m_state.animation.beat))
        return id;
    (void)showCurrentTrack();
    return inChosenFrame(id) ? id : m_state.current;
}

bool Document::showCurrentTrack() {
    const AnimationTrack* t = m_state.animation.track();
    if (!t || t->hidden || t->frameCount() == 0 || t->showsAt(m_state.animation.beat))
        return false;
    return bool(goToCell(m_state.animation.currentTrack, t->frameCount() - 1));
}

EditResult<LayerId> Document::addLayer() {
    (void)showCurrentTrack();
    return apply(tr("New Layer"), addingLayer(framed([](DocumentState& s) { return layer_ops::addLayer(s); })));
}

EditResult<LayerId> Document::addFolder() {
    (void)reachLayer(kNoLayer);  // the current track shown first (reachLayer)
    return apply(tr("New Layer Folder"), addingLayer(framed([](DocumentState& s) { return layer_ops::addFolder(s); })));
}

EditResult<LayerId> Document::addFolderHolding(const std::vector<LayerId>& ids) {
    (void)reachLayer(kNoLayer);  // the current track shown first (reachLayer)
    return apply(tr("New Layer Folder"), addingLayer(framed([&ids](DocumentState& s) { return layer_ops::addFolderHolding(s, ids); })));
}

EditResult<LayerId> Document::duplicateLayer(LayerId id) {
    id = reachLayer(id);  // the current track's own, shown (reachLayer)
    return apply(tr("Duplicate Layer"), framed([id](DocumentState& s) { return layer_ops::duplicate(s, id); }));
}

EditResult<std::vector<LayerId>> Document::duplicateLayers(const std::vector<LayerId>& ids) {
    (void)reachLayer(kNoLayer);  // the current track shown first (reachLayer)
    return apply(tr("Duplicate Layers"), framed([&ids](DocumentState& s) { return layer_ops::duplicateLayers(s, ids); }));
}

EditResult<> Document::deleteLayer(LayerId id) {
    id = reachLayer(id);  // the current track's own, shown (reachLayer)
    return apply(tr("Delete Layer"), framed([id](DocumentState& s) { return layer_ops::remove(s, id); }));
}

EditResult<> Document::deleteLayers(const std::vector<LayerId>& ids) {
    (void)reachLayer(kNoLayer);  // the current track shown first (reachLayer)
    return apply(tr("Delete Layers"), framed([&ids](DocumentState& s) { return layer_ops::removeLayers(s, ids); }));
}

EditResult<LayerId> Document::mergeLayers(const std::vector<LayerId>& ids) {
    (void)reachLayer(kNoLayer);  // the current track shown first (reachLayer)
    return apply(tr("Merge Layers"), framed([&ids](DocumentState& s) { return layer_ops::mergeLayers(s, ids); }));
}

EditResult<> Document::mergeDown(LayerId id) {
    id = reachLayer(id);  // the current track's own, shown (reachLayer)
    return apply(tr("Merge Down"), framed([id](DocumentState& s) { return layer_ops::mergeDown(s, id); }));
}

EditResult<> Document::transferDown(LayerId id) {
    id = reachLayer(id);  // the current track's own, shown (reachLayer)
    return apply(tr("Move Painting to Layer Below"), framed([id](DocumentState& s) { return layer_ops::transferDown(s, id); }));
}

EditResult<LayerId> Document::mergeVisible() {
    (void)reachLayer(kNoLayer);  // the current track shown first (reachLayer)
    return apply(tr("Merge Visible Layers"), framed([](DocumentState& s) { return layer_ops::mergeVisible(s); }));
}

EditResult<LayerId> Document::flattenImage() {
    (void)reachLayer(kNoLayer);  // the current track shown first (reachLayer)
    return apply(tr("Flatten Image"), addingLayer(framed([](DocumentState& s) { return layer_ops::flatten(s); })));
}

EditResult<> Document::reverseCanvas(bool horizontal, const FrameProgress& progress) {
    return apply(horizontal ? tr("Flip Canvas Horizontal") : tr("Flip Canvas Vertical"), [&](DocumentState& s) {
        ++s.canvasTurns;
        return animation_ops::onEveryFrame(s, [horizontal](DocumentState& t) { return layer_ops::reverseCanvas(t, horizontal); }, progress);
    });
}

EditResult<> Document::trimCanvas(const FrameProgress& progress) {
    return apply(tr("Trim Canvas by Selection"), [&](DocumentState& s) {
        return animation_ops::onEveryFrame(s, [](DocumentState& t) { return layer_ops::trimCanvas(t); }, progress);
    });
}

EditResult<> Document::rotateCanvas(bool clockwise, const FrameProgress& progress) {
    return apply(clockwise ? tr("Rotate Canvas 90deg. CW") : tr("Rotate Canvas 90deg. CCW"), [&](DocumentState& s) {
        ++s.canvasTurns;
        return animation_ops::onEveryFrame(s, [clockwise](DocumentState& t) { return layer_ops::rotateCanvas(t, clockwise); }, progress);
    });
}

EditResult<> Document::resizeCanvas(const QSize& size, Qt::Alignment anchor, const FrameProgress& progress, const FrameFits& fits) {
    const QPoint offset = layer_ops::canvasOffset(this->size(), size, anchor);
    return apply(tr("Canvas Size"), [&](DocumentState& s) {
        return animation_ops::onEveryFrame(
            s,
            [&](DocumentState& t) {
                return fits && !fits(t) ? EditResult<>::failure(EditError::Cancelled) : layer_ops::resizeCanvas(t, size, offset);
            },
            progress);
    });
}

EditResult<> Document::scaleImage(const QSize& size, transform::ScaleFilter filter, std::optional<double> resolution,
                                  const FrameProgress& progress, const FrameFits& fits) {
    const double wanted =
        resolution ? std::clamp(*resolution, file_limits::kLeastResolution, file_limits::kMostResolution) : this->resolution();
    return apply(tr("Image Size"), [&](DocumentState& s) {
        const bool newResolution = std::exchange(s.resolution, wanted) != wanted;
        if (newResolution && size == s.layers.size())
            return EditResult<>{};
        return animation_ops::onEveryFrame(
            s,
            [&](DocumentState& t) {
                return fits && !fits(t) ? EditResult<>::failure(EditError::Cancelled) : layer_ops::scaleCanvas(t, size, filter);
            },
            progress);
    });
}

EditResult<> Document::clearFramesToOneLayer(const std::vector<animation_ops::FrameCell>& frames, const FrameProgress& progress) {
    return changeFrames(tr("Clear Frames"), frames, [](DocumentState& t) { return animation_ops::clearToOneLayer(t); }, progress);
}

EditResult<> Document::changeFrames(const QString& text, const std::vector<animation_ops::FrameCell>& frames,
                                    const std::function<EditResult<>(DocumentState&)>& op, const FrameProgress& progress) {
    return apply(text, [&](DocumentState& s) { return animation_ops::onFrames(s, frames, op, progress); });
}

EditResult<> Document::changeNamedLayers(const QString& text, const std::vector<animation_ops::FrameCell>& frames, const QString& name,
                                         const std::function<EditResult<>(DocumentState&, LayerId)>& op, const FrameProgress& progress) {
    const auto onNamed = [&](DocumentState& t) {
        bool changed = false;
        for (const LayerId id : animation_ops::layersNamed(t.layers, name)) {
            if (!t.layers.find(id))
                continue;  // gone with an earlier one of the name (Merge Layers)
            const EditResult<> done = op(t, id);
            if (!done && done.error() != EditError::NoChange)
                return done;
            changed = changed || done;
        }
        return changed ? EditResult<>{} : EditResult<>::failure(EditError::NoChange);
    };
    return changeFrames(text, frames, onNamed, progress);
}

EditResult<> Document::changeEachTrack(const QString& text, const std::vector<animation_ops::FrameCell>& cells,
                                       const std::function<EditResult<>(DocumentState&, std::vector<int>)>& op) {
    return apply(text, [&](DocumentState& s) { return animation_ops::onEachTrack(s, cells, op); });
}

EditResult<> Document::moveLayer(LayerId id, LayerId parent, int index) {
    id = reachLayer(id);  // the current track's own, shown (reachLayer)
    return apply(tr("Move Layer"), framed([=](DocumentState& s) { return layer_ops::move(s, id, parent, index); }));
}

EditResult<> Document::raiseLayer(LayerId id) {
    id = reachLayer(id);  // the current track's own, shown (reachLayer)
    return apply(tr("Move Layer"), framed([id](DocumentState& s) { return layer_ops::raise(s, id); }));
}

EditResult<> Document::lowerLayer(LayerId id) {
    id = reachLayer(id);  // the current track's own, shown (reachLayer)
    return apply(tr("Move Layer"), framed([id](DocumentState& s) { return layer_ops::lower(s, id); }));
}

EditResult<> Document::layerToFront(LayerId id) {
    id = reachLayer(id);  // the current track's own, shown (reachLayer)
    return apply(tr("Move Layer"), framed([id](DocumentState& s) { return layer_ops::toFront(s, id); }));
}

EditResult<> Document::layerToBack(LayerId id) {
    id = reachLayer(id);  // the current track's own, shown (reachLayer)
    return apply(tr("Move Layer"), framed([id](DocumentState& s) { return layer_ops::toBack(s, id); }));
}

EditResult<> Document::setLayerProps(LayerId id, const LayerProps& props, int mergeKey) {
    id = reachLayer(id);  // the current track's own, shown (reachLayer)
    return apply(tr("Layer Properties"), [&](DocumentState& s) { return layer_ops::setProps(s, id, props); }, mergeKey, id);
}

EditResult<LayerId> Document::addTextLayer(const TextContent& content) {
    (void)reachLayer(kNoLayer);  // the current track shown first (reachLayer)
    return apply(tr("New Text Layer"), addingLayer(framed([&](DocumentState& s) { return layer_ops::addTextLayer(s, content); })));
}

EditResult<> Document::setText(LayerId id, const TextContent& content, int mergeKey) {
    id = reachLayer(id);  // the current track's own, shown (reachLayer)
    return apply(tr("Edit Text"), [&](DocumentState& s) { return layer_ops::setText(s, id, content); }, mergeKey, id);
}

EditResult<> Document::rasterizeLayer(LayerId id) {
    id = reachLayer(id);  // the current track's own, shown (reachLayer)
    return apply(tr("Rasterize"), [id](DocumentState& s) { return layer_ops::rasterize(s, id); });
}

namespace {

EditResult<> lightEveryFrame(DocumentState& s, int angle, const Document::FrameProgress& progress) {
    s.globalLight = angle;
    return animation_ops::onEveryFrame(
        s,
        [&](DocumentState& t) {
            // A frame with nothing to change keeps its layers as they are; the canvas itself has changed all the same.
            const bool relit = layer_ops::relight(t.layers.root().children, angle);
            return relit || &t == &s ? EditResult<>{} : EditResult<>::failure(EditError::NoChange);
        },
        progress);
}

}

EditResult<> Document::pasteLayerStyles(const std::vector<LayerId>& ids, const LayerStylesRef& styles) {
    (void)reachLayer(kNoLayer);  // the current track shown first (reachLayer)
    return apply(tr("Paste Layer Styles"), [&](DocumentState& s) { return layer_ops::setStyles(s, ids, styles); });
}

EditResult<> Document::clearLayerStyles(const std::vector<LayerId>& ids) {
    (void)reachLayer(kNoLayer);  // the current track shown first (reachLayer)
    return apply(tr("Clear Layer Styles"), [&](DocumentState& s) { return layer_ops::setStyles(s, ids, {}); });
}

void Document::previewLayerStyles(const std::vector<LayerId>& ids, const LayerStyles& from, const LayerStyles& to, int light) {
    DocumentState next = m_state;  // the tiles are shared
    next.globalLight = LayerStyles::wholeTurns(light);
    layer_ops::relight(next.layers.root().children, next.globalLight);
    if (const EditResult<> given = layer_ops::giveChangedStyles(next, ids, from, to); !given && given.error() != EditError::NoChange)
        return;
    const QRect area = changedArea(shownLayers(), next.layers);
    m_stylesPreview = std::move(next.layers);
    canvas_idle::changed();  // the Navigator and the thumbnails wait until the values rest
    invalidate(area);
}

void Document::endStylesPreview() {
    if (!m_stylesPreview)
        return;
    const LayerStack shown = *std::exchange(m_stylesPreview, std::nullopt);
    invalidate(changedArea(shown, m_state.layers));
}

EditResult<> Document::applyLayerStyles(const std::vector<LayerId>& ids, const LayerStyles& from, const LayerStyles& to, int light,
                                        const FrameProgress& progress) {
    (void)reachLayer(kNoLayer);  // the current track shown first (reachLayer)
    light = LayerStyles::wholeTurns(light);
    return apply(tr("Layer Styles"), [&](DocumentState& s) -> EditResult<> {
        const bool turned = light != s.globalLight;
        if (turned)
            if (const EditResult<> lit = lightEveryFrame(s, light, progress); !lit)
                return lit;
        const EditResult<> styled = layer_ops::giveChangedStyles(s, ids, from, to);
        return !styled && turned && styled.error() == EditError::NoChange ? EditResult<>{} : styled;
    });
}

EditResult<> Document::setGlobalLight(int angle, const FrameProgress& progress) {
    angle = LayerStyles::wholeTurns(angle);
    if (angle == m_state.globalLight)
        return EditResult<>::failure(EditError::NoChange);
    return apply(tr("Global Light"), [&](DocumentState& s) { return lightEveryFrame(s, angle, progress); });
}

EditResult<> Document::clearLayers(const std::vector<LayerId>& ids) {
    (void)reachLayer(kNoLayer);  // the current track shown first (reachLayer)
    return apply(tr("Clear Layers"), [&ids](DocumentState& s) { return layer_ops::clearLayers(s, ids); });
}

EditResult<> Document::clearLayer(LayerId id) {
    id = reachLayer(id);  // the current track's own, shown (reachLayer)
    return apply(tr("Clear Layer"), [id](DocumentState& s) {
        return s.maskTarget && id == s.current ? layer_ops::clearMask(s, id) : layer_ops::clear(s, id);
    });
}

EditResult<> Document::fillLayer(LayerId id, const QColor& color) {
    id = reachLayer(id);  // the current track's own, shown (reachLayer)
    return apply(tr("Fill"), [&](DocumentState& s) {
        return s.maskTarget && id == s.current ? layer_ops::fillMask(s, id, color) : layer_ops::fill(s, id, color);
    });
}

EditResult<> Document::fillArea(LayerId id, const QColor& color, const SelectionMask& area, bool behind) {
    id = reachLayer(id);  // the current track's own, shown (reachLayer)
    if (area.isEmpty())
        return EditResult<>::failure(EditError::NoChange);
    return apply(tr("Bucket"), [&](DocumentState& s) {
        if (behind && !(s.maskTarget && id == s.current))
            return layer_ops::fillBehind(s, id, color, area);
        std::optional<SelectionMask> kept = std::exchange(s.selection, area);
        EditResult<> filled = s.maskTarget && id == s.current ? layer_ops::fillMask(s, id, color) : layer_ops::fill(s, id, color);
        s.selection = std::move(kept);
        return filled;
    });
}

EditResult<> Document::addLayerMask(LayerId id) {
    id = reachLayer(id);  // the current track's own, shown (reachLayer)
    return apply(tr("New Layer Mask"), [id](DocumentState& s) { return layer_ops::addMask(s, id); });
}

EditResult<> Document::applyLayerMask(LayerId id) {
    id = reachLayer(id);  // the current track's own, shown (reachLayer)
    return apply(tr("Apply Layer Mask"), [id](DocumentState& s) { return layer_ops::applyMask(s, id); });
}

EditResult<> Document::deleteLayerMask(LayerId id) {
    id = reachLayer(id);  // the current track's own, shown (reachLayer)
    return apply(tr("Delete Layer Mask"), [id](DocumentState& s) { return layer_ops::removeMask(s, id); });
}

EditResult<SelectionMask> Document::layerMask(LayerId id) const {
    const LayerNode* n = m_state.layers.find(id);
    if (!n)
        return EditResult<SelectionMask>::failure(EditError::NoSuchLayer);
    if (!n->mask)
        return EditResult<SelectionMask>::failure(EditError::NoLayerMask);
    return *n->mask;
}

EditResult<> Document::pasteLayerMask(LayerId id, const SelectionMask& mask) {
    id = reachLayer(id);  // the current track's own, shown (reachLayer)
    return apply(tr("Paste Layer Mask"), [&](DocumentState& s) { return layer_ops::pasteMask(s, id, mask); });
}

namespace {

QString selectionText(selection::CombineMode mode) {
    switch (mode) {
    case selection::CombineMode::Add: return Document::tr("Add to Selection");
    case selection::CombineMode::Subtract: return Document::tr("Subtract from Selection");
    case selection::CombineMode::Intersect: return Document::tr("Intersect Selection");
    case selection::CombineMode::Replace: break;
    }
    return Document::tr("Select");
}

}

EditResult<> Document::selectAll() {
    return applySelection(tr("Select All"), [](DocumentState& s) { return selection_edits::selectAll(s); });
}

EditResult<> Document::deselect() {
    return applySelection(tr("Deselect"), [](DocumentState& s) { return selection_edits::deselect(s); }, StepChanges::Deselect);
}

EditResult<> Document::invertSelection() {
    return applySelection(tr("Invert Selection"), [](DocumentState& s) { return selection_edits::invert(s); });
}

EditResult<> Document::setSelection(SelectionMask shape, selection::CombineMode mode, const QString& undoText, int mergeKey) {
    return applySelection(
        undoText.isEmpty() ? selectionText(mode) : undoText, [&](DocumentState& s) { return selection_edits::set(s, shape, mode); },
        StepChanges::Selection, mergeKey);
}

EditResult<> Document::dilateSelection(int pixels) {
    return applySelection(tr("Grow Selection"), [pixels](DocumentState& s) { return selection_edits::dilate(s, pixels); });
}

EditResult<> Document::erodeSelection(int pixels) {
    return applySelection(tr("Shrink Selection"), [pixels](DocumentState& s) { return selection_edits::erode(s, pixels); });
}

EditResult<> Document::selectionFromLayer(LayerId id, selection::CombineMode mode) {
    return applySelection(tr("Select Layer Region"), [=](DocumentState& s) { return selection_edits::fromLayer(s, id, mode); });
}

EditResult<> Document::selectionFromMask(LayerId id, selection::CombineMode mode) {
    return applySelection(tr("Select Layer Region"), [=](DocumentState& s) { return selection_edits::fromMask(s, id, mode); });
}

TiledImage Document::mergedImage() const {
    std::vector<const LayerNode*> top;
    for (const LayerNode& n : m_state.layers.root().children)
        top.push_back(&n);
    return Compositor::flatten(top, size());
}

QRect Document::transformBounds(LayerId id) const {
    return transform_edits::transformBounds(m_state, id);
}

EditResult<> Document::transformLayer(LayerId id, const transform::Quad& destination, transform::Interpolation interpolation,
                                      double perspective) {
    id = reachLayer(id);  // the current track's own, shown (reachLayer)
    return apply(transform_edits::onMask(m_state, id) ? tr("Transform Layer Mask") : tr("Transform Layer"),
                 [&](DocumentState& s) { return transform_edits::transformLayer(s, id, destination, interpolation, perspective); });
}

EditResult<> Document::warpLayer(LayerId id, const transform::Warp& warp, transform::Interpolation interpolation) {
    id = reachLayer(id);  // the current track's own, shown (reachLayer)
    return apply(transform_edits::onMask(m_state, id) ? tr("Transform Layer Mask") : tr("Transform Layer"),
                 [&](DocumentState& s) { return transform_edits::warpLayer(s, id, warp, interpolation); });
}

EditResult<> Document::moveLayers(const std::vector<LayerId>& ids, LayerId parent, int index) {
    (void)reachLayer(kNoLayer);  // the current track shown first (reachLayer)
    return apply(tr("Move Layers"), framed([&](DocumentState& s) { return layer_ops::moveLayers(s, ids, parent, index); }));
}

EditResult<> Document::moveLayersExactly(const std::vector<LayerId>& ids, const QPoint& offset) {
    (void)reachLayer(kNoLayer);  // the current track shown first (reachLayer)
    return apply(tr("Move Layer Pixels"), [&](DocumentState& s) { return transform_edits::moveLayersExactly(s, ids, offset); });
}

EditResult<> Document::moveLayerExactly(LayerId id, transform::Turn turn, const QPoint& offset) {
    id = reachLayer(id);  // the current track's own, shown (reachLayer)
    QString text = transform_edits::onMask(m_state, id) ? tr("Move Layer Mask") : tr("Move Layer Pixels");
    switch (turn) {
    case transform::Turn::FlipHorizontal: text = tr("Flip Horizontal"); break;
    case transform::Turn::FlipVertical: text = tr("Flip Vertical"); break;
    case transform::Turn::Clockwise: text = tr("Rotate 90° CW"); break;
    case transform::Turn::CounterClockwise: text = tr("Rotate 90° CCW"); break;
    case transform::Turn::Rotate180: text = tr("Rotate 180°"); break;
    case transform::Turn::None: break;
    }
    return apply(text, [&](DocumentState& s) { return transform_edits::moveLayerExactly(s, id, turn, offset); });
}

namespace {

// A layer's picture for other programs: a whole one as its styles show it, a selected part its paint alone.
std::optional<ClipboardImage> pictureOf(const LayerNode& n, const SelectionMask* area) {
    if (area || !n.props.styles.shows())
        return clipboard::copy(n.pixels, area);
    LayerNode shown = n;
    shown.props.visible = true;
    shown.props.opacity = 100;
    shown.props.mode = BlendMode::Normal;
    return clipboard::copy(Compositor::flatten({&shown}, n.pixels.size()), nullptr);
}

}

EditResult<ClipboardImage> Document::copy(LayerId id) const {
    using R = EditResult<ClipboardImage>;
    const LayerNode* n = m_state.layers.find(id);
    if (!n)
        return R::failure(EditError::NoSuchLayer);
    if (n->isFolder())
        return R::failure(EditError::NotARasterLayer);
    const SelectionMask* area = m_state.selection ? &*m_state.selection : nullptr;
    auto picture = pictureOf(*n, area);
    if (!picture)
        return R::failure(EditError::NoChange);
    return withLayer(std::move(*picture), *n, area);
}

EditResult<ClipboardImage> Document::copyBounds(LayerId id) const {
    using R = EditResult<ClipboardImage>;
    if (!m_state.selection)
        return R::failure(EditError::NoChange);
    const QRect bounds = m_state.selection->bounds(true);
    return copyWith(id, selection::rectangle(size(), QRectF(bounds), false));
}

EditResult<ClipboardImage> Document::copyWith(LayerId id, const SelectionMask& area) const {
    using R = EditResult<ClipboardImage>;
    const LayerNode* n = m_state.layers.find(id);
    if (!n)
        return R::failure(EditError::NoSuchLayer);
    if (n->isFolder())
        return R::failure(EditError::NotARasterLayer);
    auto picture = clipboard::copy(n->pixels, &area);
    if (!picture)
        return R::failure(EditError::NoChange);
    return withLayer(std::move(*picture), *n, &area);
}

ClipboardImage Document::withLayer(ClipboardImage picture, const LayerNode& layer, const SelectionMask* area) const {
    picture.layers = {clipboard::copyLayer(layer, area)};
    picture.canvas = size();
    return picture;
}

EditResult<ClipboardImage> Document::cut(LayerId id) {
    id = reachLayer(id);  // the current track's own, shown (reachLayer)
    return apply(tr("Cut"), [&](DocumentState& s) -> EditResult<ClipboardImage> {
        using R = EditResult<ClipboardImage>;
        const LayerNode* n = s.layers.find(id);
        if (!n)
            return R::failure(EditError::NoSuchLayer);
        if (n->isFolder())
            return R::failure(EditError::NotARasterLayer);
        if (n->isText())
            return R::failure(EditError::NotForThisLayer);
        const SelectionMask* area = s.selection ? &*s.selection : nullptr;
        auto picture = pictureOf(*n, area);
        if (!picture)
            return R::failure(EditError::NoChange);
        ClipboardImage clip = withLayer(std::move(*picture), *n, area);
        if (const auto cleared = layer_ops::clear(s, id); !cleared)
            return R::failure(cleared.error());
        return clip;
    });
}

EditResult<ClipboardImage> Document::copyLayers(const std::vector<LayerId>& ids) const {
    using R = EditResult<ClipboardImage>;
    const SelectionMask* area = m_state.selection ? &*m_state.selection : nullptr;
    ClipboardImage clip;
    for (const LayerId id : layer_ops::topMost(m_state.layers, ids))
        clip.layers.push_back(clipboard::copyLayer(*m_state.layers.find(id), area));
    if (std::ranges::none_of(clip.layers, clipboard::holdsPixels))
        return R::failure(EditError::NoChange);
    std::vector<const LayerNode*> order;
    order.reserve(clip.layers.size());
    for (const LayerNode& n : clip.layers)
        order.push_back(&n);
    if (auto picture = clipboard::copy(Compositor::flatten(order, size()), nullptr))
        clip = ClipboardImage{std::move(picture->image), picture->offset, std::move(picture->onWhite), std::move(clip.layers), {}};
    clip.canvas = size();
    return clip;
}

EditResult<LayerId> Document::paste(const ClipboardImage& picture, bool keepSelection) {
    if (!picture.layers.empty()) {
        const auto pasted = pasteLayers(picture, keepSelection);
        return pasted ? EditResult<LayerId>(pasted.value().back()) : EditResult<LayerId>::failure(pasted.error());
    }
    (void)reachLayer(kNoLayer);  // the current track shown first (reachLayer)
    const auto pastePicture = [&](DocumentState& s) -> EditResult<LayerId> {
        if (picture.isNull())
            return EditResult<LayerId>::failure(EditError::NoChange);
        const auto added = layer_ops::addLayer(s);
        s.layers.find(added.value())->pixels = clipboard::toPixels(picture, s.layers.size());
        if (!keepSelection)
            s.selection.reset();
        return added;
    };
    return apply(tr("Paste"), addingLayer(pastePicture));
}

EditResult<std::vector<LayerId>> Document::pasteLayers(const ClipboardImage& picture, bool keepSelection) {
    if (picture.layers.empty()) {
        const auto pasted = paste(picture, keepSelection);
        return pasted ? EditResult<std::vector<LayerId>>(std::vector<LayerId>{pasted.value()})
                      : EditResult<std::vector<LayerId>>::failure(pasted.error());
    }
    (void)reachLayer(kNoLayer);  // the current track shown first (reachLayer)
    const auto pasteCopied = [&](DocumentState& s) {
        auto pasted = layer_ops::pasteLayers(s, picture.layers, picture.canvas);
        if (pasted && !keepSelection)
            s.selection.reset();
        return pasted;
    };
    return apply(tr("Paste"), addingLayer(pasteCopied));
}

EditResult<LayerId> Document::addImageLayer(TiledImage pixels, const QString& name) {
    (void)reachLayer(kNoLayer);  // the current track shown first (reachLayer)
    if (pixels.size() != size())
        return EditResult<LayerId>::failure(EditError::SizeMismatch);
    const auto importLayer = [&](DocumentState& s) -> EditResult<LayerId> {
        const auto added = layer_ops::addLayer(s);
        LayerNode* node = s.layers.find(added.value());
        node->pixels = std::move(pixels);
        if (!name.isEmpty())
            node->props.name = name;
        return added;
    };
    return apply(tr("Import Layer"), addingLayer(importLayer));
}

// Whether the layer is one of a locked track's (by its top-level layer).
bool Document::trackLocked(LayerId id) const {
    for (const LayerNode& top : m_state.layers.root().children) {
        const auto holds = [id](const auto& self, const LayerNode& n) -> bool {
            return n.props.id == id || std::any_of(n.children.begin(), n.children.end(), [&](const LayerNode& c) { return self(self, c); });
        };
        if (holds(holds, top))
            return m_state.animation.lockedLayer(top.props.id);
    }
    return false;
}

bool Document::onBlock(LayerId id) const {
    const AnimationTrack* current = m_state.animation.track();
    if (current && current->onBlock())
        return true;
    return std::ranges::any_of(m_state.animation.tracks, [&](const AnimationTrack& t) {
        return t.onBlock() && std::ranges::any_of(t.layers, [&](LayerId top) {
                   const LayerNode* n = m_state.layers.find(top);
                   const auto holds = [id](const auto& self, const LayerNode& node) -> bool {
                       return node.props.id == id || std::ranges::any_of(node.children, [&](const LayerNode& c) { return self(self, c); });
                   };
                   return n && holds(holds, *n);
               });
    });
}

EditResult<TiledImage*> Document::paintTarget(LayerId id) {
    id = reachLayer(id);  // the current track's own, shown (reachLayer)
    if (onBlock(id))
        return EditResult<TiledImage*>::failure(EditError::InComposite);
    LayerNode* n = m_state.layers.find(id);
    if (!n)
        return EditResult<TiledImage*>::failure(EditError::NoSuchLayer);
    if (n->isFolder())
        return EditResult<TiledImage*>::failure(EditError::NotARasterLayer);
    if (n->isText())
        return EditResult<TiledImage*>::failure(EditError::NotForThisLayer);
    if (n->props.locked)
        return EditResult<TiledImage*>::failure(EditError::LayerLocked);
    if (!n->props.visible)
        return EditResult<TiledImage*>::failure(EditError::LayerHidden);
    if (trackLocked(id))
        return EditResult<TiledImage*>::failure(EditError::TrackLocked);
    return &n->pixels;
}

void Document::setPainting(bool painting) {
    if (painting == m_painting)
        return;
    m_painting = painting;
    if (painting) {
        strokes_painting::began();
        canvas_idle::hold();
    } else {
        strokes_painting::ended();
        canvas_idle::release();  // the previews wait for quiet after the stroke, not only for its end
    }
    if (painting && m_recorder)
        m_recorder->beginStroke();
    syncFrameTimer();
    emit paintingChanged(painting);
}

void Document::showStrokeBlocks(LayerId layer, int level, std::unordered_map<TileCoord, std::vector<float>, TileCoordHash> blocks,
                                const QRect& area) {
    m_projection.setStrokeBlocks(layer, level, std::move(blocks), styles::reachOf(m_state.layers, layer));
    emit imageChanged(styles::reached(m_state.layers, layer, area).intersected(rect()));
}

void Document::notifyPixelsChanged(LayerId id, const QRect& rect) {
    m_projection.dropStrokeBlocks(id, rect);
    invalidate(styles::reached(m_state.layers, id, rect));
    emit layerPixelsChanged(id);
}

void Document::commitPixelEdit(LayerId id, const TileMap& before, const QString& text) {
    const LayerNode* n = m_state.layers.find(id);
    if (!n || before.empty())
        return;
    TileMap after;
    for (const auto& [coord, tile] : before)
        after[coord] = n->pixels.tileShared(coord.x, coord.y);
    pushUndo(new TileEditCommand(this, id, before, std::move(after), text));
}

EditResult<TiledImage*> Document::maskPaintTarget(LayerId id) {
    using R = EditResult<TiledImage*>;
    if (onBlock(id))
        return R::failure(EditError::InComposite);
    const LayerNode* n = m_state.layers.find(id);
    if (!n)
        return R::failure(EditError::NoSuchLayer);
    if (!n->mask)
        return R::failure(EditError::NoLayerMask);
    if (n->props.locked)
        return R::failure(EditError::LayerLocked);
    if (!n->props.visible)
        return R::failure(EditError::LayerHidden);
    if (!n->props.maskEnabled)
        return R::failure(EditError::MaskDisabled);
    m_maskBefore = m_state;
    TiledImage picture(size());
    TilePtr full;
    for (const auto& [coord, maskTile] : n->mask->tiles()) {
        if (SelectionMask::isFull(maskTile.get())) {
            if (!full) {
                auto t = std::make_shared<Tile>();
                std::fill(std::begin(t->px), std::end(t->px), Channel(kChannelOne));
                full = std::move(t);
            }
            picture.setTile(coord.x, coord.y, full);
            continue;
        }
        Tile* t = picture.writableTile(coord.x, coord.y);
        for (std::size_t i = 0; i < std::size_t(SelectionTile::kValues); ++i)
            for (std::size_t c = 0; c < 4; ++c)
                t->px[i * 4 + c] = Channel(maskTile->v[i]);
    }
    m_maskPicture = std::move(picture);
    return &*m_maskPicture;
}

void Document::notifyMaskPainted(LayerId id, const QRect& rect) {
    LayerNode* n = m_state.layers.find(id);
    if (!n || !n->mask || !m_maskPicture || rect.isEmpty())
        return;
    const QRect area = rect.intersected(this->rect());
    std::array<std::uint16_t, Tile::kSize> row{};
    for (int y = area.top(); y <= area.bottom(); ++y) {
        for (int x0 = area.left(); x0 <= area.right(); x0 += Tile::kSize - x0 % Tile::kSize) {
            const int n0 = std::min(area.right() + 1, x0 - x0 % Tile::kSize + Tile::kSize) - x0;
            const Tile* t = m_maskPicture->tile(x0 / Tile::kSize, y / Tile::kSize);
            for (int i = 0; i < n0; ++i)
                row[std::size_t(i)] = t ? t->at((x0 + i) % Tile::kSize, y % Tile::kSize)[0] : 0;
            n->mask->writeRow(y, x0, n0, row.data());
        }
    }
    invalidate(styles::reached(m_state.layers, id, area));
    emit layerPixelsChanged(id);
}

void Document::endMaskPaint(LayerId id, bool keep, const QString& text) {
    m_maskPicture.reset();
    LayerNode* n = m_state.layers.find(id);
    if (!n || !n->mask)
        return;
    n->mask->squeeze();
    if (!keep) {
        dropStrokeFrames();
        installState(std::exchange(m_maskBefore, {}));
        return;
    }
    if (const LayerNode* before = m_maskBefore.layers.find(id); before && before->mask && *before->mask == *n->mask) {
        m_maskBefore = {};
        return;
    }
    pushUndo(new StateCommand(this, std::exchange(m_maskBefore, {}), m_state, text, 0, kNoLayer));
}

bool Document::restoreHidden(LayerId id, const TileMap& tiles) {
    const auto find = [id](const auto& self, std::vector<LayerNode>& nodes) -> LayerNode* {
        for (LayerNode& n : nodes) {
            if (n.props.id == id)
                return &n;
            if (LayerNode* inside = self(self, n.children))
                return inside;
        }
        return nullptr;
    };
    for (AnimationTrack& track : m_state.animation.tracks) {
        if (!track.hidden)
            continue;
        for (AnimationFrame& f : track.frames) {
            if (!f.layers || !f.layers->holds(id))
                continue;
            FrameNodes nodes = *f.layers->read();  // the handle is shared with the undo steps: patched as a copy
            LayerNode* n = find(find, nodes);
            for (const auto& [coord, tile] : tiles)
                n->pixels.setTile(coord.x, coord.y, tile);
            f.layers = FrameLayers::make(std::move(nodes));
            return true;
        }
    }
    return false;
}

void Document::restoreTiles(LayerId id, const TileMap& tiles) {
    if (!m_state.layers.find(id)) {
        // Painted inside a composite, or on the timeline with one open since: that one is opened first.
        (void)movePlayhead([id](DocumentState& s) { return animation_ops::openTimelineOf(s, id); });
        // Painted on another frame: undo and redo go back to it. On a hidden track's frame the pixels change where they are.
        if (restoreHidden(id, tiles)) {
            emit animationChanged();
            return;
        }
        const Animation& a = m_state.animation;
        for (int t = 0; t < a.trackCount(); ++t) {
            const AnimationTrack& track = a.tracks[static_cast<std::size_t>(t)];
            for (int f = 0; f < track.frameCount(); ++f) {
                if (const FrameHandle& held = track.frames[static_cast<std::size_t>(f)].layers; held && held->holds(id)) {
                    (void)goToCell(t, f);
                    break;
                }
            }
        }
    }
    LayerNode* n = m_state.layers.find(id);
    if (!n)
        return;
    QRect area;
    for (const auto& [coord, tile] : tiles) {
        n->pixels.setTile(coord.x, coord.y, tile);
        area |= coord.pixelRect();
    }
    invalidate(styles::reached(m_state.layers, id, area));
    emit layerPixelsChanged(id);
}

const QImage& Document::displayImage(const QRect& area) {
    if (!m_scrubPicture.isNull())
        return m_scrubPicture;
    return layersDisplayImage(area);
}

LayerStack Document::displayLayers() const {
    if (!m_stylesPreview)
        return animation_ops::displayStack(m_state, m_onions);
    DocumentState shown = m_state;
    shown.layers = *m_stylesPreview;
    return animation_ops::displayStack(shown, m_onions);
}

const QImage& Document::layersDisplayImage(const QRect& area) {
    if (m_onions.empty() && !m_fadedTracks)
        return m_projection.image(shownLayers(), area);
    return m_display.image(displayLayers(), area);
}

namespace {

// What a node shows: its settings, its tiles (by address: tiles are shared until painted) and its children's.
quint64 nodeKey(quint64 h, const LayerNode& n) {
    const auto mix = [&h](quint64 v) { h = (h ^ v) * 0x100000001b3ULL; };
    mix(n.props.id.value());
    mix(quint64(n.props.opacity) << 8 | quint64(n.props.visible) << 1 | quint64(n.props.clipping));
    mix(quint64(n.props.mode));
    if (n.props.styles)
        mix(reinterpret_cast<quintptr>(&*n.props.styles));  // shared until changed, as the tiles are
    for (const auto& [coord, tile] : n.pixels.tiles())
        mix(reinterpret_cast<quintptr>(tile.get()) ^ (quint64(quint32(coord.x)) << 32 | quint32(coord.y)));
    for (const LayerNode& c : n.children)
        h = nodeKey(h, c);
    return h;
}

}

void Document::rebuildUnderlay() {
    const bool had = hasUnderlay();
    const quint64 before = m_underlayKey;
    m_onions = m_playing ? std::vector<LayerNode>{} : animation_ops::onionSkins(m_state);
    const std::vector<AnimationTrack>& tracks = m_state.animation.tracks;
    m_fadedTracks = std::ranges::any_of(tracks, [](const AnimationTrack& t) { return !t.hidden && t.faded(); });
    // The whole canvas is composited again only when the onion skins or a track's opacity changed (not on every edit of the
    // frames): an opacity changes no layer, so nothing else would mark the canvas for it.
    m_underlayKey = 0xcbf29ce484222325ULL;
    for (const LayerNode& n : m_onions)
        m_underlayKey = nodeKey(m_underlayKey, n);
    for (const AnimationTrack& t : tracks)
        m_underlayKey = (m_underlayKey ^ (quint64(quint32(t.id)) << 32 | quint32(t.opacity))) * 0x100000001b3ULL;
    if ((hasUnderlay() || had) && (m_underlayKey != before || hasUnderlay() != had)) {
        m_display.invalidate(rect());
        emit imageChanged(rect());
    }
    if (!hasUnderlay())
        m_display.release();
}

void Document::setPlaying(bool playing) {
    if (playing == m_playing)
        return;
    m_playing = playing;
    rebuildUnderlay();
    readAhead();
}

void Document::setTimelineView(const TimelineView& view) {
    if (view == m_state.animation.view)
        return;
    m_state.animation.view = view;
    rebuildUnderlay();
    emit animationChanged();
}

template <typename Op> EditResult<> Document::movePlayhead(Op&& op) {
    if (m_painting)
        return EditResult<>::failure(EditError::StrokeInProgress);
    DocumentState next = m_state;
    if (auto done = op(next); !done)
        return done;
    installState(std::move(next));
    return {};
}

EditResult<> Document::goToFrame(int frame) {
    return movePlayhead([=](DocumentState& s) { return animation_ops::goTo(s, frame); });
}

EditResult<> Document::goToBeat(int beat) {
    return movePlayhead([=](DocumentState& s) { return animation_ops::goToBeat(s, beat); });
}

EditResult<> Document::goToCell(int track, int frame) {
    return movePlayhead([=](DocumentState& s) { return animation_ops::goToCell(s, track, frame); });
}

EditResult<> Document::scrubTo(int beat) {
    if (m_painting)
        return EditResult<>::failure(EditError::StrokeInProgress);
    beat = std::max(0, beat);
    if (inMemoryAt(beat)) {
        const bool showed = m_scrubBeat >= 0;
        m_scrubBeat = -1;
        m_scrubPicture = QImage();
        const EditResult<> moved = goToBeat(beat);
        if (showed) {
            m_display.invalidate(rect());
            emit imageChanged(rect());
            emit shownBeatChanged();
        }
        return moved;
    }
    if (beat == m_scrubBeat)
        return EditResult<>::failure(EditError::NoChange);
    m_scrubBeat = beat;
    m_scrubPicture = previewPicture(beat);
    readAhead();  // its frames first: they replace the previews as they arrive
    emit imageChanged(rect());
    emit shownBeatChanged();
    return {};
}

void Document::endScrub() {
    if (m_scrubBeat < 0)
        return;
    const int beat = std::exchange(m_scrubBeat, -1);
    m_scrubPicture = QImage();
    (void)goToBeat(beat);
    m_display.invalidate(rect());
    emit imageChanged(rect());
    emit shownBeatChanged();
}

// Whether every shown track's frame at `beat` is in memory: in the stack, or kept by the frame store or someone using it.
bool Document::inMemoryAt(int beat) const {
    return std::ranges::all_of(animation_ops::handlesAt(m_state, beat), [](const FrameHandle& h) { return h->inMemory(); });
}

namespace {

// A frame without waiting for the disk: its layers flattened where they are in memory, else its preview, smaller than the canvas and
// null before it is made.
QImage quickPicture(const FrameLayers& frame, const QSize& canvas) {
    if (!frame.inMemory())
        return frame.previewImage();
    const FrameLease held = frame.read();
    std::vector<const LayerNode*> nodes;
    for (const LayerNode& n : *held)
        nodes.push_back(&n);
    return Compositor::flatten(nodes, canvas).toImage();
}

// The frames a track's block shows, at the opacity `p` has, the track's: over each other first where that fades them, so they don't
// show through one another.
void drawBlockPreview(QPainter& p, const QRect& canvas, const std::vector<animation_ops::ShownFrame>& shown) {
    const double whole = p.opacity();
    const auto draw = [&](QPainter& to, double opacity) {
        for (const animation_ops::ShownFrame& s : shown) {
            to.setOpacity(opacity * s.opacity / AnimationTrack::kFullOpacity);
            if (s.frame->layers)
                to.drawImage(canvas, quickPicture(*s.frame->layers, canvas.size()));
        }
    };
    if (whole >= 1.0 || shown.size() < 2) {
        draw(p, whole);
        return;
    }
    QImage together(canvas.size(), QImage::Format_RGBA8888_Premultiplied);
    together.fill(Qt::transparent);
    {
        QPainter over(&together);
        over.setRenderHint(QPainter::SmoothPixmapTransform);
        draw(over, 1.0);
    }
    p.drawImage(0, 0, together);
}

}

// What the canvas shows at `beat`, from each shown track's frame there, the lowest first: its layers where they are in memory,
// else its preview drawn at the canvas's size. A frame without either yet shows nothing. Each track is flattened on its own, so
// a blend mode over the tracks below shows as Normal until the frames are read (research, design part 3); on a block, each frame it
// shows.
QImage Document::previewPicture(int beat) const {
    QImage out(size(), QImage::Format_RGBA8888_Premultiplied);
    Compositor::renderDisplay(LayerStack(size()), rect(), m_state.background, &out);
    QPainter p(&out);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    const Animation& a = m_state.animation;
    for (int i = 0; i < a.trackCount(); ++i) {
        const AnimationTrack& t = a.tracks[static_cast<std::size_t>(i)];
        if (t.hidden || !t.hasFrames() || !t.showsAt(beat))
            continue;
        const int frame = t.frameAtBeat(beat);
        p.setOpacity(double(t.opacity) / AnimationTrack::kFullOpacity);  // over the tracks below, the frame's own preview as it is
        if (t.frames[static_cast<std::size_t>(frame)].isBlock()) {
            drawBlockPreview(p, rect(), animation_ops::shownAt(a, t, beat));
        } else if (frame == t.current) {
            const animation_ops::OwnLayers own = animation_ops::ownLayers(m_state, i, frame);
            p.drawImage(0, 0, Compositor::flatten(own.nodes, size()).toImage());
        } else if (const FrameHandle& handle = t.frames[static_cast<std::size_t>(frame)].layers) {
            p.drawImage(rect(), quickPicture(*handle, size()));
        }
    }
    return out;
}

EditResult<int> Document::addTrack() {
    return apply(tr("New Track"), [](DocumentState& s) { return animation_ops::addTrack(s); });
}

EditResult<int> Document::duplicateTrack(int track) {
    return apply(tr("Duplicate Track"), [=](DocumentState& s) { return animation_ops::duplicateTrack(s, track); });
}

EditResult<> Document::setPlayRange(int start, int end) {
    return apply(tr("Play Range"), [=](DocumentState& s) { return animation_ops::setPlayRange(s, start, end); });
}

EditResult<> Document::deleteTrack(int track) {
    return apply(tr("Delete Track"), [=](DocumentState& s) { return animation_ops::deleteTrack(s, track); });
}

EditResult<> Document::deleteTracks(const std::vector<int>& tracks) {
    return apply(tr("Delete Tracks"), [&](DocumentState& s) { return animation_ops::deleteTracks(s, tracks); });
}

EditResult<> Document::setTrackLabel(int track, int label) {
    return apply(tr("Track Colour"), [=](DocumentState& s) { return animation_ops::setTrackLabel(s, track, label); });
}

EditResult<> Document::setTrackColour(int track, QRgb colour) {
    return apply(tr("Track Colour"), [=](DocumentState& s) { return animation_ops::setTrackColour(s, track, colour); });
}

EditResult<> Document::clearTrack(int track) {
    return apply(tr("Clear Track"), [=](DocumentState& s) { return animation_ops::clearTrack(s, track); });
}

EditResult<> Document::renameTrack(int track, const QString& name) {
    return apply(tr("Rename Track"), [&](DocumentState& s) { return animation_ops::renameTrack(s, track, name); });
}

EditResult<> Document::moveTrack(int track, int to) {
    return apply(tr("Move Track"), [=](DocumentState& s) { return animation_ops::moveTrack(s, track, to); });
}

EditResult<> Document::setTrackHidden(int track, bool hidden) {
    return apply(hidden ? tr("Hide Track") : tr("Show Track"),
                 [=](DocumentState& s) { return animation_ops::setTrackHidden(s, track, hidden); });
}

EditResult<> Document::setTrackLocked(int track, bool locked) {
    return apply(locked ? tr("Lock Track") : tr("Unlock Track"),
                 [=](DocumentState& s) { return animation_ops::setTrackLocked(s, track, locked); });
}

EditResult<> Document::clearFrames(const std::vector<int>& frames) {
    return apply(tr("Clear Frames"), [&](DocumentState& s) { return animation_ops::clearFrames(s, frames); });
}

EditResult<> Document::setSoundMuted(int id, bool muted) {
    return apply(muted ? tr("Mute Sound") : tr("Unmute Sound"),
                 [=](DocumentState& s) { return animation_ops::setSoundMuted(s, id, muted); });
}

EditResult<int> Document::newFrame() {
    return apply(tr("New Frame"), [](DocumentState& s) { return animation_ops::newFrame(s); });
}

EditResult<int> Document::addFrames(int count) {
    return apply(tr("Add Frames"), [count](DocumentState& s) {
        EditResult<int> added = EditResult<int>::failure(EditError::NoChange);
        for (int i = 0; i < count; ++i)
            if (added = animation_ops::newFrame(s); !added)
                break;
        return added;
    });
}

EditResult<int> Document::duplicateFrames(const std::vector<int>& frames) {
    return apply(tr("Duplicate Frame"), [&](DocumentState& s) { return animation_ops::duplicateFrames(s, frames); });
}

EditResult<> Document::repeatFrames(const std::vector<animation_ops::FrameCell>& cells, int times) {
    return apply(tr("Repeat Frames"), [&](DocumentState& s) { return animation_ops::repeatFrames(s, cells, times); });
}

EditResult<> Document::deleteFrames(const std::vector<int>& frames) {
    return apply(tr("Delete Frame"), [&](DocumentState& s) { return animation_ops::deleteFrames(s, frames); });
}

animation_ops::CopiedFrames Document::copyFrames(const std::vector<int>& frames) const {
    animation_ops::CopiedFrames copied = animation_ops::copiedFrames(m_state, frames);
    copied.document = m_serial;
    return copied;
}

EditResult<int> Document::pasteFrames(const animation_ops::CopiedFrames& frames, int after) {
    const bool sameCanvas = frames.document == m_serial;
    return apply(tr("Paste Frames"), [&](DocumentState& s) { return animation_ops::pasteFrames(s, frames, after, sameCanvas); });
}

EditResult<> Document::keepOnlyCurrentFrame() {
    return apply(tr("Keep Only This Frame"), [](DocumentState& s) { return animation_ops::keepOnly(s); });
}

EditResult<> Document::openComposite(int id, int beat) {
    return movePlayhead([=](DocumentState& s) { return animation_ops::openComposite(s, id, beat); });
}

EditResult<> Document::closeComposite() {
    return movePlayhead([](DocumentState& s) { return animation_ops::closeComposite(s); });
}

EditResult<int> Document::makeComposite(const std::vector<animation_ops::FrameCell>& cells, const QString& name) {
    return apply(tr("To Composite"), [&](DocumentState& s) { return animation_ops::makeComposite(s, cells, name); });
}

EditResult<int> Document::newComposite() {
    return apply(tr("New Composite"), [](DocumentState& s) { return animation_ops::newComposite(s); });
}

EditResult<int> Document::placeComposite(int id, int track, int at) {
    return apply(tr("Place Composite"), [=](DocumentState& s) { return animation_ops::placeComposite(s, id, track, at); });
}

EditResult<int> Document::placeComposites(const std::vector<int>& ids, int track, int at) {
    return apply(ids.size() == 1 ? tr("Place Composite") : tr("Place Composites"),
                 [&](DocumentState& s) { return animation_ops::placeComposites(s, ids, track, at); });
}

EditResult<int> Document::pasteCompositesAt(const animation_ops::CopiedComposites& copied, int track, int at) {
    return apply(tr("Paste Composites"), [&](DocumentState& s) -> EditResult<int> {
        animation_ops::ensureFrames(s);  // a picture's drawing becomes the frame they follow
        std::vector<int> ids;
        for (const CompositeHandle& c : copied.composites) {
            if (copied.document == m_serial && s.animation.composite(c->id)) {
                ids.push_back(c->id);
                continue;
            }
            const EditResult<int> added = animation_ops::adoptComposite(s, *c, copied.canvas);
            if (!added)
                return added;
            ids.push_back(added.value());
        }
        return animation_ops::placeComposites(s, ids, track, at);
    });
}

EditResult<> Document::repeatComposite(int track, int block, int times) {
    return apply(tr("Repeat Composite"), [=](DocumentState& s) { return animation_ops::repeatComposite(s, track, block, times); });
}

EditResult<> Document::breakApart(int track, int block) {
    return apply(tr("Break Apart"), [=](DocumentState& s) { return animation_ops::breakApart(s, track, block); });
}

EditResult<> Document::renameComposite(int id, const QString& name) {
    return apply(tr("Rename Composite"), [&](DocumentState& s) { return animation_ops::renameComposite(s, id, name); });
}

EditResult<> Document::labelComposites(const std::vector<int>& ids, int label) {
    return apply(tr("Composite Colour"), [&](DocumentState& s) { return animation_ops::labelComposites(s, ids, label); });
}

EditResult<> Document::colourComposites(const std::vector<int>& ids, QRgb colour) {
    return apply(tr("Composite Colour"), [&](DocumentState& s) { return animation_ops::colourComposites(s, ids, colour); });
}

animation_ops::CopiedComposites Document::copyComposites(const std::vector<int>& ids) const {
    animation_ops::CopiedComposites copied = animation_ops::copiedComposites(m_state, ids);
    copied.document = m_serial;
    return copied;
}

EditResult<> Document::deleteComposites(const std::vector<int>& ids) {
    return apply(tr("Delete Composites"), [&](DocumentState& s) { return animation_ops::deleteComposites(s, ids); });
}

EditResult<std::vector<int>> Document::duplicateComposites(const std::vector<int>& ids) {
    return apply(tr("Duplicate Composites"),
                 [&](DocumentState& s) { return animation_ops::pasteComposites(s, animation_ops::copiedComposites(s, ids)); });
}

EditResult<std::vector<int>> Document::pasteComposites(const animation_ops::CopiedComposites& copied) {
    return apply(tr("Paste Composites"), [&](DocumentState& s) { return animation_ops::pasteComposites(s, copied); });
}

EditResult<> Document::changeHold(const std::vector<int>& frames, int delta) {
    return apply(delta > 0 ? tr("Hold More") : tr("Hold Less"),
                 [&](DocumentState& s) { return animation_ops::changeHold(s, frames, delta); });
}

EditResult<> Document::setFrameHold(int frame, int hold, int mergeKey) {
    return apply(tr("Hold"), [=](DocumentState& s) { return animation_ops::setHold(s, frame, hold); }, mergeKey);
}

EditResult<> Document::setFramesHold(const std::vector<int>& frames, int hold) {
    return apply(tr("Hold"), [&](DocumentState& s) { return animation_ops::setHolds(s, frames, hold); });
}

EditResult<> Document::setHoldAlways(int frame, bool always) {
    return apply(tr("Hold Always"), [=](DocumentState& s) { return animation_ops::setHoldAlways(s, frame, always); });
}

EditResult<> Document::moveFrames(const std::vector<int>& frames, int to) {
    return apply(tr("Move Frames"), [&](DocumentState& s) { return animation_ops::moveFrames(s, frames, to); });
}

EditResult<> Document::moveFrameGroups(const std::vector<animation_ops::FrameMove>& moves, int mergeKey) {
    return apply(tr("Move Frames"), [&](DocumentState& s) { return animation_ops::moveFrameGroups(s, moves); }, mergeKey);
}

EditResult<> Document::moveFramesToTrack(const std::vector<animation_ops::FrameMove>& from, int track, int to, int mergeKey) {
    return apply(tr("Move Frames"), [&](DocumentState& s) { return animation_ops::moveFramesToTrack(s, from, track, to); }, mergeKey);
}

EditResult<> Document::setPlayback(double fps, bool loop) {
    return apply(tr("Timeline Settings"), [=](DocumentState& s) { return animation_ops::setPlayback(s, fps, loop); });
}

EditResult<int> Document::addSound(SoundClip clip) {
    return apply(tr("Add Sound"), [&](DocumentState& s) { return animation_ops::addSound(s, clip); });
}

EditResult<> Document::moveSound(int id, int startBeat, int track, int mergeKey) {
    return apply(tr("Move Sound"), [=](DocumentState& s) { return animation_ops::moveSound(s, id, startBeat, track); }, mergeKey);
}

EditResult<> Document::trimSound(int id, int startBeat, double trimStart, double trimEnd, int mergeKey) {
    return apply(
        tr("Trim Sound"), [=](DocumentState& s) { return animation_ops::trimSound(s, id, startBeat, trimStart, trimEnd); }, mergeKey);
}

EditResult<> Document::removeSound(int id) {
    return apply(tr("Remove Sound"), [=](DocumentState& s) { return animation_ops::removeSound(s, id); });
}

EditResult<> Document::placeSounds(const std::vector<animation_ops::SoundPlace>& places, int mergeKey) {
    return apply(tr("Move Sounds"), [places](DocumentState& s) { return animation_ops::placeSounds(s, places); }, mergeKey);
}

EditResult<> Document::removeSounds(const std::vector<int>& ids) {
    return apply(ids.size() == 1 ? tr("Remove Sound") : tr("Remove Sounds"),
                 [ids](DocumentState& s) { return animation_ops::removeSounds(s, ids); });
}

void Document::putOlderPictures(const OlderVideo& older, const std::function<QImage(int)>& picture,
                                const animation_ops::FrameProgress& progress) {
    DocumentState next = m_state;
    animation_ops::putOlderPictures(next, older, picture, progress);
    animation_ops::normalize(next);
    installState(std::move(next));
}

EditResult<int> Document::addPictureTrack(const animation_ops::PictureTrack& spec, const std::function<QImage(int)>& picture,
                                         const FrameProgress& progress) {
    return apply(tr("Add Video"), [&](DocumentState& s) { return animation_ops::addPictureTrack(s, spec, picture, progress); });
}

EditResult<> Document::setTrackVolume(int track, int volume, int mergeKey) {
    return apply(tr("Track Volume"), [=](DocumentState& s) { return animation_ops::setTrackVolume(s, track, volume); }, mergeKey);
}

EditResult<> Document::setTrackOpacity(int track, int opacity, int mergeKey) {
    return apply(tr("Track Opacity"), [=](DocumentState& s) { return animation_ops::setTrackOpacity(s, track, opacity); }, mergeKey);
}

LayerStack Document::frameStack(int frame) const {
    return animation_ops::frameStack(m_state, frame);
}

QImage Document::framePicture(int frame) const {
    QImage out(size(), QImage::Format_RGBA8888_Premultiplied);
    Compositor::renderDisplay(frameStack(frame), rect(), m_state.background, &out);
    return out;
}

QImage Document::cellThumbnail(int track, int frame, int height) const {
    return cellThumbnailMaker(track, frame, height)();
}

std::function<QImage()> Document::compositeThumbnailMaker(const CompositeHandle& composite, int beat, int height) const {
    return [composite, beat, height, canvas = size(), paper = m_state.background.paperColor()] {
        std::vector<LayerNode> shown = animation_ops::shownLayers(animation_ops::shownInside(*composite, beat));
        std::erase_if(shown, [](const LayerNode& n) { return !n.props.visible; });
        return layerThumbnails(shown, canvas, thumbnailSide(canvas, height), height, paper);
    };
}

std::function<QImage()> Document::cellThumbnailMaker(int track, int frame, int height) const {
    const QSize canvas = size();
    const int maxSide = thumbnailSide(canvas, height);
    // A frame away from the playhead is made from its preview where it has one, else read on the thread that makes the
    // thumbnail, so the window never waits for the frame store to read one back.
    const Animation& a = m_state.animation;
    FrameHandle away;
    if (track >= 0 && track < a.trackCount()) {
        const AnimationTrack& t = a.tracks[static_cast<std::size_t>(track)];
        if (frame >= 0 && frame < t.frameCount()) {
            // A block's is its composite's first picture, wherever the playhead is in it: the same for every repeat.
            if (const CompositeHandle composite = a.composite(t.frames[static_cast<std::size_t>(frame)].composite))
                return compositeThumbnailMaker(composite, 0, height);
            if (frame != t.current)
                away = t.frames[static_cast<std::size_t>(frame)].layers;
        }
    }
    std::vector<LayerNode> nodes;
    const auto take = [](std::vector<LayerNode>& out, const LayerNode& n) {
        if (n.props.visible)
            out.push_back(n);
    };
    if (!away)
        for (const LayerNode* n : animation_ops::ownLayers(m_state, track, frame))
            take(nodes, *n);  // copies sharing the tiles: they keep them in memory while the thumbnail is made
    return [nodes = std::move(nodes), away, take, canvas, maxSide, height, paper = m_state.background.paperColor()] {
        if (!away)
            return layerThumbnails(nodes, canvas, maxSide, height, paper);
        if (const QImage preview = away->previewImage(); !preview.isNull())
            return previewThumbnail(preview, canvas, maxSide, paper);
        std::vector<LayerNode> held;
        for (const FrameLease lease = away->read(); const LayerNode& n : *lease)
            take(held, n);
        return layerThumbnails(held, canvas, maxSide, height, paper);
    };
}

}
