#pragma once

#include "core/document/DocumentContent.h"
#include "core/document/DocumentState.h"
#include "core/document/EditError.h"

#include <QColor>
#include <QImage>

#include <functional>
#include <optional>
#include <vector>

// Frame and track operations as pure functions on a DocumentState, like layer_ops: Document applies them to a copy of its state
// and records one undo step. At the playhead every shown track has its frame's own layers in the stack, as top-level layers:
// each track's, the lowest track first. A frame's layers are its own, never another frame's. Moving the playhead swaps them in
// and out, so painting a frame is painting layers of the stack, the same as on a picture. The frame commands act on the
// current track.
namespace doodlebold::animation_ops {

// A picture becomes an animation of one track of one frame (nothing changes if it is one already).
void ensureFrames(DocumentState& s);
// Keeps each track's layers in the tracks' order; a new top-level layer joins the
// track of the layer under it (else the current track). Forgets ids that are no longer top-level layers. Document calls it
// after every edit.
void normalize(DocumentState& s);
// The length of the frames held always, on the tracks of one timeline or composite: Hold Always is a last frame's alone, so one that
// isn't last any more keeps the length it had, as a plain hold; each that stays holds to the end of the longest track.
void resolveHoldAlways(std::vector<AnimationTrack>& tracks);
// Choosing a layer chooses its track as the current one, and its frame remembers it. Not an undo step.
void followLayer(DocumentState& s, LayerId id);

// Not undo steps on their own (Document installs them directly); NoChange when nothing moves.
// The current track's frame: the playhead goes to its first beat (it stays if it is inside the frame already).
EditResult<> goTo(DocumentState& s, int frame);
EditResult<> goToBeat(DocumentState& s, int beat);
// A frame of any track: the track becomes current and its frame's layer the current layer (when the track is shown).
EditResult<> goToCell(DocumentState& s, int track, int frame);

// New Frame: after the current track's frame at the playhead, with one empty layer named as a frame's first ("Layer1"); the
// playhead goes to it. On a track ended at the playhead it goes after the last frame and holds through the playhead, which
// stays. Returns its index.
EditResult<int> newFrame(DocumentState& s);
// Copies of the current track's frames (in their order) after the last of them; the playhead goes to the copy of the frame
// it was on, or else to the first copy. Returns its index.
EditResult<int> duplicateFrames(DocumentState& s, std::vector<int> frames);
struct FrameCell;
// Whether a block is among `frames` of the current track.
bool holdsBlock(const Animation& a, const std::vector<int>& frames);
// Repeat …: the frames of `cells`, of any tracks, so they play `times` times (2 or more), the frames themselves the first: on each
// track (onEachTrack), copies of its frames, all of them in their order `times` − 1 times over, after the last of them, made as
// duplicateFrames makes them; on the current track the playhead goes where duplicateFrames takes it, in the first of the copies.
// TooManyLayers, before anything is copied, if a file couldn't hold them all (file_limits::kMaxLayers).
EditResult<> repeatFrames(DocumentState& s, const std::vector<FrameCell>& cells, int times);
// LastFrame if the track would have none left; with a block among them it keeps one empty frame instead (feedback). The playhead's
// frame, if deleted, is replaced by the next one left (or the last).
EditResult<> deleteFrames(DocumentState& s, std::vector<int> frames);
// Frames copied in the timeline (Ctrl+C), with their own layers and holds as they were then, and the canvas size they fit.
struct CopiedFrames {
    QSize canvas;
    std::vector<AnimationFrame> frames;
    std::vector<CompositeHandle> composites;  // the ones the blocks among them play, as they were then
    int document = 0;  // the canvas they are from (Document sets it): there its blocks play its own composites
};
// The current track's frames (in their order), copied; the state is left as it is.
CopiedFrames copiedFrames(const DocumentState& s, std::vector<int> frames);
// Ctrl+V in the timeline: copies of `copied` after the current track's frame `after`, their layers given new ids; the playhead
// goes to the first. Returns its index. NoSuchFrame with nothing copied, NoSuchTrack on a track that isn't drawn, TrackLocked
// on a locked one, SizeMismatch when they were copied from a canvas of another size (blocks alone fit any: pasteComposites).
// `sameCanvas`: copied from this one, so its blocks go on playing its composites; from another, those are pasted with them.
EditResult<int> pasteFrames(DocumentState& s, const CopiedFrames& copied, int after, bool sameCanvas = true);
// Keep Only This Frame: what the playhead shows stays (every shown track's frame) as ordinary layers, a faded track's in a folder
// with the track's name and opacity, so the picture looks as it did; the other frames, the tracks and the sound clips go. The canvas
// is an ordinary picture again. NoChange on a picture, LastLayer past every shown track's end, where nothing would stay;
// FoldersTooDeep and MoreLayersThanAFile where such a folder, or a block's layers, would be more than a file can hold.
EditResult<> keepOnly(DocumentState& s);
// Hold More / Hold Less: each frame's hold by `delta` beats, kept in 1 … kMaxHold. NoChange if none changed.
EditResult<> changeHold(DocumentState& s, std::vector<int> frames, int delta);
EditResult<> setHold(DocumentState& s, int frame, int hold);
// Hold For: every one of the frames for `hold` beats (kept in 1 … kMaxHold; a block, kMaxBlockBeats). NoChange if all are already.
EditResult<> setHolds(DocumentState& s, std::vector<int> frames, int hold);
// Hold Always on the current track's last frame (AnimationFrame::holdAlways), or off: a plain hold of the length it has.
// NoSuchFrame for any other frame, TrackLocked on a locked track, NoChange if it is so already.
EditResult<> setHoldAlways(DocumentState& s, int frame, bool always);
// Moves the frames, keeping their order, so that they start at index `to` among the frames that stay.
EditResult<> moveFrames(DocumentState& s, std::vector<int> frames, int to);
// Frames of several tracks moved together, each track's as moveFrames does (a drawn track by index).
// The playhead stays on the current track's frame. TrackLocked if any of the tracks is locked (then none moves); NoChange if
// none moves.
struct FrameMove {
    int track = 0;
    std::vector<int> frames;
    int to = 0;
};
EditResult<> moveFrameGroups(DocumentState& s, const std::vector<FrameMove>& moves);
// Frames dragged onto another drawn track: moved there, not copied, with their own layers and holds, to index `to` among the
// frames of `track` that stay, in their order (a lower track's first). A track left without frames goes. The moved frames'
// track becomes current, the playhead on the first of them. TrackLocked if any of the tracks is locked; NoSuchTrack if any
// isn't a drawn track; LastShownTrack if only hidden drawn tracks would be left; NoSuchFrame with no frames.
EditResult<> moveFramesToTrack(DocumentState& s, const std::vector<FrameMove>& from, int track, int to);

// + Track: a frames track above the current track, one frame of one beat with one empty layer named as New Frame names it; it
// becomes current, and the playhead goes to beat 0, its frame. Returns its index.
EditResult<int> addTrack(DocumentState& s);
// Duplicate Track: a drawn track's copy above it, every frame's layers copied (new ids, the same pixels) with its holds; it
// becomes current, unlocked. Returns its index. NoSuchTrack for a sound track.
EditResult<int> duplicateTrack(DocumentState& s, int track);
// LastTrack for the only frames track; LastShownTrack for the only shown one. A sound track goes with its clips.
EditResult<> deleteTrack(DocumentState& s, int track);
// Several tracks at once (any order); refused whole when any one can't go (deleteTrack's reasons).
EditResult<> deleteTracks(DocumentState& s, std::vector<int> tracks);
// A track's label colour, 0 (none) … AnimationTrack::kLabels. NoSuchTrack outside that.
EditResult<> setTrackLabel(DocumentState& s, int track, int label);
// A colour of its own, opaque, in place of the label's, which it keeps: a build that doesn't know the colour shows that.
EditResult<> setTrackColour(DocumentState& s, int track, QRgb colour);
// Clear Track: every frame goes and no hold is left: one empty frame of one beat, with layers named and set like its frame at
// the playhead. NoChange if it is one empty frame of one beat already. A sound track's clips go.
EditResult<> clearTrack(DocumentState& s, int track);
EditResult<> renameTrack(DocumentState& s, int track, const QString& name);
// To index `to` among the tracks (0: the bottom one).
EditResult<> moveTrack(DocumentState& s, int track, int to);
// A hidden track shows and plays nothing, and is left out of Export Video. LastShownTrack for the only shown frames track.
EditResult<> setTrackHidden(DocumentState& s, int track, bool hidden);
// A locked track's frames or clips can't be changed, nor its layers painted (TrackLocked).
EditResult<> setTrackLocked(DocumentState& s, int track, bool locked);
// A sound track's volume, 0 … AnimationTrack::kFullVolume percent (clamped). NoSuchTrack for another kind; TrackLocked when
// locked.
EditResult<> setTrackVolume(DocumentState& s, int track, int volume);
// A drawn track's opacity, 0 … AnimationTrack::kFullOpacity percent (clamped): on the canvas, in export and over the tracks below
// in previews. NoSuchTrack for a sound track; TrackLocked when locked.
EditResult<> setTrackOpacity(DocumentState& s, int track, int opacity);
// Clear Frame: the drawings on the current track's frames go, the frames and their holds stay. Every frame of the
// track: Clear Track.
EditResult<> clearFrames(DocumentState& s, std::vector<int> frames);

EditResult<> setPlayback(DocumentState& s, double fps, bool loop);
// The beats Play plays and loops over, start … end, both included; end -1: to the last beat, however long the animation
// grows. Kept within the animation.
EditResult<> setPlayRange(DocumentState& s, int start, int end);
// On a sound track of its own, named after it, at the bottom of the tracks, at its startBeat. Returns its id.
EditResult<int> addSound(DocumentState& s, SoundClip clip);
// To `startBeat` on the sound track `track` (by id) if it fits there as it is; else, or onto any other kind of track, it stays
// on its own track, where a clip in the way makes it go right after or right before that clip, whichever is nearer; NoChange
// if neither has room.
EditResult<> moveSound(DocumentState& s, int id, int startBeat, int track);
// Several clips moved together: each to its start beat on its sound track (by id), all or none. NoChange if any would start
// before the first beat, leave the sound tracks, be on a locked track or overlap another clip, or if none moves.
struct SoundPlace {
    int id = 0;
    int startBeat = 0;
    int track = 0;
};
EditResult<> placeSounds(DocumentState& s, const std::vector<SoundPlace>& places);
// Trims a clip: the seconds left out at its start and end, and where its played part starts. NoChange when it would play
// less than a beat or overlap another clip on its row.
EditResult<> trimSound(DocumentState& s, int id, int startBeat, double trimStart, double trimEnd);
// A muted clip, or every clip of a hidden sound track, is neither played nor exported.
EditResult<> setSoundMuted(DocumentState& s, int id, bool muted);
EditResult<> removeSound(DocumentState& s, int id);
// Every one of the clips, one undo step; TrackLocked if any is on a locked track (then none goes).
EditResult<> removeSounds(DocumentState& s, const std::vector<int>& ids);
// How an edit on every frame tells its progress: after each frame away from the playhead, `done` of `total`. Returning false
// stops it: the edit fails with Cancelled, and the state it was given is dropped (Document keeps the canvas as it was).
using FrameProgress = std::function<bool(int done, int total)>;
// Add Video, its pictures read already: a drawn track of its own at the bottom, named `name`, with a frame for each picture from
// `startBeat` (empty frames before it), each held `step` beats. Each frame holds its picture as an ordinary raster layer at
// `opacity`, named after the file and the picture's number, under an empty current layer to draw on. With `follow`, the frame
// rate becomes `fps` first, and the current track's frames grow to the pictures' end. Each frame goes to the frame store as it
// is made, no faster than the store packs, and is told to `progress`, which can stop it (Cancelled). Returns the track's index.
// The current track stays current.
struct PictureTrack {
    QString name;         // the track's: the video file's name without its suffix
    QString pictureName;  // its pictures' layers': the file's name
    int pictures = 0;
    int step = 1;         // the beats each picture holds (VideoReference::step)
    int beats = 0;        // the beats the pictures cover, the last holding what is left of them (0: pictures × step)
    int startBeat = 0;
    int opacity = 100;    // percent
    bool follow = false;
    double fps = 12.0;
    std::optional<SoundClip> sound;  // the video's sound, added as a clip on a sound track of its own in the same edit
    std::optional<bool> loop;        // a GIF's: whether the animation plays in a loop, set in the same edit
    std::vector<int> holds;          // a GIF's: each picture's own hold in beats, in place of `step` (empty: `step` each)
};
EditResult<int> addPictureTrack(DocumentState& s, const PictureTrack& spec, const std::function<QImage(int)>& picture,
                                const FrameProgress& progress = {});
// A file from before a video's pictures were frames, opened: each frame of its video's track gets its picture as a raster
// layer at the bottom, at the video's opacity, named as Add Video names them; `picture(i)` gives picture i canvas-sized (null:
// none, the frame left as it is). A frame left without layers gets an empty one to draw on, picture or not.
void putOlderPictures(DocumentState& s, const OlderVideo& older, const std::function<QImage(int)>& picture,
                      const FrameProgress& progress = {});

// A canvas-wide edit (flip, rotate, trim, canvas and image size) on the frames whose layers aren't in the stack, with the
// selection and size the stack has before the edit; then on the stack itself. One frame at a time: each read (from the frame
// store if it let go of it), changed and given a new handle, the store packing them no more than FrameStore::kJobsAhead behind,
// so memory stays within its budget however long the animation.
EditResult<> onEveryFrame(DocumentState& s, const std::function<EditResult<>(DocumentState&)>& op, const FrameProgress& progress = {});
// A frame of a track, as the timeline selects them: several frames of several tracks.
struct FrameCell {
    int track = 0;
    int frame = 0;
    auto operator<=>(const FrameCell&) const = default;
};
// A Frames command, on several frames selected in the timeline, of any tracks: `op` on each of `cells`, the frames at the
// playhead too, each with its own layers held out of the stack as onEveryFrame holds them (a state of that frame's layers alone,
// with the canvas's selection and size). A frame `op` leaves as it was (NoChange) stays so; any other failure stops it all.
// NoSuchFrame with no frames, TrackLocked if any of their tracks is locked, NoChange if no frame changed.
EditResult<> onFrames(DocumentState& s, std::vector<FrameCell> cells, const std::function<EditResult<>(DocumentState&)>& op,
                      const FrameProgress& progress = {});
// The timeline's frame commands (Duplicate, Delete, Hold, Hold Always), each written for the current track's frames, on the
// selected frames of every track (decided 2026-12-15): `op` on each track's `cells` in turn, as if it were the current track,
// the playhead, current track and current layer put back after each; the current track's last, so its frames move the playhead
// as the command has always moved it. A track `op` leaves as it was (NoChange) stays so; any other failure stops it all.
// NoSuchFrame with no cells, NoChange if no track changed.
EditResult<> onEachTrack(DocumentState& s, std::vector<FrameCell> cells,
                         const std::function<EditResult<>(DocumentState&, std::vector<int>)>& op);
// The layers and folders of `layers` named `name` (all of the name, case and all), in the tree's order, inside folders too.
std::vector<LayerId> layersNamed(const LayerStack& layers, const QString& name);
// Which of `cells` have no layer or folder named `name`: a Frames command passes them by.
std::vector<FrameCell> framesWithout(const DocumentState& s, const std::vector<FrameCell>& cells, const QString& name);
// Frames › Clear, on a frame held by onFrames: its layers all go, one empty layer left, named as a new frame's first.
EditResult<> clearToOneLayer(DocumentState& frame);

// The layers and folders of the canvas and every frame, at any depth: what a file's layer limit counts (file_limits::kMaxLayers).
// A composite's frames count once, a block's copies in the stack not at all.
int layersAndFolders(const DocumentState& s);
// The layers that make up the picture at `beat`: every shown track's frame there, as a stack (copies sharing their tiles), a
// faded track's in a folder at its opacity.
LayerStack beatStack(const DocumentState& s, int beat);
// Whether a shown track has ended at the playhead (AnimationTrack::showsAt), its layers out of the stack.
bool hasEndedTracks(const DocumentState& s);
// The state as a file keeps it: every shown track with a frame in the stack, as this build's reader and 0.1.4's require (a shown
// track's frame is in the stack). A track ended at the playhead has its last frame put back there; opening it, normalize takes it
// out again. No file format change.
DocumentState withEndedTracksLoaded(DocumentState s);
// For a file an earlier version wrote with a hidden track's layers in the stack (AnimationTrack::layers), in none of its frames: they
// go over the layers of its frame at the playhead, in order, and it remembers the current one of them. The file doesn't say which
// frame they were made on. False, with nothing changed, if the frame's own layers can't be read. normalize then chooses another
// current layer, if it was one of them.
bool putAwayStrayLayers(DocumentState& s, AnimationTrack& t);
// The same at the first beat of the current track's `frame`.
LayerStack frameStack(const DocumentState& s, int frame);
// The handles of every shown track's frame at `beat` that is away from the playhead (in the stack's frames have none), and of those
// a block shows there: what showing the beat reads. In the tracks' order, the lowest first, each once.
std::vector<FrameHandle> handlesAt(const DocumentState& s, int beat);
// A track's frame's own layers: the stack's for the frame at the playhead, else its handle's, held in memory while this lives.
struct OwnLayers {
    FrameLease held;
    std::vector<const LayerNode*> nodes;
    auto begin() const { return nodes.begin(); }
    auto end() const { return nodes.end(); }
    bool empty() const { return nodes.empty(); }
    std::size_t size() const { return nodes.size(); }
    const LayerNode* front() const { return nodes.front(); }
    const LayerNode* operator[](std::size_t i) const { return nodes[i]; }
};
OwnLayers ownLayers(const DocumentState& s, int track, int frame);
OwnLayers ownLayers(const DocumentState& s, int frame);  // the current track's
// A block has none of its own: at the playhead the copies in the stack are given, away from it nothing (Composites.h: shownAt).
// The same without needing their pixels (FrameLayers::outline): names and structure, never read back from the store.
OwnLayers ownOutline(const DocumentState& s, int track, int frame);
OwnLayers ownOutline(const DocumentState& s, int frame);  // the current track's
// A copy of the state for an undo step to keep: every track's frame at the playhead put away into its handle (the one it was
// loaded from when unchanged), so the step holds no layers of its own past the handles every copy shares.
DocumentState stashed(DocumentState s);
// That state with the frames at the playhead in the stack again, as they were.
DocumentState unstashed(DocumentState s);
// Each track's frame at the playhead that was changed since it was loaded gets a handle of what it holds now, and the track
// remembers it as the one loaded: the undo steps taken from this state then share that handle instead of each making one.
void sealStack(DocumentState& s);
// The top-level layers of the frame the timeline has chosen, bottom → top: the current track's layers in the stack. The Layers
// panel lists only these; the other tracks' layers stay in the stack, drawn but not listed. Every top-level layer of a picture.
std::vector<LayerId> frameLayers(const DocumentState& s);
// Whether a layer (at any depth) is inside one of those.
bool inChosenFrame(const DocumentState& s, LayerId id);

// The chosen frame's layers taken out of the stack as a state of their own (with the selection, background and current layer,
// when it is one of them), so a layer command acts on them alone: "the layer below", "every layer" and the top and bottom of
// the top level are the frame's. `at` is where they go back into the stack.
struct FrameSlice {
    DocumentState state;
    std::size_t at = 0;
};
FrameSlice takeFrame(DocumentState& s);
// Puts them back where they were, as the current track's layers, with the current layer and selection the command left.
void putFrame(DocumentState& s, FrameSlice slice);
// A layer command (layer_ops) on the chosen frame's layers only; on a picture, on the whole stack.
template <typename Op> auto inFrame(DocumentState& s, Op&& op) {
    if (s.animation.tracks.empty())
        return op(s);
    FrameSlice slice = takeFrame(s);
    auto done = op(slice.state);
    if (done)
        putFrame(s, std::move(slice));
    return done;  // a failed command leaves `s` half taken apart: Document drops it
}
bool frameHasDrawing(const DocumentState& s, int track, int frame);
bool frameHasDrawing(const DocumentState& s, int frame);
// The picture at `beat` as a video shows it: composited onto the canvas's paper colour, opaque (a transparent canvas's paper
// is its light or dark backdrop colour). Safe on any thread with a copy of the state.
QImage exportedBeat(const DocumentState& s, int beat);
// The same picture over clear, not on the paper (a transparent GIF), premultiplied.
QImage exportedBeatClear(const DocumentState& s, int beat);

// What the canvas shows besides the stack: the onion skins of the current track's neighbouring pictures (picturesBefore, picturesAfter:
// its frames, and those a block goes through), tinted kOnionBefore / kOnionAfter, right under that track's layers.
inline const QColor kOnionBefore{226, 72, 72};
inline const QColor kOnionAfter{56, 126, 236};
std::vector<LayerNode> onionSkins(const DocumentState& s);
// The stack with the onion skins right under the current track's layers, and each faded track's layers in a folder at its
// opacity.
LayerStack displayStack(const DocumentState& s, const std::vector<LayerNode>& onions);

}
