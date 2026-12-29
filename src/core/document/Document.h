#pragma once

#include "core/animation/AnimationOps.h"
#include "core/animation/Composites.h"
#include "core/document/DocumentContent.h"
#include "core/document/DocumentState.h"
#include "core/document/EditError.h"
#include "core/document/Projection.h"
#include "core/document/Clipboard.h"
#include "core/options/AppOptions.h"
#include "core/selection/SelectionOps.h"
#include "core/transform/Resample.h"
#include "core/transform/Warp.h"
#include "core/view/ViewState.h"

#include <QImage>
#include <QObject>
#include <QSize>
#include <QString>
#include <QUndoStack>

#include <functional>
#include <memory>
#include <optional>

namespace doodlebold {

class TimelapseRecorder;
class Document;

// What an undo step changes: anything (an edit), the selection alone (Select, Grow, Nudge Selection…), or the selection away
// (Deselect), which undo and redo pass over to reach the edit next to it (Document::undo).
enum class StepChanges {
    Any,
    Selection,
    Deselect
};
class TileEditCommand;
class UndoDisk;
class FrameReadAhead;

// One open canvas. Document is the coordinator, not the place for rules: layer operations live in LayerOps, compositing in
// Compositor/Projection, brushes in core/brush. It applies an operation to a copy of its state, installs the result,
// invalidates what changed, records one undo step and emits signals.
class Document : public QObject {
    Q_OBJECT
public:
    static constexpr int kUndoLimit = AppOptions::kDefaultUndoSteps;
    // The share of the memory Doodlebold may use (Options › Performance › Memory) that the undo history's pixels may keep, past
    // which the oldest steps' pixels are let go. Each stroke keeps a copy of every 64 × 64 tile it changes (32 KiB each), so a
    // 1000 px brush painting over paint keeps 25 to 60 MB a step (47 MB measured on 2000 × 1500): the default 25 steps keep up
    // to 1.5 GB, and the most, 1000, up to 60 GB. A quarter caps it at about 3.4 GB on a 16 GB machine (about 13.7 GB allowed) and
    // 1.7 GB on an 8 GB one: the default stays under both, so it bites with more steps set or on a smaller machine (0.75 GB on
    // 4 GB). Half was tried on paper and doesn't bite before 100 steps on 16 GB.
    // Where the undo steps go past it is the user's (Options › Performance › Undo, setUndoPlace): let go with RAM only; written to
    // disk with Automatic, kept within the disk limit (AppOptions::kDefaultUndoDiskGB). The steps waiting to be written keep
    // their RAM until they are, and may take up to this share again (MainWindow sets UndoDisk's limit for them): a disk that
    // can't keep up costs steps, never a stroke waiting.
    static constexpr double kUndoMemoryShare = 0.25;
    // The undo depth of canvases made or opened from now on: Options > Performance > Undo history. A canvas keeps the
    // depth it was made with, since its history can't be cut short.
    static void setUndoSteps(int steps);
    static int undoSteps();
    // Where the undo steps of every canvas keep their pixels, from the next step pushed (AppOptions::UndoPlace), and the store
    // of those kept on disk. Without a store that's open, every canvas keeps them as RAM only does; RAM only is also where the
    // core starts (the options' own default is Automatic). Steps already on disk stay readable whatever is chosen later.
    static void setUndoPlace(AppOptions::UndoPlace place);
    static AppOptions::UndoPlace undoPlace();
    static void setUndoDisk(std::shared_ptr<UndoDisk> disk);
    static std::shared_ptr<UndoDisk> undoDisk();

    // A new canvas has background and one empty layer, "Layer1". resolution (ppi) is only recorded (exports write it).
    Document(const QSize& size, const CanvasBackground& background, double resolution, QObject* parent = nullptr);
    Document(const QSize& size, const QColor& paper, QObject* parent = nullptr);
    // A document from file content (no undo history); a current layer not in the tree is replaced by the first layer. A
    // recording in the content is continued.
    explicit Document(DocumentContent content, QObject* parent = nullptr);
    ~Document() override;

    DocumentContent content() const;

    QSize size() const { return m_state.layers.size(); }
    QRect rect() const { return QRect(QPoint(0, 0), size()); }
    const CanvasBackground& background() const { return m_state.background; }
    double resolution() const { return m_state.resolution; }
    EditResult<> setBackground(const CanvasBackground& background);

    const LayerStack& layers() const { return m_state.layers; }
    LayerId currentLayerId() const { return m_state.current; }
    const LayerNode* currentLayer() const { return m_state.layers.find(m_state.current); }
    const LayerNode* layer(LayerId id) const { return m_state.layers.find(id); }
    // The layers the Layers panel lists: the chosen frame's top-level ones (animation_ops::frameLayers); how many layers and
    // folders they hold, at every depth; and whether a layer is one of them or inside one.
    std::vector<LayerId> frameLayers() const;
    int frameLayerCount() const;
    bool inChosenFrame(LayerId id) const;
    void setCurrentLayer(LayerId id);
    // Whether the current layer's mask is the editing target (the red frame round the mask thumbnail): painting, Erase, Fill
    // and the panel's Delete act on the mask. Not an undo step. A layer without a mask is always its own target; selecting
    // another layer keeps the mask as target if it has one (the last part chosen is remembered), except for folders.
    bool maskTarget() const { return m_state.maskTarget; }
    void setMaskTarget(bool mask);

    const QImage& projection() { return m_projection.image(shownLayers()); }
    // What the canvas shows: the projection, or with an animation's onion skins under the current frame's own layers, a second
    // composite with them in; or a scrub's previews (scrubTo). Only for showing: picking a colour or anything a tool reads uses projection().
    // A valid `area` brings only its tiles up to date (Projection::image).
    const QImage& displayImage(const QRect& area = QRect());
    // The tree the canvas shows, and its composite, without a scrub's previews: the layers, with the onion skins and the faded
    // tracks while there are any (animation_ops::displayStack). A Transform or Move session composites its own copy of the tree,
    // so its preview keeps them (TransformSession). underlayKey() changes whenever the onion skins or a track's opacity do.
    LayerStack displayLayers() const;
    const QImage& layersDisplayImage(const QRect& area = QRect());
    quint64 underlayKey() const { return m_underlayKey; }
    // The display for a view zoomed out by 2^level, when nothing underlays the layers (Projection::reducedImage).
    const QImage& reducedDisplayImage(int level, const QRect& area = QRect()) {
        return m_projection.reducedImage(shownLayers(), level, area);
    }
    // A running stroke's picture of its layer at a zoomed-out view's scale (Projection::setStrokeBlocks), shown over `area`
    // while the layer waits for the stroke's end; cleared when it ends.
    void showStrokeBlocks(LayerId layer, int level, std::unordered_map<TileCoord, std::vector<float>, TileCoordHash> blocks,
                          const QRect& area);
    void clearStrokeBlocks() { m_projection.clearStrokeBlocks(); }
    // Whether the canvas shows more than its layers composited as they are: onion skins, a scrub's previews, or a faded track
    // (AnimationTrack::kFullOpacity), which composites its layers in a folder of their own.
    bool hasUnderlay() const { return !m_onions.empty() || !m_scrubPicture.isNull() || m_fadedTracks; }

    QUndoStack* undoStack() { return &m_undo; }
    // Undo/redo, refused while a stroke runs (the brush is painting into the current tree). Undo passes over the Deselects
    // straight above an edit and undoes them with it, so select, paint, deselect, undo leaves the selection and no paint (decided
    // 2026-12-18: Deselect alone is passed over). A Deselect over a selection change, over nothing, or over an edit whose pixels
    // were let go is undone alone; every other selection change is too. Redo is the mirror: an edit and the Deselects straight
    // after it.
    EditResult<> undo();
    EditResult<> redo();
    ViewState& view() { return m_view; }
    const ViewState& view() const { return m_view; }

    QString displayName() const;  // file name if saved, else the name of the file it was imported from, else "Untitled-N"
    QString filePath() const { return m_filePath; }
    void setFilePath(const QString& path);
    // The file an image or layered file was opened from. It names the document until it is saved, but is not a place to save to
    // (File → Save asks for an .doodle file instead of overwriting a picture).
    void setSourceName(const QString& fileName);
    bool isModified() const { return !m_undo.isClean(); }
    // After a successful save: the document lives in path, is no longer modified, and lostData says whether the format keeps
    // less than Doodlebold knows (the "!" marker).
    void markSaved(const QString& path, bool lostData);
    bool lostData() const { return m_lostData; }
    QString titleText() const;

    // Timelapse recording. Once started, every finished step that changes the composited picture (each undo step pushed, undo
    // and redo) stores the changed tiles, and while a stroke is drawn a frame every tenth of a second does the same
    // (captureStrokeFrame, a timer that runs only during a stroke); see TimelapseRecorder.
    bool isRecording() const { return m_recorder != nullptr; }
    void startRecording();
    bool isRecordingPaused() const;
    void setRecordingPaused(bool paused);
    void deleteRecording();
    int recordedSteps() const;
    std::int64_t recordedPaintingMs() const;
    std::int64_t recordingStartedMs() const;  // when it began, ms since the epoch; 0: not known
    std::int64_t recordedBytes() const;
    std::shared_ptr<const Timelapse> timelapse() const;
    void recordStep(TimelapseStep::Kind kind);
    static constexpr int kStrokeFrameMs = 100;
    void captureStrokeFrame();
    void dropStrokeFrames();
    // While a stroke's layer shows something other than its paint, no frame of it is recorded.
    void holdStrokeFrames(bool held) { m_strokeFramesHeld = held; }

    // The animation (AnimationOps.h). Tracks, frames, holds and sound clips are undo steps; moving
    // the playhead, choosing a track and the timeline's view (onion skins) are not. The frame methods act on the current track.
    const Animation& animation() const { return m_state.animation; }
    int frameCount() const { return m_state.animation.frameCount(); }
    int currentFrame() const { return m_state.animation.currentFrame(); }
    int currentTrack() const { return m_state.animation.currentTrack; }
    int beat() const { return m_state.animation.beat; }
    EditResult<> goToFrame(int frame);
    EditResult<> goToBeat(int beat);
    EditResult<> goToCell(int track, int frame);
    // When the current track has ended at the playhead (AnimationTrack::showsAt), the playhead goes back to its last frame, so
    // what is painted, or a layer added, shows. Before a stroke and New Layer; true if the playhead moved. No frame is made.
    bool showCurrentTrack();
    // Every edit of layers or pixels goes through this first, so none reaches another track's layer: when the current track has
    // ended at the playhead, the playhead goes back to its last frame (showCurrentTrack), and `id`, if it isn't the track's (the
    // current layer stood in from another track while this one showed nothing), becomes the track's own current layer. Returns
    // `id` otherwise.
    LayerId reachLayer(LayerId id);
    // The playhead dragged along the ruler. A beat whose frames are all in memory is gone to at once (goToBeat); one with a frame
    // the frame store let go of shows from the frames' previews (FrameLayers::previewImage), its track over the lower ones,
    // until endScrub() goes to it and reads them. Not undo steps.
    EditResult<> scrubTo(int beat);
    void endScrub();
    int shownBeat() const { return m_scrubBeat >= 0 ? m_scrubBeat : beat(); }  // the beat the canvas shows
    EditResult<int> newFrame();
    // `count` empty frames after the current one, as many New Frames, in one undo step; the last of them is the current frame.
    EditResult<int> addFrames(int count);
    EditResult<int> duplicateFrames(const std::vector<int>& frames);
    EditResult<> repeatFrames(const std::vector<animation_ops::FrameCell>& cells, int times);
    EditResult<> deleteFrames(const std::vector<int>& frames);
    // Ctrl+C and Ctrl+V in the timeline (animation_ops::copiedFrames, pasteFrames): copying is no undo step, pasting is one.
    // Blocks pasted in the canvas they were copied from go on playing its composites; in another, those are pasted with them.
    animation_ops::CopiedFrames copyFrames(const std::vector<int>& frames) const;
    EditResult<int> pasteFrames(const animation_ops::CopiedFrames& frames, int after);
    EditResult<> keepOnlyCurrentFrame();

    // Composites (Composites.h). Opening and closing one are no undo steps; undo and redo go back to the timeline, or the composite,
    // an edit was made in. Every frame, track and layer command works on the one that is open.
    // Whether painting on the layer would be painting on a block: on a copy of its composite's layers, or with the current track on
    // one that shows no layer there.
    bool onBlock(LayerId id) const;
    int openCompositeId() const { return m_state.animation.openComposite(); }  // 0: none
    EditResult<> openComposite(int id, int beat = 0);
    EditResult<> closeComposite();
    EditResult<int> makeComposite(const std::vector<animation_ops::FrameCell>& cells, const QString& name = {});
    EditResult<int> newComposite();
    EditResult<int> placeComposite(int id, int track, int at);
    // Several, one after another from there, in one undo step (animation_ops::placeComposites). Copied ones, on a track: the canvas's
    // own when they are from it and still there, else pasted into it first.
    EditResult<int> placeComposites(const std::vector<int>& ids, int track, int at);
    EditResult<int> pasteCompositesAt(const animation_ops::CopiedComposites& copied, int track, int at);
    EditResult<> repeatComposite(int track, int block, int times);
    EditResult<> breakApart(int track, int block);
    EditResult<> renameComposite(int id, const QString& name);
    EditResult<> labelComposites(const std::vector<int>& ids, int label);
    EditResult<> colourComposites(const std::vector<int>& ids, QRgb colour);
    EditResult<> deleteComposites(const std::vector<int>& ids);
    EditResult<std::vector<int>> duplicateComposites(const std::vector<int>& ids);
    animation_ops::CopiedComposites copyComposites(const std::vector<int>& ids) const;
    EditResult<std::vector<int>> pasteComposites(const animation_ops::CopiedComposites& copied);
    EditResult<> changeHold(const std::vector<int>& frames, int delta);
    // Consecutive calls with the same non-zero mergeKey are one undo step (dragging a frame's right edge).
    EditResult<> setFrameHold(int frame, int hold, int mergeKey = 0);
    EditResult<> setFramesHold(const std::vector<int>& frames, int hold);
    EditResult<> setHoldAlways(int frame, bool always);  // the current track's last frame (animation_ops::setHoldAlways)
    EditResult<> moveFrames(const std::vector<int>& frames, int to);
    // Frames of several tracks at once; with the same non-zero mergeKey as the clips moved in the same drag, one undo step.
    EditResult<> moveFrameGroups(const std::vector<animation_ops::FrameMove>& moves, int mergeKey = 0);
    EditResult<> moveFramesToTrack(const std::vector<animation_ops::FrameMove>& from, int track, int to, int mergeKey = 0);
    EditResult<int> addTrack();
    EditResult<int> duplicateTrack(int track);
    EditResult<> setPlayRange(int start, int end);
    EditResult<> deleteTrack(int track);
    EditResult<> deleteTracks(const std::vector<int>& tracks);
    EditResult<> setTrackLabel(int track, int label);
    EditResult<> setTrackColour(int track, QRgb colour);
    EditResult<> clearTrack(int track);
    EditResult<> renameTrack(int track, const QString& name);
    EditResult<> moveTrack(int track, int to);
    EditResult<> setTrackHidden(int track, bool hidden);
    EditResult<> setTrackLocked(int track, bool locked);
    // Consecutive calls with the same non-zero mergeKey are one undo step (the volume slider's drag).
    EditResult<> setTrackVolume(int track, int volume, int mergeKey = 0);
    // The same for a drawn track's opacity (its slider's drag).
    EditResult<> setTrackOpacity(int track, int opacity, int mergeKey = 0);
    EditResult<> clearFrames(const std::vector<int>& frames);
    EditResult<> setPlayback(double fps, bool loop);
    EditResult<int> addSound(SoundClip clip);
    EditResult<> moveSound(int id, int startBeat, int track, int mergeKey = 0);
    EditResult<> trimSound(int id, int startBeat, double trimStart, double trimEnd, int mergeKey = 0);
    EditResult<> removeSound(int id);
    EditResult<> placeSounds(const std::vector<animation_ops::SoundPlace>& places, int mergeKey = 0);
    EditResult<> removeSounds(const std::vector<int>& ids);
    EditResult<> setSoundMuted(int id, bool muted);
    // Add Video with its pictures read (animation_ops::addPictureTrack): one undo step, which `progress` can stop.
    EditResult<int> addPictureTrack(const animation_ops::PictureTrack& spec, const std::function<QImage(int)>& picture,
                                    const animation_ops::FrameProgress& progress = {});
    // A file from before a video's pictures were frames: what is left to put in (DocumentContent::olderVideo), once. Then the
    // pictures put in (animation_ops::putOlderPictures; null pictures where they couldn't be read): part of opening the file, so
    // no undo step and no change to save.
    std::optional<OlderVideo> takeOlderVideo() { return std::exchange(m_olderVideo, std::nullopt); }
    void putOlderPictures(const OlderVideo& older, const std::function<QImage(int)>& picture,
                          const animation_ops::FrameProgress& progress = {});
    void setTimelineView(const TimelineView& view);
    // While the animation plays, the onion skins are left out, and the frames of the beats coming next are read ahead.
    void setPlaying(bool playing);
    // Until the frames the read-ahead wants are read and their arrival handled, for tests and benches.
    void waitForReadAhead();
    bool isPlaying() const { return m_playing; }
    // Frame `frame` of the current track composited as the canvas shows it there without onion skins: with the other tracks.
    QImage framePicture(int frame) const;
    // The same, quickly and roughly (each layer's thumbnail drawn at its opacity, blend modes left out), `height` pixels high.
    QImage cellThumbnail(int track, int frame, int height) const;
    // What makes that thumbnail, with a copy of the layers it's made of (their tiles shared, not copied), so it can be made on
    // another thread while the document goes on changing: cellThumbnail is cellThumbnailMaker(...)().
    std::function<QImage()> cellThumbnailMaker(int track, int frame, int height) const;
    // The same of what a composite shows at `beat` of it.
    std::function<QImage()> compositeThumbnailMaker(const CompositeHandle& composite, int beat, int height) const;
    LayerStack frameStack(int frame) const;

    EditResult<LayerId> addLayer();
    EditResult<LayerId> addFolder();
    // New Layer Folder with several layers chosen, as one undo step (layer_ops::addFolderHolding).
    EditResult<LayerId> addFolderHolding(const std::vector<LayerId>& ids);
    EditResult<LayerId> duplicateLayer(LayerId id);
    // Duplicate Layer with several layers chosen, as one undo step (layer_ops::duplicateLayers); the copies' ids, bottom to top.
    EditResult<std::vector<LayerId>> duplicateLayers(const std::vector<LayerId>& ids);
    EditResult<> deleteLayer(LayerId id);
    EditResult<> deleteLayers(const std::vector<LayerId>& ids);
    EditResult<> mergeDown(LayerId id);
    EditResult<LayerId> mergeLayers(const std::vector<LayerId>& ids);
    EditResult<> transferDown(LayerId id);   // Move Painting to Layer Below
    EditResult<LayerId> mergeVisible();      // Merge Visible Layers
    EditResult<LayerId> flattenImage();      // Flatten Image
    // The edits on every frame of an animation take `progress`, told after each frame away from the playhead, which can stop
    // them (animation_ops::onEveryFrame): a stopped one fails with Cancelled and leaves the canvas as it was.
    using FrameProgress = animation_ops::FrameProgress;
    EditResult<> reverseCanvas(bool horizontal, const FrameProgress& progress = {});  // Flip Canvas Horizontal / Vertical
    // Trim Canvas by Selection (the canvas size changes: canvasResized)
    EditResult<> trimCanvas(const FrameProgress& progress = {});
    EditResult<> rotateCanvas(bool clockwise, const FrameProgress& progress = {});  // Rotate Canvas 90deg. CW / CCW (the sides swap)
    // Canvas Size (`anchor`: the side or corner that stays put) and Image Size, on every animation frame too (LayerOps.h). `fits` is
    // asked just before each frame's layers are changed, those at the playhead last, whether to go on: no stops the edit as Cancel does.
    using FrameFits = std::function<bool(const DocumentState& frame)>;
    EditResult<> resizeCanvas(const QSize& size, Qt::Alignment anchor, const FrameProgress& progress = {}, const FrameFits& fits = {});
    // Image Size also sets the resolution, when given one, in the same undo step. At the size the canvas has it sets only that: no
    // frame is read and no pixel or tile touched.
    EditResult<> scaleImage(const QSize& size, transform::ScaleFilter filter, std::optional<double> resolution = {},
                            const FrameProgress& progress = {}, const FrameFits& fits = {});
    // Frames commands, on several frames of any tracks selected in the timeline (animation_ops::onFrames): one undo step
    // each, which `progress` can stop, as the edits on every frame.
    // Clear: each frame's layers all go, one empty layer left.
    EditResult<> clearFramesToOneLayer(const std::vector<animation_ops::FrameCell>& frames, const FrameProgress& progress = {});
    // `op` on each frame's own layers (Merge Visible Layers, Flatten Image); `text` names the undo step.
    EditResult<> changeFrames(const QString& text, const std::vector<animation_ops::FrameCell>& frames, const std::function<EditResult<>(DocumentState&)>& op,
                              const FrameProgress& progress = {});
    // `op` on every one of each frame's layers named `name`, the current layer's name (decided 2026-12-14); a frame with none is
    // passed by (animation_ops::framesWithout says which).
    EditResult<> changeNamedLayers(const QString& text, const std::vector<animation_ops::FrameCell>& frames, const QString& name,
                                   const std::function<EditResult<>(DocumentState&, LayerId)>& op, const FrameProgress& progress = {});
    // A timeline frame command on the selected frames of every track (animation_ops::onEachTrack), one undo step named `text`.
    EditResult<> changeEachTrack(const QString& text, const std::vector<animation_ops::FrameCell>& cells,
                                 const std::function<EditResult<>(DocumentState&, std::vector<int>)>& op);
    EditResult<> moveLayer(LayerId id, LayerId parent, int index);
    EditResult<> moveLayers(const std::vector<LayerId>& ids, LayerId parent, int index);
    EditResult<> moveLayersExactly(const std::vector<LayerId>& ids, const QPoint& offset);
    EditResult<> raiseLayer(LayerId id);
    EditResult<> lowerLayer(LayerId id);
    EditResult<> layerToFront(LayerId id);
    EditResult<> layerToBack(LayerId id);
    // Consecutive calls with the same non-zero mergeKey on the same layer become one undo step (slider drags).
    EditResult<> setLayerProps(LayerId id, const LayerProps& props, int mergeKey = 0);
    EditResult<> clearLayer(LayerId id);
    EditResult<> clearLayers(const std::vector<LayerId>& ids);
    EditResult<> fillLayer(LayerId id, const QColor& color);
    // The Bucket: Fill, weighted by `area`'s coverage in place of the selection's (the caller clips it to the
    // selection), as one undo step. Preserve Opacity, Lock and the mask as target act as they do for Fill. NoChange for an
    // empty area. `behind` lays it under the layer's own paint (layer_ops::fillBehind); a mask as target is still replaced.
    EditResult<> fillArea(LayerId id, const QColor& color, const SelectionMask& area, bool behind = false);
    // A new raster layer holding pixels (canvas-sized) above the current layer; it becomes current. SizeMismatch for another
    // canvas size.
    EditResult<LayerId> addImageLayer(TiledImage pixels, const QString& name);
    // Consecutive setText calls with the same non-zero mergeKey on one layer are one undo step (typing).
    EditResult<LayerId> addTextLayer(const TextContent& content);
    EditResult<> setText(LayerId id, const TextContent& content, int mergeKey = 0);
    EditResult<> rasterizeLayer(LayerId id);
    // Paste Layer Styles and Clear Layer Styles, on all of these layers in one undo step (layer_ops::setStyles).
    EditResult<> pasteLayerStyles(const std::vector<LayerId>& ids, const LayerStylesRef& styles);
    EditResult<> clearLayerStyles(const std::vector<LayerId>& ids);
    // The Layer Styles dialog's preview: the canvas shows these layers with the styles changed between `from` and `to`
    // (layer_ops::giveChangedStyles), and every style using Global Light lit from `light`, until endStylesPreview() or an edit. Only
    // shown: the layers, a recovery copy, the undo steps and a timelapse keep what was there.
    void previewLayerStyles(const std::vector<LayerId>& ids, const LayerStyles& from, const LayerStyles& to, int light);
    void endStylesPreview();
    // OK in that dialog: these layers' styles and the canvas's Global Light, in every frame, as one undo step.
    EditResult<> applyLayerStyles(const std::vector<LayerId>& ids, const LayerStyles& from, const LayerStyles& to, int light,
                                  const FrameProgress& progress = {});
    // Where the light comes from for every style using Global Light, in every frame (degrees, LayerStyles::kMostAngle).
    EditResult<> setGlobalLight(int angle, const FrameProgress& progress = {});
    int globalLight() const { return m_state.globalLight; }
    // Whether a layer shows a style on the canvas, a previewed one too.
    bool showsStyles() const { return styles::anyShown(shownLayers().root().children); }
    EditResult<> addLayerMask(LayerId id);
    EditResult<> applyLayerMask(LayerId id);
    EditResult<> deleteLayerMask(LayerId id);
    // Copy Layer Mask: the layer's or folder's whole mask. NoLayerMask without one.
    EditResult<SelectionMask> layerMask(LayerId id) const;
    // Paste Layer Mask: `mask` becomes the layer's or folder's mask, as one undo step (layer_ops::pasteMask).
    EditResult<> pasteLayerMask(LayerId id, const SelectionMask& mask);

    // No value = nothing selected: the whole canvas can be edited. Painting, fill, erase, cut and transform act on the selected
    // part only, weighted by its coverage. An edit that would change nothing fails with EditError::NoChange.
    const std::optional<SelectionMask>& selection() const { return m_state.selection; }
    EditResult<> selectAll();
    EditResult<> deselect();
    EditResult<> invertSelection();
    // Combines shape (built with selection:: operations for this canvas size) with the selection; a result that selects nothing
    // deselects. undoText replaces the default step name. Consecutive calls with the same non-zero mergeKey are one undo step.
    EditResult<> setSelection(SelectionMask shape, selection::CombineMode mode = selection::CombineMode::Replace,
                              const QString& undoText = {}, int mergeKey = 0);
    EditResult<> dilateSelection(int pixels);
    EditResult<> erodeSelection(int pixels);
    // The layer's opacity as a selection (Ctrl+click on a thumbnail); a folder: its composite.
    EditResult<> selectionFromLayer(LayerId id, selection::CombineMode mode = selection::CombineMode::Replace);
    EditResult<> selectionFromMask(LayerId id, selection::CombineMode mode = selection::CombineMode::Replace);
    // The visible layers flattened over transparency: a source of the Magic Wand.
    TiledImage mergedImage() const;

    QRect transformBounds(LayerId id) const;
    EditResult<> transformLayer(LayerId id, const transform::Quad& destination, transform::Interpolation interpolation,
                                double perspective = 0.0);
    EditResult<> warpLayer(LayerId id, const transform::Warp& warp, transform::Interpolation interpolation);
    EditResult<> moveLayerExactly(LayerId id, transform::Turn turn, const QPoint& offset = {});

    // Copy, Copy Selection Rectangle and Cut of one layer: the picture of its part in the selection, and the layer itself with
    // its properties and mask, which Paste puts back as Duplicate Layer would.
    EditResult<ClipboardImage> copy(LayerId id) const;
    EditResult<ClipboardImage> copyBounds(LayerId id) const;
    EditResult<ClipboardImage> cut(LayerId id);
    // Copy with several layers chosen in the Layers panel: each layer, and each folder with everything in it, in its order, with
    // its properties and mask, its pixels where the selection covers them (layer_ops::topMost, clipboard::copyLayer). The picture
    // other programs get is the one they make together over transparency. NoChange when none holds pixels there.
    EditResult<ClipboardImage> copyLayers(const std::vector<LayerId>& ids) const;
    // Pastes as a new layer above the current one, at the picture's own position; it becomes current. Paste deselects;
    // `keepSelection` is "Paste without Deselecting". Copied layers are put back as pasteLayers puts them; the top one is returned.
    EditResult<LayerId> paste(const ClipboardImage& picture, bool keepSelection = false);
    // The copied layers put back above the current one, in their order, as one undo step (layer_ops::pasteLayers); their ids,
    // bottom to top. A picture without layers is pasted as one plain layer, as paste does.
    EditResult<std::vector<LayerId>> pasteLayers(const ClipboardImage& picture, bool keepSelection = false);

    EditResult<TiledImage*> paintTarget(LayerId id);
    // While a stroke runs, structural edits and undo/redo are refused (they would replace the tree being painted).
    void setPainting(bool painting);
    bool isPainting() const { return m_painting; }
    void notifyPixelsChanged(LayerId id, const QRect& rect);
    void commitPixelEdit(LayerId id, const TileMap& before, const QString& text);
    void restoreTiles(LayerId id, const TileMap& tiles);
    // Lets go of the pixels of `step`, an undo step of this canvas, and of every older one: steps are let go from the oldest, so
    // undo stops at the first one let go (undoTarget).
    void letUndoGoThrough(const QUndoCommand* step);
    // Painting the target mask: the brush paints a grey picture of it (each pixel's mask value in all four channels); grey g
    // moves a value toward g and the Eraser toward 0 by the brush's coverage. Full areas share one tile. Every
    // reported change is copied into the mask so the canvas shows it during the stroke; the end records one undo step (or
    // restores the mask).
    EditResult<TiledImage*> maskPaintTarget(LayerId id);
    void notifyMaskPainted(LayerId id, const QRect& rect);
    void endMaskPaint(LayerId id, bool keep, const QString& text);

    const DocumentState& state() const { return m_state; }
    void restoreState(const DocumentState& s);

signals:
    void imageChanged(const QRect& rect);
    void layersChanged();
    void backgroundChanged();              // the canvas background changed (set, undone or redone); imageChanged follows
    void canvasResized(const QSize& size); // the canvas size changed (Trim, Rotate Canvas, or their undo); imageChanged follows
    void canvasTurned();  // the whole picture was flipped or rotated, or that was undone or redone; the size may be the same
    void resolutionChanged();              // Image Size, or its undo
    void selectionChanged(const QRect& area);  // the selection changed; `area` is what a display must redraw
    void layerPixelsChanged(LayerId id);
    void paintingChanged(bool painting);
    void currentLayerChanged(LayerId id);
    void maskTargetChanged(bool mask);
    void modifiedChanged(bool modified);
    void displayNameChanged(const QString& name);
    void recordingChanged();
    void animationChanged();      // frames, holds, sounds or the timeline's view
    void currentFrameChanged(int frame);  // the current track's frame, the playhead or the current track changed
    void shownBeatChanged();              // the beat the canvas shows (a scrub showing previews) changed
    // A stroke's brush was kept to `used` instead of `chosen` to fit the memory there is, or it ran out and stopped partway at
    // `size` (StrokeController; sizes in tenths of a pixel, as BrushSettings').
    void strokeLimited(int chosen, int used);
    void strokeStopped(int size);

private:
    template <typename Op> EditResult<> movePlayhead(Op&& op);
    bool trackLocked(LayerId id) const;
    // An undone stroke's pixels put back on a layer of a hidden track's frame, without showing the track: the frame gets a new
    // handle with them. False if no hidden track's frame has the layer.
    bool restoreHidden(LayerId id, const TileMap& tiles);
    // Runs `op` on a copy of the state; on success installs the copy and pushes one undo step.
    template <typename Op>
    auto apply(const QString& text, Op&& op, int mergeKey = 0, LayerId mergeLayer = kNoLayer, StepChanges changes = StepChanges::Any);
    // apply for an edit of the selection alone.
    template <typename Op>
    EditResult<> applySelection(const QString& text, Op&& op, StepChanges changes = StepChanges::Selection, int mergeKey = 0);
    void installState(DocumentState s);
    void readAhead();
    void framesArrived();
    bool inMemoryAt(int beat) const;
    QImage previewPicture(int beat) const;
    void invalidate(const QRect& rect);
    const LayerStack& shownLayers() const { return m_stylesPreview ? *m_stylesPreview : m_state.layers; }
    void pushUndo(QUndoCommand* command);
    void keepUndoWithinMemory();
    // The undo stack's index after one undo or redo (undo, redo).
    int undoTarget() const;
    int redoTarget() const;
    // The undo step at `index` of the stack, if it is a painting one; and what it changes (Any for a painting one).
    TileEditCommand* tileStep(int index) const;
    StepChanges stepChanges(int index) const;
    // UndoDisk::catchUp, where there's a store.
    static void catchUpUndoDisk();
    void syncFrameTimer();
    void rebuildUnderlay();
    EditResult<ClipboardImage> copyWith(LayerId id, const SelectionMask& area) const;
    // The copied picture with the layer it came from (clipboard::copyLayer), so that Paste puts back its properties and mask.
    ClipboardImage withLayer(ClipboardImage picture, const LayerNode& layer, const SelectionMask* area) const;

    static int s_untitledCounter;
    static int s_documentCounter;
    const int m_serial = ++s_documentCounter;  // which canvas this is, for what is copied from it (copyFrames)
    DocumentState m_state;
    std::optional<LayerStack> m_stylesPreview;  // the layers as shown while the Layer Styles dialog previews (previewLayerStyles)
    Projection m_projection;  // of shownLayers()
    Projection m_display;                 // with the onion skins and the faded tracks, while there are any
    std::vector<LayerNode> m_onions;
    bool m_fadedTracks = false;           // a shown drawn track below full opacity
    quint64 m_underlayKey = 0;  // the onion skins and tracks' opacities m_display was last composited with
    std::unique_ptr<FrameReadAhead> m_readAhead;  // holds the frames near the playhead, and ahead of it while playing (readAhead)
    std::optional<OlderVideo> m_olderVideo;  // from the file, until the program puts its pictures in (takeOlderVideo)
    int m_scrubBeat = -1;                   // while a scrub shows previews: its beat
    QImage m_scrubPicture;                  // and what it shows
    bool m_playing = false;
    QUndoStack m_undo;
    ViewState m_view;
    QString m_filePath;
    QString m_sourceName;
    int m_untitledNumber = 0;
    bool m_lostData = false;
    bool m_painting = false;
    std::optional<TiledImage> m_maskPicture;  // while a stroke paints a mask
    DocumentState m_maskBefore;
    std::unique_ptr<TimelapseRecorder> m_recorder;
    bool m_strokeFramesHeld = false;
    QTimer* m_frameTimer = nullptr;  // ticks every kStrokeFrameMs while a stroke is drawn on a recording canvas
    int m_undoIndex = 0;     // the undo stack's index after the last change, to tell undo from redo
    bool m_pushing = false;  // a command is being pushed: its index change is not an undo or redo
};

}
