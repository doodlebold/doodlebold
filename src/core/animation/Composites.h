#pragma once

#include "core/animation/Animation.h"
#include "core/animation/AnimationOps.h"
#include "core/document/DocumentState.h"
#include "core/document/EditError.h"

#include <QRgb>
#include <QSize>
#include <QString>

#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

// Composites: selected frames made one piece (Composite), which blocks on the tracks play as often as they like. A composite's
// frames are held once however often it plays, and are changed only while it is open: its tracks are the timeline's then, so every
// command works on them as on any other. With the playhead on a block, the layer stack holds copies of what the composite shows
// there; Document refuses an edit that changes one. Pure functions on a DocumentState, as AnimationOps.h's.
//
// Nested composites: a composite inside another is refused for now. Each place that would change says so in a comment that starts
// with these two words.
namespace doodlebold::animation_ops {

// ---- What a track shows ----

// The ids the copies in the layer stack get start here, far above those the canvas gives its layers (one after another from 1), so
// no copy is ever taken for a layer of the canvas. A canvas whose own ids reached this far takes no composites.
inline constexpr std::uint32_t kFirstCopyId = 0xC0000000;

// A frame shown, and the track it is on. `opacity`, percent, is what it has inside its composite, that track's there; full for a frame
// of the timeline's own track, whose opacity comes on top of whatever the track shows.
struct ShownFrame {
    const AnimationTrack* track = nullptr;
    const AnimationFrame* frame = nullptr;
    int opacity = AnimationTrack::kFullOpacity;
    bool operator==(const ShownFrame&) const = default;  // the same frame, not one that looks like it
};
// What a track shows at `beat`, the lowest first: its frame there, or, on a block, the frame of each shown track of the composite.
// The one place that knows; nothing past the track's end. The pointers live as long as `a` does.
std::vector<ShownFrame> shownAt(const Animation& a, const AnimationTrack& t, int beat);
// The same for one beat of a composite, wherever a block plays it.
std::vector<ShownFrame> shownInside(const Composite& composite, int beat);
// The first beat of the picture a composite shows at `beat` of it: the same for as long as no frame inside changes.
int pictureStart(const Composite& composite, int beat);
// The beat of its composite that a track's block shows at `beat`.
int compositeBeat(const Animation& a, const AnimationTrack& t, int beat);
// The layers of what a track shows, sharing the frames' tiles and still with their ids; those of a faded track of a composite in a
// folder.
std::vector<LayerNode> shownLayers(const std::vector<ShownFrame>& shown);
// The layers a track's block shows at `beat`.
std::vector<LayerNode> blockLayers(const Animation& a, const AnimationTrack& t, int beat);
// The pictures a track shows before the one at `beat`, or after it, the nearest first, `count` at most. An ordinary frame is one
// picture. A block goes from one to the next where a frame inside changes, over its repeats too: the first picture of a repeat comes
// after the last of the one before, as in the frames Break Apart makes. A picture that goes on is not another: a composite of one
// picture is passed over in one step, however often it plays.
std::vector<std::vector<ShownFrame>> picturesBefore(const Animation& a, const AnimationTrack& t, int beat, int count);
std::vector<std::vector<ShownFrame>> picturesAfter(const Animation& a, const AnimationTrack& t, int beat, int count);
// Whether the copies in the stack are what a track, whose block the playhead is on, shows at `beat` of that block: the same frames
// of the same composite, so moving over beats an inner frame is held for changes nothing in the stack.
bool copiesShow(const Animation& a, const AnimationTrack& t, int beat);
// Whether no layer of the copies in the stack was changed, added or taken away since they were put there.
bool blocksUntouched(const DocumentState& s);

// ---- Every frame of the canvas ----

// Where a frame is: `composite` is null for one on the timeline or the one set aside while a composite is open.
struct FramePlace {
    const Composite* composite = nullptr;
    const AnimationTrack* track = nullptr;
    std::size_t index = 0;
    const AnimationFrame& frame() const { return track->frames[index]; }
};
// Every frame, each once: the timeline's tracks from the lowest, then the parked timeline's, then each composite's, in their order.
// Whatever counts, saves or searches the canvas's frames goes through this, so none is missed.
std::vector<FramePlace> everyFrame(const Animation& a);
// `edit` on each of those lists of tracks. It returns whether it changed one: a parked timeline or composite it changed is replaced
// by a new value, the old one staying as it was for the undo steps.
void editEveryTimeline(Animation& a, const std::function<bool(std::vector<AnimationTrack>&)>& edit);

// Why a canvas is more than a file holds (file_limits), or nothing: MoreThanAFileHolds for its composites, their length, its frames
// or the ids it has used up, MoreLayersThanAFile for the copies its blocks put in the stack at one beat. Checked after every edit, by
// the writer and by the reader. A canvas without composites is refused only for its tracks' ids.
std::optional<EditError> pastFileLimits(const Animation& a);

// ---- Opening and closing: not undo steps ----

// The composite's tracks become the timeline's, from `beat` of it; the timeline is set aside (ParkedTimeline). One open already is
// closed first. NoSuchComposite; NoChange if it is the open one.
EditResult<> openComposite(DocumentState& s, int id, int beat = 0);
// Back to the timeline it was opened from. If the composite lasts longer or shorter now, a block that played it a whole number of
// times still does, up to AnimationFrame::kMaxBlockBeats; one that ended part-way keeps its beats. NoChange if none is open.
EditResult<> closeComposite(DocumentState& s);
// The timeline that has the layer (a composite's or the canvas's own) opened, if it isn't the one shown: undoing a stroke goes back
// to where it was painted. NoSuchLayer if no frame has it.
EditResult<> openTimelineOf(DocumentState& s, LayerId id);
// The canvas as a file keeps it: the open composite closed, no copies in the stack, and a current layer the file has.
DocumentState withoutCopies(DocumentState s);

// ---- The operations ----

// Create Composite from Selected: the frames of `cells` become a composite, a block of it in their place. Returns the composite's
// id. On several tracks they become one composite and one block, on the lowest shown of the tracks. Inside, each track keeps when
// its frames start after the earliest (an empty frame in front), gaps between selected frames close up, and its name, opacity and
// whether it is hidden. On the block's track later frames follow the block; on the others an empty frame fills the frames' place
// where any follow. A track left empty goes. Frames all held always keep the length shown. TrackLocked if any of the tracks is;
// NestedComposite with a block selected or a composite open.
EditResult<int> makeComposite(DocumentState& s, std::vector<FrameCell> cells, const QString& name = {});
// New composite: one track of one empty frame, played nowhere yet. Returns its id.
EditResult<int> newComposite(DocumentState& s);
// A block that plays the composite once, at index `at` among the frames of the drawn track `track`; -1: on a new track at the
// bottom. The playhead goes to it. Returns the track's index.
EditResult<int> placeComposite(DocumentState& s, int id, int track, int at);
// Several, each after the one before it, on the same track. The playhead goes to the first. Returns the track's index.
EditResult<int> placeComposites(DocumentState& s, const std::vector<int>& ids, int track, int at);
// Repeat Composite: the block plays its composite `times` times.
EditResult<> repeatComposite(DocumentState& s, int track, int block, int times);
// Break Apart: the block becomes ordinary frames again, for every repeat, the last cut where the block ends. Those of the
// composite's lowest shown track take the block's place, the others go on new tracks beside it. The composite stays.
// MoreLayersThanAFile, before anything is copied, if a file couldn't hold them.
EditResult<> breakApart(DocumentState& s, int track, int block);
EditResult<> renameComposite(DocumentState& s, int id, const QString& name);
// The Colour menu: all of `ids` get a label colour, 1 … Composite::kLabels, in place of a colour of their own; or one of their own,
// over the label they have, which a build that doesn't know such colours goes on showing. NoChange if every one has it already.
EditResult<> labelComposites(DocumentState& s, const std::vector<int>& ids, int label);
EditResult<> colourComposites(DocumentState& s, const std::vector<int>& ids, QRgb colour);
// A new composite, made, blank or copied, has at random one of the label colours the fewest composites have, so one none has as long
// as there is one; colours of their own don't count. `pick` says which of `count`, from 0, for a test to know them; none: at random.
void pickNewLabelsWith(std::function<int(int count)> pick);
// Where a composite is played: its blocks on one of the canvas's own tracks.
struct CompositeUse {
    int composite = 0;
    QString track;  // its name
    int times = 0;
    bool locked = false;
    bool leftEmpty = false;  // the track holds blocks of the composites asked about and nothing else
};
// Every use of `ids`: composite after composite as given, each one's tracks as the timeline shows them, the uppermost first.
// Nested composites: a composite's use inside another would be one here too, for the dialog, the locks and the deleting below.
std::vector<CompositeUse> usesOf(const Animation& a, const std::vector<int>& ids);
// How many blocks play it.
int blocksOf(const Animation& a, int id);

// What deleting `ids` does: the open one stays, and those played on a locked track; the others go, with every block of theirs.
struct CompositeDeletion {
    std::vector<int> gone;
    std::vector<CompositeUse> uses;  // of those
    int open = 0;                    // the open one, 0 if it isn't one of `ids`
    std::vector<int> locked;
    std::vector<CompositeUse> lockedUses;  // of those, on the locked tracks alone
};
CompositeDeletion deletionOf(const Animation& a, const std::vector<int>& ids);
// Deletes them so. On every track later frames follow, as when frames are deleted, and a track left with none gets an empty frame.
// The playhead stays on its frame, or goes where deleting frames takes it. If all stay: CompositeOpen or TrackLocked.
EditResult<> deleteComposites(DocumentState& s, const std::vector<int>& ids);
// Those of `cells` that aren't blocks: a Frames command passes blocks by (onFrames).
std::vector<FrameCell> ordinaryFrames(const Animation& a, std::vector<FrameCell> cells);

// Composites copied, whole, with the canvas size they fit.
struct CopiedComposites {
    QSize canvas;
    std::vector<CompositeHandle> composites;
    int document = 0;  // the canvas they are from (Document sets it)
};
CopiedComposites copiedComposites(const DocumentState& s, const std::vector<int>& ids);
// Each becomes a composite of the canvas, with layers and frames of its own that share the pixels until painted; on a canvas of
// another size centred, not scaled, and cut at the edges as Canvas Size does. A name the canvas has becomes "Walk copy", "Walk copy
// 2". Duplicate is this with what the canvas has. Returns their ids.
EditResult<std::vector<int>> pasteComposites(DocumentState& s, const CopiedComposites& copied);
// For the frame commands, which copy and paste blocks with frames: one of them made the canvas's (as pasteComposites). Its id.
EditResult<int> adoptComposite(DocumentState& s, const Composite& from, const QSize& canvas);

// Nested composites: the one rule. A block may not go inside a composite: `inside` is whether that is where it would go. Everything
// that puts a block somewhere asks here.
EditResult<> blockMayGo(bool inside);

}
