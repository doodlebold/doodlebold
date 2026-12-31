#pragma once

#include "core/animation/FrameLayers.h"
#include "core/layers/LayerStack.h"

#include <QByteArray>
#include <QRgb>
#include <QSize>
#include <QString>

#include <algorithm>

#include <memory>
#include <optional>
#include <set>
#include <vector>

namespace doodlebold {

// One frame of a track. Its own layers, never another frame's, sit in the document's layer stack while it is its track's frame
// at the playhead; the other frames keep theirs here, in a handle every copy of the state shares (FrameLayers). A frame is shown
// for `hold` beats (the timeline's cells); a beat lasts 1/fps s.
struct AnimationFrame {
    int id = 0;                     // stable while the frame lives, unique across tracks: selection and thumbnails follow it
    FrameHandle layers;             // bottom → top; null while its layers are in the stack, or with none
    LayerId current = kNoLayer;     // the layer that was current when the frame was left
    int hold = 1;
    // Hold Always: only ever a track's last frame, held until the timeline's end, however the other tracks grow or shrink
    // (a background that needn't be given a frame for every frame the other tracks add). normalize works out its `hold`:
    // to the end of the longest track, counting any Hold Always frame there as one beat, so two of them don't lengthen each
    // other; at least one beat. A frame coming after it, or a hold set on it, makes it a plain hold of the length it had.
    bool holdAlways = false;
    // A block: this place on the track plays a composite (Composite::id) for `hold` beats, from its first, starting over as often as
    // fits. It has no layers of its own: `layers` stays null, `current` none. 0: an ordinary frame.
    int composite = 0;

    // A hold set by hand. A Hold Always frame's may be longer, and so may the plain hold it leaves when it stops being one: up to
    // file_limits::kMaxTrackBeats for the whole track.
    static constexpr int kMaxHold = 999;
    // Beats a block may play and a composite may last: 10 minutes at 24 frames a second, far past a loop's use, and small enough
    // that the longest track a file holds (file_limits::kMaxFrames of them) still counts its beats in an int.
    static constexpr int kMaxBlockBeats = 14400;

    bool isBlock() const { return composite != 0; }
    int maxHold() const { return isBlock() ? kMaxBlockBeats : kMaxHold; }  // set by hand
};

// A sound clip in the timeline's sound lane. The file's bytes are kept in the canvas (saved in its .doodle file), so the
// animation plays and exports the same wherever the file goes.
struct SoundClip {
    int id = 0;
    QString name;                             // the file name it came from, e.g. "a.wav"
    std::shared_ptr<const QByteArray> data;   // the file's bytes, as they were
    int startBeat = 0;                        // where its played part starts, in beats from the first frame
    bool muted = false;                       // shown, but not played or exported
    double seconds = 0.0;                     // the file's length
    double trimStart = 0.0;                   // seconds of the file left out at its start
    double trimEnd = 0.0;                     // and at its end
    int track = 0;                            // the id of the sound track it is on; clips on one track never overlap

    // What plays: the file's length less the trimmed parts.
    double playedSeconds() const { return std::max(0.0, seconds - trimStart - trimEnd); }
    double startSeconds(double fps) const { return startBeat / fps; }
    double endSeconds(double fps) const { return startSeconds(fps) + playedSeconds(); }
    bool operator==(const SoundClip& o) const {
        return id == o.id && name == o.name && data == o.data && startBeat == o.startBeat && seconds == o.seconds &&
               trimStart == o.trimStart && trimEnd == o.trimEnd && track == o.track && muted == o.muted;
    }
};

// A video file read at a rate: what Add Video reads its pictures from (VideoFrames, cached on disk while their frames are made),
// and what a file from before a video's pictures were frames of their own named (DoodleFormat: its video track's pictures,
// from `startBeat`, at `opacity`).
struct VideoReference {
    QString path;
    QSize sourceSize;
    double sourceFps = 0.0;
    double seconds = 0.0;        // its length, or its spliced part's
    bool hasSound = false;
    // Add Video's Splice: only the part from `start` seconds into the file, for `seconds`, is read, its sound too. Not spliced, the
    // whole file is read and FFmpeg is told neither, as before there was a Splice.
    bool spliced = false;
    double start = 0.0;
    double fps = 12.0;           // how many of its pictures a second are used: one per beat
    // Every step-th of those pictures is read, each held `step` beats, so a video can be traced on twos or threes with the
    // timeline keeping its rate (and the sound its place): Add Video's lower rate, for a smaller canvas on disk.
    int step = 1;
    // Percent of the size fitted into the canvas that the pictures are read at, then scaled up to that size on the canvas: Add
    // Video's smaller size, softer pictures that pack smaller.
    static constexpr int kFullScale = 100;  // percent: the pictures at the size fitted into the canvas, as before there was a choice
    int scale = kFullScale;
    int startBeat = 0;           // the beat its first picture is under
    int opacity = 40;            // percent
    bool lossless = false;       // the cache keeps PNG pictures instead of JPEG

    int beatCount() const;        // beats at `fps` over its length
    int pictureCount() const;     // pictures read: every step-th of the beats', the last held what is left of them
    // Whether the pictures are those of `o` (the same file read at the same rate), whatever its opacity.
    bool samePictures(const VideoReference& o) const {
        return path == o.path && fps == o.fps && seconds == o.seconds && spliced == o.spliced && start == o.start;
    }
    bool operator==(const VideoReference&) const = default;
};

// How the timeline shows and plays the animation. Changing these is not an undo step.
struct TimelineView {
    bool timelineShown = false;  // the canvas's timeline is open under it while it is the current canvas
    bool onionSkin = true;
    int onionBefore = 1;         // frames before the current one shown as onion skins
    int onionAfter = 1;
    int onionOpacity = 30;       // percent, for the nearest; farther ones fade
    std::set<int> collapsed;     // ids of the tracks folded to a thin row, so a canvas with many tracks stays manageable
    double speed = 1.0;          // Play's speed, times the frame rate: playback only, the frames and export keep their rate
    bool operator==(const TimelineView&) const = default;

    // The speeds the timeline's speed menu offers, shown as "1.0x": 0.25× to 2×,
    // the range video players' speed menus usually offer. Custom … takes any from kMinSpeed to kMaxSpeed (up
    // to ×10; a tenth, the least the field offers, still moves a 12 fps animation about a frame a second).
    static constexpr double kSpeeds[] = {0.25, 0.5, 0.75, 1.0, 1.5, 2.0};
    static constexpr double kMinSpeed = 0.1;
    static constexpr double kMaxSpeed = 10.0;

    // The onion skins' strength, percent, as the Settings dialog and the timeline's slider offer it: below 5 the neighbours
    // can't be told from the paper, above 80 they can't be told from the frame drawn on (the dialog's range since onion
    // skins came; the timeline's slider shares it).
    static constexpr int kMinOnionOpacity = 5;
    static constexpr int kMaxOnionOpacity = 80;
};

// What a track holds: frames to draw on, or sound clips.
enum class TrackKind {
    Frames,
    Sound
};

struct Composite;
// A composite as every copy of the canvas's state and every undo step share it: a value that never changes; an edit makes a new one.
using CompositeHandle = std::shared_ptr<const Composite>;

// A row of the timeline. A frames track: at every beat each shown one shows its frame for that beat, the upper tracks over
// the lower ones (a background on one, a character on another); past its last frame a track keeps showing that frame. A
// sound track holds clips (SoundClip::track). A video added (Add Video) is a frames track like any other, its pictures raster
// layers of its frames. A hidden track shows and plays nothing: a frames track's layers stay out of the stack, a sound track's
// clips are silent. A locked track's frames or clips can't be changed or painted.
struct AnimationTrack {
    int id = 0;
    QString name;
    TrackKind kind = TrackKind::Frames;
    bool hidden = false;
    bool locked = false;
    std::vector<AnimationFrame> frames;  // a frames track's: never empty; none for the others
    int current = 0;                     // the frame whose layers are in the stack; -1 while hidden
    std::vector<LayerId> layers;         // those layers: top-level ids, bottom → top
    // The handle the frame at the playhead was loaded from, and its layers held. Put back unchanged, the frame gets the same
    // handle again, so looking at frames makes none. Holding the layers keeps their tiles shared with the stack's: painting there
    // copies a tile before writing it and never changes the handle's in place. Null when the frame had none.
    FrameHandle loaded;
    FrameLease loadedNodes;
    // On a block, the layers in the stack are copies of what its composite shows (Composites.h): of which one, and at which of its
    // beats. `loadedNodes` are the copies as they were put there: nothing may change them.
    CompositeHandle shown;
    int shownBeat = 0;
    int volume = kFullVolume;            // a sound track's loudness, percent of its clips' own: played and exported so
    int opacity = kFullOpacity;          // a drawn track's, percent: its frame's layers flattened, then drawn so over the tracks below
    int label = 0;                       // its label colour, to sort tracks by (1 … kLabels, the timeline's palette); 0: none
    std::optional<QRgb> colour;  // one of its own, opaque, shown in place of the label's or of none

    // How many label colours a track can have (the timeline's palette, TrackLabels): eight, as many as can be told apart at a
    // glance in a row's strip.
    static constexpr int kLabels = 8;
    // Percent: a sound track's clips as loud as their files. The track's slider goes from silent up to this, not past it,
    // so a clip never plays louder than its file and can't clip (volume was asked for, not a gain).
    static constexpr int kFullVolume = 100;
    // Percent: a drawn track as its layers make it, the default. Below this the track is composited as a folder of its layers
    // at that opacity is (Normal, not Pass Through): flattened first, so its own layers don't show through each other, then faded.
    // A layer of it in a mode, or clipping, then acts only on the track's own layers, not on the tracks below.
    static constexpr int kFullOpacity = 100;

    bool hasFrames() const { return kind != TrackKind::Sound; }  // a drawn track's
    bool isDrawn() const { return kind == TrackKind::Frames; }
    bool faded() const { return isDrawn() && opacity < kFullOpacity; }
    int frameCount() const { return static_cast<int>(frames.size()); }
    int holdOf(int frame) const;
    int startBeat(int frame) const;  // the first beat of `frame`
    int totalBeats() const;
    // The frame at `beat` (0-based); past the end, the last frame: the one to choose, select or edit there. Whether it shows
    // there is showsAt.
    int frameAtBeat(int beat) const;
    // Whether the track shows a frame at `beat`: only within its frames' holds, as the timeline draws them (the owner's rule of
    // 2026-12-13: "if a track has a frame there, it should show; otherwise, it does not show"). Past its end it shows nothing.
    // A Hold Always last frame reaches the timeline's end (normalize sets its hold so), so its track shows to the end.
    bool showsAt(int beat) const { return beat < totalBeats(); }
    // Whether the layers it has in the stack are a block's copies, not a frame's own.
    bool onBlock() const { return current >= 0 && current < frameCount() && frames[static_cast<std::size_t>(current)].isBlock(); }
    int indexOfFrame(int id) const;  // -1 if none
    bool owns(LayerId layer) const { return std::ranges::find(layers, layer) != layers.end(); }  // its frame's own
};

// Frames of one or more tracks kept as one piece, which blocks play (AnimationFrame::composite) as often as they like while its
// frames are held once. Its tracks are drawn ones, their frames all held in handles, none in the stack; at least one is shown.
// Nested composites: none of its frames is a block. Allowing one needs a new file version, a check for loops, and the places marked so.
struct Composite {
    int id = 0;  // stable while it lives, unique in the canvas: blocks name it
    QString name;
    // The label colours a composite is given or can pick: all but the last, Peach (feedback). One that has Peach keeps it.
    static constexpr int kLabels = 7;

    int label = 1;  // its label colour, 1 … AnimationTrack::kLabels
    std::optional<QRgb> colour;  // one of its own, opaque, shown in place of the label's
    std::vector<AnimationTrack> tracks;  // bottom → top; none only while it is open (ParkedTimeline): they are Animation::tracks then

    int beats() const;  // how long it lasts: its longest track's
};

// The timeline a composite was opened from, set aside whole while the composite's tracks are Animation::tracks.
struct ParkedTimeline {
    int composite = 0;  // the open one's id
    int compositeBeats = 1;  // how long it lasted as it was opened: blocks of whole repeats keep their count as it closes
    std::vector<AnimationTrack> tracks;
    int currentTrack = 0;
    int beat = 0;
    int playStart = 0;
    int playEnd = -1;
    std::vector<SoundClip> sounds;
};

// The animation of a canvas. A canvas without tracks is an ordinary picture: one frame, its layers all in the stack.
// The frame-by-index accessors are the current track's: the frames track the timeline's frame commands act on.
struct Animation {
    std::vector<AnimationTrack> tracks;   // bottom → top; empty: an ordinary picture
    int currentTrack = 0;                 // always a frames track
    int beat = 0;                         // the playhead
    double fps = 12.0;
    bool loop = true;
    int playStart = 0;                    // the first beat Play plays and loops from
    int playEnd = -1;                     // the last beat it plays (included); -1: the animation's last beat, as it grows
    std::vector<SoundClip> sounds;
    TimelineView view;
    int nextFrameId = 1;
    int nextSoundId = 1;
    int nextTrackId = 1;
    std::vector<CompositeHandle> composites;  // the canvas's, the oldest first, used by a block or not
    int nextCompositeId = 1;
    std::shared_ptr<const ParkedTimeline> parked;  // while a composite is open; null: the timeline is the canvas's own

    static constexpr double kMinFps = 1.0;
    static constexpr double kMaxFps = 60.0;

    bool isAnimation() const {
        return parked || tracks.size() > 1 ||
               (tracks.size() == 1 &&
                (tracks.front().frames.size() > 1 || (!tracks.front().frames.empty() && tracks.front().frames.front().isBlock())));
    }
    int openComposite() const { return parked ? parked->composite : 0; }  // its id; 0: none is open
    CompositeHandle composite(int id) const;  // null if there is none
    int trackCount() const { return static_cast<int>(tracks.size()); }
    const AnimationTrack* track() const { return tracks.empty() ? nullptr : &tracks[static_cast<std::size_t>(currentTrack)]; }
    int frameCount() const { return tracks.empty() ? 1 : track()->frameCount(); }
    // The current track's frame at the playhead.
    int currentFrame() const { return tracks.empty() ? 0 : track()->frameAtBeat(beat); }
    int holdOf(int frame) const { return tracks.empty() ? 1 : track()->holdOf(frame); }
    int startBeat(int frame) const { return tracks.empty() ? 0 : track()->startBeat(frame); }
    int totalBeats() const;  // the longest track's
    int frameAtBeat(int at) const { return tracks.empty() ? 0 : track()->frameAtBeat(at); }
    int indexOfFrame(int id) const { return tracks.empty() ? -1 : track()->indexOfFrame(id); }
    int frameId(int frame) const;
    int trackOfLayer(LayerId id) const;  // the track that has it in the stack, as its frame's layer; -1 if none
    int indexOfTrack(int id) const;
    // Whether a clip plays: not muted, and its track shown.
    bool heard(const SoundClip& clip) const;
    // How loud a clip plays, 0 … 1 of its file: its sound track's volume.
    double gainOf(const SoundClip& clip) const;
    // Whether the track holding the layer (by its top-level layer) or the clip is locked.
    bool lockedLayer(LayerId topLevel) const;
    bool lockedSound(const SoundClip& clip) const;
    double seconds() const { return totalBeats() / fps; }
    // The play range as beats inside the animation: first … last, both included.
    int playFirst() const;
    int playLast() const;
};

}
