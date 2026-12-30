#include "core/animation/AnimationOps.h"

#include "core/animation/Composites.h"
#include "core/animation/FrameStore.h"
#include "core/animation/StackFrames.h"
#include "core/io/FileLimits.h"
#include "core/document/LayerOps.h"
#include "core/layers/Compositor.h"

#include <QFileInfo>

#include <algorithm>
#include <functional>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>
#include <numeric>
#include <ranges>
#include <set>

namespace doodlebold::animation_ops {

namespace {

using Failure = EditResult<>;

// The same layer with nothing drawn on it: its name and settings, no pixels, mask or text.
LayerNode blankCopy(LayerStack& stack, const LayerNode& n, std::map<LayerId, LayerId>& renamed) {
    LayerNode out;
    out.props = n.props;
    if (out.props.kind == LayerKind::Text)
        out.props.kind = LayerKind::Raster;
    out.props.id = stack.allocateId();
    renamed[n.props.id] = out.props.id;
    if (!n.isFolder())  // a folder has no picture: a file reads it back without one, and a save compares the two
        out.pixels = TiledImage(stack.size());
    for (const LayerNode& c : n.children)
        out.children.push_back(blankCopy(stack, c, renamed));
    return out;
}

bool overlaps(const SoundClip& a, const SoundClip& b, double fps) {
    constexpr double kTouching = 1e-6;  // one clip ending where the next starts
    return a.startSeconds(fps) < b.endSeconds(fps) - kTouching && b.startSeconds(fps) < a.endSeconds(fps) - kTouching;
}

// Whether `clip` overlaps no other clip on its track.
bool fits(const Animation& a, const SoundClip& clip) {
    return std::ranges::none_of(a.sounds,
                                [&](const SoundClip& o) { return o.id != clip.id && o.track == clip.track && overlaps(o, clip, a.fps); });
}

SoundClip* findSound(Animation& a, int id) {
    const auto it = std::ranges::find_if(a.sounds, [id](const SoundClip& c) { return c.id == id; });
    return it != a.sounds.end() ? &*it : nullptr;
}

// The beat nearest `beat` where `clip` fits on its track: `beat` itself, or right after or right before a clip in the way.
std::optional<int> nearestFreeBeat(const Animation& a, SoundClip clip, int beat) {
    std::vector<int> tries{beat};
    const double length = clip.playedSeconds() * a.fps;
    for (const SoundClip& o : a.sounds) {
        if (o.id == clip.id || o.track != clip.track)
            continue;
        tries.push_back(static_cast<int>(std::ceil(o.endSeconds(a.fps) * a.fps - 1e-6)));
        tries.push_back(static_cast<int>(std::floor(o.startBeat - length + 1e-6)));
    }
    std::ranges::stable_sort(tries, [beat](int x, int y) { return std::abs(x - beat) < std::abs(y - beat); });
    for (int t : tries) {
        clip.startBeat = t;
        if (t >= 0 && fits(a, clip))
            return t;
    }
    return std::nullopt;
}

// A clip that overlaps an earlier one on its track (after the frame rate changed) goes to a new sound track over that one.
void separateSounds(Animation& a) {
    for (std::size_t i = 0; i < a.sounds.size(); ++i) {
        const SoundClip& clip = a.sounds[i];
        const auto inTheWay = [&](const SoundClip& o) { return o.track == clip.track && overlaps(o, clip, a.fps); };
        if (std::none_of(a.sounds.begin(), a.sounds.begin() + std::ptrdiff_t(i), inTheWay))
            continue;
        AnimationTrack t;
        t.id = a.nextTrackId++;
        t.kind = TrackKind::Sound;
        t.name = clip.name;
        t.current = -1;
        const int below = a.indexOfTrack(clip.track);
        a.tracks.insert(a.tracks.begin() + below + 1, std::move(t));
        if (a.currentTrack > below)
            ++a.currentTrack;
        a.sounds[i].track = a.tracks[static_cast<std::size_t>(below + 1)].id;
    }
}

// separateSounds on the canvas's own timeline: the one set aside, with its clips, while a composite is open.
void separateCanvasSounds(Animation& a) {
    if (!a.parked)
        return separateSounds(a);
    ParkedTimeline parked = *a.parked;
    Animation canvas;
    canvas.fps = a.fps;
    canvas.nextTrackId = a.nextTrackId;
    canvas.tracks = std::move(parked.tracks);
    canvas.currentTrack = parked.currentTrack;
    canvas.sounds = std::move(parked.sounds);
    separateSounds(canvas);
    a.nextTrackId = canvas.nextTrackId;
    parked.tracks = std::move(canvas.tracks);
    parked.currentTrack = canvas.currentTrack;
    parked.sounds = std::move(canvas.sounds);
    a.parked = std::make_shared<const ParkedTimeline>(std::move(parked));
}

// One tile of `color`, made once, so the onion skins built again for the same frames are the same tiles.
TilePtr colourTile(const QColor& color) {
    static std::mutex mutex;
    static std::map<QRgb, TilePtr> tiles;
    const std::scoped_lock lock(mutex);
    TilePtr& tile = tiles[color.rgba()];
    if (!tile) {
        TiledImage one(QSize(Tile::kSize, Tile::kSize));
        one.fill(color);
        tile = one.tileShared(0, 0);
    }
    return tile;
}

// One tile of `color`, shared by every tile of the canvas: a full layer that costs one tile.
TiledImage flatColor(const QSize& size, const QColor& color) {
    const TilePtr tile = colourTile(color);
    TiledImage out(size);
    for (int ty = 0; ty < out.tilesY(); ++ty)
        for (int tx = 0; tx < out.tilesX(); ++tx)
            out.setTile(tx, ty, tile);
    return out;
}

// Each faded track's layers among `kids` (the stack's top level, the tracks' frames installed) put in their track's folder. A
// track's layers are found by id, one run of them a track; what no track holds (the onion skins) stays where it is.
void fadeTracks(const Animation& a, std::vector<LayerNode>& kids) {
    if (std::ranges::none_of(a.tracks, [](const AnimationTrack& t) { return t.faded(); }))
        return;
    std::vector<LayerNode> out;
    out.reserve(kids.size());
    for (std::size_t i = 0; i < kids.size();) {
        const int track = a.trackOfLayer(kids[i].props.id);
        if (track < 0 || !a.tracks[static_cast<std::size_t>(track)].faded()) {
            out.push_back(std::move(kids[i++]));
            continue;
        }
        std::vector<LayerNode> own;
        while (i < kids.size() && a.trackOfLayer(kids[i].props.id) == track)
            own.push_back(std::move(kids[i++]));
        out.push_back(trackFolder(a.tracks[static_cast<std::size_t>(track)], std::move(own)));
    }
    kids = std::move(out);
}

LayerNode onionOf(const DocumentState& s, const std::vector<ShownFrame>& picture, int opacity, const QColor& tint) {
    LayerNode drawing = folderNode(QStringLiteral("frame"), 100, shownLayers(picture));
    LayerNode colour;
    colour.props.name = QStringLiteral("tint");
    colour.props.clipping = true;
    colour.props.opacity = 75;
    colour.pixels = flatColor(s.layers.size(), tint);
    std::vector<LayerNode> parts;
    parts.push_back(std::move(drawing));
    parts.push_back(std::move(colour));
    return folderNode(QStringLiteral("onion"), opacity, std::move(parts));
}

bool currentTrackLocked(const DocumentState& s) {
    return !s.animation.tracks.empty() && s.animation.tracks[static_cast<std::size_t>(s.animation.currentTrack)].locked;
}

bool validFrame(const DocumentState& s, int frame) {
    return frame >= 0 && frame < s.animation.frameCount();
}

// The current track's frames named, in order, without repeats or ones outside it.
std::vector<int> cleaned(const DocumentState& s, std::vector<int> frames) {
    std::ranges::sort(frames);
    frames.erase(std::ranges::unique(frames).begin(), frames.end());
    std::erase_if(frames, [&](int f) { return !validFrame(s, f); });
    return frames;
}

// Drawn tracks shown: at least one stays (the video's doesn't count).
int shownTracks(const Animation& a) {
    return static_cast<int>(
        std::count_if(a.tracks.begin(), a.tracks.end(), [](const AnimationTrack& t) { return t.isDrawn() && !t.hidden; }));
}

int framesTracks(const Animation& a) {
    return static_cast<int>(std::count_if(a.tracks.begin(), a.tracks.end(), [](const AnimationTrack& t) { return t.isDrawn(); }));
}

// The frames track nearest `track` (itself if it is one), for the current track.
int nearestFramesTrack(const Animation& a, int track) {
    for (int d = 0; d < a.trackCount(); ++d)
        for (int t : {track - d, track + d})
            if (t >= 0 && t < a.trackCount() && a.tracks[static_cast<std::size_t>(t)].hasFrames())
                return t;
    return 0;
}

EditResult<> unlessLocked(const DocumentState& s) {
    return currentTrackLocked(s) ? Failure::failure(EditError::TrackLocked) : Failure{};
}

// The track a new top-level layer joins: the one of the nearest track layer under it, else over it, else the current track (or
// the first shown one). A layer made in a frame always has a layer of that frame's track under it, so it joins that frame; one dropped at the very bottom stays in the lowest track.
int trackForNewLayer(const DocumentState& s, std::size_t at) {
    const Animation& a = s.animation;
    const std::vector<LayerNode>& kids = s.layers.root().children;
    for (std::size_t i = at; i-- > 0;)
        if (const int t = a.trackOfLayer(kids[i].props.id); t >= 0)
            return t;
    for (std::size_t i = at + 1; i < kids.size(); ++i)
        if (const int t = a.trackOfLayer(kids[i].props.id); t >= 0)
            return t;
    if (!a.tracks[static_cast<std::size_t>(a.currentTrack)].hidden)
        return a.currentTrack;
    for (std::size_t i = 0; i < a.tracks.size(); ++i)
        if (a.tracks[i].hasFrames() && !a.tracks[i].hidden)
            return static_cast<int>(i);
    return a.currentTrack;
}

// The ids a track has in the stack, in the stack's order.
void reorderTrackLayers(DocumentState& s) {
    for (AnimationTrack& t : s.animation.tracks) {
        std::vector<LayerId> ordered;
        for (const LayerNode& n : topLevel(s))
            if (t.owns(n.props.id))
                ordered.push_back(n.props.id);
        t.layers = std::move(ordered);
    }
}

// The current track's frame `frame`'s layers, copied (deep: new ids) or blank.
FrameNodes copiedLayers(DocumentState& s, int frame, bool blank, LayerId& current) {
    const AnimationTrack& t = currentTrack(s);
    std::map<LayerId, LayerId> renamed;
    FrameNodes out;
    for (const LayerNode* n : ownLayers(s, s.animation.currentTrack, frame))
        out.push_back(blank ? blankCopy(s.layers, *n, renamed) : deepCopy(s.layers, *n, renamed));
    const LayerId was = t.current == frame ? rememberedLayer(s, t) : t.frames[static_cast<std::size_t>(frame)].current;
    const auto it = renamed.find(was);
    current = it != renamed.end() ? it->second : out.empty() ? kNoLayer : out.back().props.id;
    return out;
}

// A copy of a block on a track: it plays the same composite, so there are no layers to copy.
AnimationFrame blockCopy(Animation& a, const AnimationFrame& from) {
    AnimationFrame f = makeFrame(a);
    f.composite = from.composite;
    f.hold = from.hold;
    return f;
}

// The current track's `frames`, in their order, copied `times` times over after the last of them (duplicateFrames: once). The
// playhead goes to the first copy of the frame it was on, or else to the first copy. Returns its index.
EditResult<int> copyFramesAfter(DocumentState& s, std::vector<int> frames, int times) {
    ensureFrames(s);
    if (currentTrackLocked(s))
        return EditResult<int>::failure(EditError::TrackLocked);
    frames = cleaned(s, std::move(frames));
    if (frames.empty())
        return EditResult<int>::failure(EditError::NoSuchFrame);
    Animation& a = s.animation;
    const int wasCurrent = a.currentFrame();
    std::vector<AnimationFrame> copies(frames.size() * static_cast<std::size_t>(times));
    int target = 0;
    for (std::size_t i = 0; i < frames.size(); ++i) {
        if (frames[i] == wasCurrent)
            target = static_cast<int>(i);
        if (const AnimationFrame& from = currentTrack(s).frames[static_cast<std::size_t>(frames[i])]; from.isBlock()) {
            for (std::size_t at = i; at < copies.size(); at += frames.size())
                copies[at] = blockCopy(a, from);
            continue;
        }
        const OwnLayers held = ownLayers(s, frames[i]);  // read back from the frame store once for all its copies
        for (std::size_t at = i; at < copies.size(); at += frames.size()) {
            AnimationFrame& f = copies[at] = makeFrame(a);
            f.hold = currentTrack(s).holdOf(frames[i]);
            f.layers = FrameLayers::make(copiedLayers(s, frames[i], false, f.current));
        }
    }
    AnimationTrack& t = currentTrack(s);
    stashTrack(s, t);
    const int at = frames.back() + 1;
    t.frames.insert(t.frames.begin() + at, std::make_move_iterator(copies.begin()), std::make_move_iterator(copies.end()));
    a.beat = t.startBeat(at + target);
    install(s);
    chooseTrackLayer(s);
    return at + target;
}

}

void ensureFrames(DocumentState& s) {
    Animation& a = s.animation;
    if (!a.tracks.empty())
        return;
    AnimationTrack t = makeTrack(s);
    AnimationFrame f = makeFrame(a);
    f.current = s.current;
    t.frames.push_back(std::move(f));
    t.current = 0;
    for (const LayerNode& n : s.layers.root().children)
        t.layers.push_back(n.props.id);
    a.tracks.push_back(std::move(t));
    a.currentTrack = 0;
    a.beat = 0;
}

namespace {

// Every clip has a sound track: files from before sound clips were tracks, and the edits that add them, end up the same.
void keepMediaTracks(DocumentState& s) {
    Animation& a = s.animation;
    for (SoundClip& c : a.sounds) {
        const int t = a.indexOfTrack(c.track);
        if (t >= 0 && a.tracks[static_cast<std::size_t>(t)].kind == TrackKind::Sound)
            continue;
        AnimationTrack sound;
        sound.id = a.nextTrackId++;
        sound.kind = TrackKind::Sound;
        sound.name = c.name;
        sound.current = -1;
        c.track = sound.id;
        a.tracks.push_back(std::move(sound));
    }
}

}

// The frame in the stack that holds the current layer remembers it at once, not only when the frame leaves the stack. Its
// track's frame may stay in the stack while another track's layer is used, and a new frame copies the remembered layer:
// with the record left from when the frame came in, going back to that track or making a frame picked its top layer
// instead of the one in use (feedback: "It always resets to the first layer").
void noteCurrentLayer(DocumentState& s) {
    for (const LayerNode& n : s.layers.root().children) {
        if (!contains(n, s.current))
            continue;
        if (const int t = s.animation.trackOfLayer(n.props.id); t >= 0) {
            AnimationTrack& track = s.animation.tracks[static_cast<std::size_t>(t)];
            if (track.current >= 0 && !track.onBlock())
                track.frames[static_cast<std::size_t>(track.current)].current = s.current;
        }
        return;
    }
}

namespace {

// Where a track ends with any Hold Always frame of it counted as one beat.
int plainEnd(const AnimationTrack& t) {
    if (t.frames.empty())
        return 0;
    const AnimationFrame& last = t.frames.back();
    return t.startBeat(t.frameCount() - 1) + (last.holdAlways ? 1 : last.hold);
}

}

void resolveHoldAlways(std::vector<AnimationTrack>& tracks) {
    int end = 1;
    for (AnimationTrack& t : tracks) {
        for (int i = 0; i + 1 < t.frameCount(); ++i) {
            AnimationFrame& f = t.frames[static_cast<std::size_t>(i)];
            if (std::exchange(f.holdAlways, false) && f.isBlock())
                f.hold = std::min(f.hold, AnimationFrame::kMaxBlockBeats);
        }
        if (t.hasFrames())
            end = std::max(end, plainEnd(t));
    }
    for (AnimationTrack& t : tracks)
        if (!t.frames.empty() && t.frames.back().holdAlways)
            t.frames.back().hold = std::max(1, end - t.startBeat(t.frameCount() - 1));
}

void normalize(DocumentState& s) {
    Animation& a = s.animation;
    if (a.tracks.empty())
        return;
    keepMediaTracks(s);
    resolveHoldAlways(a.tracks);
    a.currentTrack = nearestFramesTrack(a, std::clamp(a.currentTrack, 0, a.trackCount() - 1));
    const std::vector<LayerNode>& kids = topLevel(s);
    const auto isTop = [&](LayerId id) { return std::ranges::any_of(kids, [id](const LayerNode& n) { return n.props.id == id; }); };
    for (AnimationTrack& t : a.tracks)
        std::erase_if(t.layers, [&](LayerId id) { return !isTop(id); });
    for (std::size_t i = 0; i < kids.size(); ++i) {
        const LayerId id = kids[i].props.id;
        if (a.trackOfLayer(id) < 0)
            a.tracks[static_cast<std::size_t>(trackForNewLayer(s, i))].layers.push_back(id);
    }
    install(s);  // a track ended at the playhead out of the stack: a file keeps its last frame there (withEndedTracksLoaded)
    reorderTrackLayers(s);
    noteCurrentLayer(s);
}

bool hasEndedTracks(const DocumentState& s) {
    return std::ranges::any_of(s.animation.tracks, [](const AnimationTrack& t) { return t.hasFrames() && !t.hidden && t.current < 0; });
}

DocumentState withEndedTracksLoaded(DocumentState s) {
    for (AnimationTrack& t : s.animation.tracks)
        if (t.hasFrames() && !t.hidden && t.current < 0 && t.frameCount() > 0)
            loadTrack(s, t, t.frameCount() - 1);
    arrange(s);
    keepCurrentLayer(s);  // with every shown track ended there was none, and readers refuse a file without one
    return s;
}

bool putAwayStrayLayers(DocumentState& s, AnimationTrack& t) {
    AnimationFrame& f = t.frames[static_cast<std::size_t>(t.frameAtBeat(s.animation.beat))];
    FrameNodes nodes;
    if (f.layers) {
        const FrameLease own = f.layers->peek();  // null for pixels that can't be read, where read() would give blank layers
        if (!own)
            return false;
        nodes = *own;
    }
    std::vector<LayerNode>& kids = topLevel(s);
    const auto stray = std::ranges::stable_partition(kids, [&](const LayerNode& n) { return !t.owns(n.props.id); }).begin();
    if (std::any_of(stray, kids.end(), [&](const LayerNode& n) { return contains(n, s.current); }))
        f.current = s.current;
    nodes.insert(nodes.end(), std::make_move_iterator(stray), std::make_move_iterator(kids.end()));
    kids.erase(stray, kids.end());
    f.layers = FrameLayers::make(std::move(nodes));
    t.layers.clear();
    return true;
}

void followLayer(DocumentState& s, LayerId id) {
    for (const LayerNode& n : s.layers.root().children)
        if (contains(n, id))
            if (const int t = s.animation.trackOfLayer(n.props.id); t >= 0)
                s.animation.currentTrack = t;
    noteCurrentLayer(s);
}

EditResult<> goTo(DocumentState& s, int frame) {
    if (!validFrame(s, frame))
        return Failure::failure(EditError::NoSuchFrame);
    if (s.animation.tracks.empty() || frame == s.animation.currentFrame())
        return Failure::failure(EditError::NoChange);
    s.animation.beat = currentTrack(s).startBeat(frame);
    install(s);
    chooseTrackLayer(s);
    return {};
}

EditResult<> goToBeat(DocumentState& s, int beat) {
    beat = std::max(0, beat);
    if (s.animation.tracks.empty() || beat == s.animation.beat)
        return Failure::failure(EditError::NoChange);
    const int before = s.animation.currentFrame();
    s.animation.beat = beat;
    install(s);
    if (s.animation.currentFrame() != before)
        chooseTrackLayer(s);
    return {};
}

EditResult<> goToCell(DocumentState& s, int track, int frame) {
    if (!isFramesTrack(s, track) || frame < 0 || frame >= s.animation.tracks[static_cast<std::size_t>(track)].frameCount())
        return Failure::failure(EditError::NoSuchFrame);
    Animation& a = s.animation;
    const LayerId wasLayer = s.current;
    const int wasTrack = a.currentTrack, wasBeat = a.beat;
    a.currentTrack = track;
    // Onto the frame: also when the track has ended at the playhead, so the frame chosen shows (AnimationTrack::showsAt).
    if (currentTrack(s).frameAtBeat(a.beat) != frame || !currentTrack(s).showsAt(a.beat))
        a.beat = currentTrack(s).startBeat(frame);
    install(s);
    if (a.trackOfLayer(s.current) != track)
        chooseTrackLayer(s);
    const bool same = a.currentTrack == wasTrack && a.beat == wasBeat && s.current == wasLayer;
    return same ? Failure::failure(EditError::NoChange) : Failure{};
}

EditResult<int> newFrame(DocumentState& s) {
    ensureFrames(s);
    if (currentTrackLocked(s))
        return EditResult<int>::failure(EditError::TrackLocked);
    Animation& a = s.animation;
    const int from = a.currentFrame();
    AnimationFrame f = blankFrame(s);
    AnimationTrack& t = currentTrack(s);
    // On a track ended at the playhead, the new frame goes after its last one and holds through the playhead, which stays: it
    // shows where the user is (the owner's answer of 2026-12-13).
    const bool ended = !t.showsAt(a.beat);
    if (ended)
        f.hold = std::clamp(a.beat - t.totalBeats() + 1, 1, AnimationFrame::kMaxHold);
    stashTrack(s, t);
    t.frames.insert(t.frames.begin() + from + 1, std::move(f));
    if (!ended)
        a.beat = t.startBeat(from + 1);
    install(s);
    chooseTrackLayer(s);
    return from + 1;
}

EditResult<int> duplicateFrames(DocumentState& s, std::vector<int> frames) {
    return copyFramesAfter(s, std::move(frames), 1);
}

bool holdsBlock(const Animation& a, const std::vector<int>& frames) {
    return a.track() && std::ranges::any_of(frames, [&a](int f) { return a.track()->frames[static_cast<std::size_t>(f)].isBlock(); });
}

EditResult<> deleteFrames(DocumentState& s, std::vector<int> frames) {
    if (auto locked = unlessLocked(s); !locked)
        return locked;
    frames = cleaned(s, std::move(frames));
    if (frames.empty())
        return Failure::failure(EditError::NoSuchFrame);
    if (static_cast<int>(frames.size()) >= s.animation.frameCount() && !holdsBlock(s.animation, frames))
        return Failure::failure(EditError::LastFrame);
    Animation& a = s.animation;
    AnimationTrack& t = currentTrack(s);
    const int current = a.currentFrame();
    // The frame to show afterwards: the current one if it stays, else the first one after it that stays, else the last one left.
    int keepId = t.frames[static_cast<std::size_t>(current)].id;
    if (std::ranges::binary_search(frames, current)) {
        keepId = 0;
        for (int i = current + 1; i < t.frameCount() && !keepId; ++i)
            if (!std::ranges::binary_search(frames, i))
                keepId = t.frames[static_cast<std::size_t>(i)].id;
    }
    stashTrack(s, t);
    for (int& frame : std::views::reverse(frames))
        t.frames.erase(t.frames.begin() + frame);
    keepOneFrame(s, t);
    const int keep = keepId ? t.indexOfFrame(keepId) : t.frameCount() - 1;
    a.beat = t.startBeat(keep);
    install(s);
    chooseTrackLayer(s);
    normalize(s);
    return {};
}

CopiedFrames copiedFrames(const DocumentState& s, std::vector<int> frames) {
    const Animation& a = s.animation;
    CopiedFrames out{s.layers.size(), {}, {}, 0};
    if (a.track() && !a.track()->isDrawn())
        return out;
    for (const int frame : cleaned(s, std::move(frames))) {
        AnimationFrame f;
        f.hold = a.holdOf(frame);
        if (const int id = a.track() ? a.track()->frames[static_cast<std::size_t>(frame)].composite : 0; id != 0) {
            f.composite = id;
            if (std::ranges::none_of(out.composites, [id](const CompositeHandle& c) { return c->id == id; }))
                out.composites.push_back(a.composite(id));
            out.frames.push_back(std::move(f));
            continue;
        }
        FrameNodes nodes;
        for (const LayerNode* n : ownLayers(s, frame))
            nodes.push_back(*n);  // shares tiles until either side is painted
        f.layers = FrameLayers::make(std::move(nodes));
        const AnimationTrack* t = a.track();
        f.current = !t ? s.current : t->current == frame ? rememberedLayer(s, *t) : t->frames[static_cast<std::size_t>(frame)].current;
        out.frames.push_back(std::move(f));
    }
    return out;
}

EditResult<int> pasteFrames(DocumentState& s, const CopiedFrames& copied, int after, bool sameCanvas) {
    ensureFrames(s);
    if (copied.frames.empty() || !validFrame(s, after))
        return EditResult<int>::failure(EditError::NoSuchFrame);
    if (!currentTrack(s).isDrawn())
        return EditResult<int>::failure(EditError::NoSuchTrack);
    if (currentTrackLocked(s))
        return EditResult<int>::failure(EditError::TrackLocked);
    Animation& a = s.animation;
    // Nested composites: allowed inside an open one unless a block plays that one.
    if (auto may = blockMayGo(a.parked && !copied.composites.empty()); !may)
        return EditResult<int>::failure(may.error());
    if (copied.canvas != s.layers.size() && !std::ranges::all_of(copied.frames, &AnimationFrame::isBlock))
        return EditResult<int>::failure(EditError::SizeMismatch);
    // The composites the blocks play here: the same ones, unless they were copied from another canvas or have gone since.
    std::map<int, int> played;
    for (const CompositeHandle& c : copied.composites) {
        if (sameCanvas && a.composite(c->id)) {
            played[c->id] = c->id;
            continue;
        }
        const EditResult<int> added = adoptComposite(s, *c, copied.canvas);
        if (!added)
            return added;
        played[c->id] = added.value();
    }
    std::vector<AnimationFrame> copies;
    for (const AnimationFrame& from : copied.frames) {
        if (from.isBlock()) {
            copies.push_back(blockCopy(a, from));
            copies.back().composite = played.at(from.composite);
            continue;
        }
        AnimationFrame f = makeFrame(a);
        f.hold = from.hold;
        std::map<LayerId, LayerId> renamed;
        FrameNodes nodes;
        if (from.layers)
            for (const FrameLease held = from.layers->read(); const LayerNode& n : *held)
                nodes.push_back(deepCopy(s.layers, n, renamed));
        layer_ops::relight(nodes, s.globalLight);  // a canvas they were copied from may have another
        const auto it = renamed.find(from.current);
        f.current = it != renamed.end() ? it->second : nodes.empty() ? kNoLayer : nodes.back().props.id;
        f.layers = FrameLayers::make(std::move(nodes));
        copies.push_back(std::move(f));
    }
    AnimationTrack& t = currentTrack(s);
    stashTrack(s, t);
    const int at = after + 1;
    t.frames.insert(t.frames.begin() + at, std::make_move_iterator(copies.begin()), std::make_move_iterator(copies.end()));
    a.beat = t.startBeat(at);
    install(s);
    chooseTrackLayer(s);
    return at;
}

EditResult<> keepOnly(DocumentState& s) {
    Animation& a = s.animation;
    if (a.tracks.empty())
        return Failure::failure(EditError::NoChange);
    if (a.parked)
        return Failure::failure(EditError::CompositeOpen);  // the timeline set aside would go unseen
    if (topLevel(s).empty())
        return Failure::failure(EditError::LastLayer);  // past every track's end
    // What the playhead shows is in the stack already, and stays as ordinary layers; a block's copies become the canvas's own.
    std::map<LayerId, LayerId> renamed;
    for (AnimationTrack& t : a.tracks)
        if (t.onBlock())
            for (LayerId& id : t.layers) {
                reassignIds(s.layers, *s.layers.find(id), &renamed);
                id = renamed.at(id);
            }
    if (const auto own = renamed.find(s.current); own != renamed.end())
        s.current = own->second;
    // The tracks go, and their opacity with them: a faded one's layers stay in the folder they were shown in.
    fadeTracks(a, topLevel(s));
    bool folders = false;
    for (LayerNode& n : topLevel(s))
        if (n.props.id == kNoLayer) {
            n.props.id = s.layers.allocateId();
            folders = true;
        }
    // A block's faded tracks brought folders of their own, so every layer is looked at, not those in the new ones alone.
    if (std::ranges::any_of(topLevel(s), [](const LayerNode& n) { return LayerStack::folderLevels(n) > LayerStack::kMaxFolderLevels; }))
        return Failure::failure(EditError::FoldersTooDeep);
    const Animation old = a;
    a = Animation{};
    a.fps = old.fps;
    a.loop = old.loop;
    a.view = old.view;
    a.nextFrameId = old.nextFrameId;
    a.nextSoundId = old.nextSoundId;
    a.nextTrackId = old.nextTrackId;
    a.nextCompositeId = old.nextCompositeId;
    // The blocks' copies count now (layersAndFolders), a composite on several tracks once for each, and so do the tracks' folders.
    return (renamed.empty() && !folders) || layersAndFolders(s) <= file_limits::kMaxLayers
               ? Failure{}
               : Failure::failure(EditError::MoreLayersThanAFile);
}

EditResult<> changeHold(DocumentState& s, std::vector<int> frames, int delta) {
    if (auto locked = unlessLocked(s); !locked)
        return locked;
    frames = cleaned(s, std::move(frames));
    if (frames.empty())
        return Failure::failure(EditError::NoSuchFrame);
    ensureFrames(s);
    const int stayOn = s.animation.frameId(s.animation.currentFrame());
    bool changed = false;
    for (int f : frames) {
        AnimationFrame& frame = currentTrack(s).frames[static_cast<std::size_t>(f)];
        const int next = std::clamp(frame.hold + delta, 1, frame.maxHold());
        changed = changed || next != frame.hold;
        frame.hold = next;
        frame.holdAlways = false;  // a hold set on it
    }
    if (!changed)
        return Failure::failure(EditError::NoChange);
    stayOnFrame(s, stayOn);
    install(s);
    return {};
}

EditResult<> setHold(DocumentState& s, int frame, int hold) {
    return setHolds(s, {frame}, hold);
}

EditResult<> setHolds(DocumentState& s, std::vector<int> frames, int hold) {
    if (auto locked = unlessLocked(s); !locked)
        return locked;
    frames = cleaned(s, std::move(frames));
    if (frames.empty())
        return Failure::failure(EditError::NoSuchFrame);
    ensureFrames(s);
    const int stayOn = s.animation.frameId(s.animation.currentFrame());
    bool changed = false;
    for (int f : frames) {
        AnimationFrame& frame = currentTrack(s).frames[static_cast<std::size_t>(f)];
        const bool wasAlways = std::exchange(frame.holdAlways, false);  // a hold set on it
        const int wanted = std::clamp(hold, 1, frame.maxHold());
        changed = std::exchange(frame.hold, wanted) != wanted || wasAlways || changed;
    }
    if (!changed)
        return Failure::failure(EditError::NoChange);
    stayOnFrame(s, stayOn);
    install(s);
    return {};
}

EditResult<> setHoldAlways(DocumentState& s, int frame, bool always) {
    if (auto locked = unlessLocked(s); !locked)
        return locked;
    ensureFrames(s);
    AnimationTrack& t = currentTrack(s);
    if (frame != t.frameCount() - 1)
        return Failure::failure(EditError::NoSuchFrame);  // a last frame's alone
    if (std::exchange(t.frames.back().holdAlways, always) == always)
        return Failure::failure(EditError::NoChange);
    const int stayOn = s.animation.frameId(s.animation.currentFrame());
    resolveHoldAlways(s.animation.tracks);
    stayOnFrame(s, stayOn);
    install(s);
    return {};
}

namespace {

// A track's frames moved, keeping their order, to index `to` among those that stay; its layers out of the stack (installed
// again after). Whether any moved.
bool reorderFrames(DocumentState& s, AnimationTrack& t, const std::vector<int>& frames, int to) {
    std::vector<int> before;
    before.reserve(t.frames.size());
    for (const AnimationFrame& f : t.frames)
        before.push_back(f.id);
    stashTrack(s, t);
    std::vector<AnimationFrame> moving, staying;
    for (int i = 0; i < t.frameCount(); ++i)
        (std::ranges::binary_search(frames, i) ? moving : staying).push_back(std::move(t.frames[static_cast<std::size_t>(i)]));
    to = std::clamp(to, 0, static_cast<int>(staying.size()));
    staying.insert(staying.begin() + to, std::make_move_iterator(moving.begin()), std::make_move_iterator(moving.end()));
    t.frames = std::move(staying);
    return !std::ranges::equal(before, t.frames, [](int id, const AnimationFrame& f) { return id == f.id; });
}

}

EditResult<> moveFrames(DocumentState& s, std::vector<int> frames, int to) {
    if (s.animation.tracks.empty()) {
        if (cleaned(s, std::move(frames)).empty())
            return Failure::failure(EditError::NoSuchFrame);
        return Failure::failure(EditError::NoChange);
    }
    return moveFrameGroups(s, {FrameMove{s.animation.currentTrack, std::move(frames), to}});
}

EditResult<> moveFrameGroups(DocumentState& s, const std::vector<FrameMove>& moves) {
    Animation& a = s.animation;
    std::vector<FrameMove> valid;
    for (FrameMove m : moves) {
        if (!isFramesTrack(s, m.track))
            continue;
        const int count = a.tracks[static_cast<std::size_t>(m.track)].frameCount();
        std::ranges::sort(m.frames);
        m.frames.erase(std::ranges::unique(m.frames).begin(), m.frames.end());
        std::erase_if(m.frames, [count](int f) { return f < 0 || f >= count; });
        if (!m.frames.empty())
            valid.push_back(std::move(m));
    }
    if (valid.empty())
        return Failure::failure(EditError::NoSuchFrame);
    if (std::ranges::any_of(valid, [&](const FrameMove& m) { return a.tracks[static_cast<std::size_t>(m.track)].locked; }))
        return Failure::failure(EditError::TrackLocked);
    const int currentId = a.frameId(a.currentFrame());
    bool changed = false;
    for (const FrameMove& m : valid)
        changed = reorderFrames(s, a.tracks[static_cast<std::size_t>(m.track)], m.frames, m.to) || changed;
    a.beat = currentTrack(s).startBeat(currentTrack(s).indexOfFrame(currentId));
    install(s);
    return changed ? Failure{} : Failure::failure(EditError::NoChange);
}

namespace {

// The frames named by `from` (each track's in order, the lower tracks first), taken out of their tracks.
std::vector<AnimationFrame> takeFrames(Animation& a, const std::vector<FrameMove>& from) {
    std::vector<FrameMove> sorted = from;
    std::ranges::sort(sorted, {}, &FrameMove::track);
    std::vector<AnimationFrame> out;
    for (FrameMove& m : sorted) {
        AnimationTrack& t = a.tracks[static_cast<std::size_t>(m.track)];
        std::ranges::sort(m.frames);
        m.frames.erase(std::ranges::unique(m.frames).begin(), m.frames.end());
        for (const int f : m.frames)
            out.push_back(std::move(t.frames[static_cast<std::size_t>(f)]));
        for (const int f : std::views::reverse(m.frames))
            t.frames.erase(t.frames.begin() + f);
    }
    return out;
}

bool drawnAndValid(const Animation& a, const FrameMove& m) {
    if (m.track < 0 || m.track >= a.trackCount() || !a.tracks[static_cast<std::size_t>(m.track)].isDrawn())
        return false;
    const int count = a.tracks[static_cast<std::size_t>(m.track)].frameCount();
    return std::ranges::all_of(m.frames, [count](int f) { return f >= 0 && f < count; });
}

}

EditResult<> moveFramesToTrack(DocumentState& s, const std::vector<FrameMove>& from, int track, int to) {
    Animation& a = s.animation;
    if (!validTrack(s, track) || !a.tracks[static_cast<std::size_t>(track)].isDrawn() ||
        !std::ranges::all_of(from, [&](const FrameMove& m) { return drawnAndValid(a, m); }))
        return Failure::failure(EditError::NoSuchTrack);  // a sound track's
    if (std::ranges::all_of(from, [](const FrameMove& m) { return m.frames.empty(); }))
        return Failure::failure(EditError::NoSuchFrame);
    const auto locked = [&](int t) { return a.tracks[static_cast<std::size_t>(t)].locked; };
    if (locked(track) || std::ranges::any_of(from, [&](const FrameMove& m) { return locked(m.track); }))
        return Failure::failure(EditError::TrackLocked);
    for (AnimationTrack& t : a.tracks)
        stashTrack(s, t);
    const int targetId = a.tracks[static_cast<std::size_t>(track)].id;
    std::vector<AnimationFrame> moving = takeFrames(a, from);
    const int firstId = moving.front().id;
    AnimationTrack& target = a.tracks[static_cast<std::size_t>(track)];
    to = std::clamp(to, 0, target.frameCount());
    target.frames.insert(target.frames.begin() + to, std::make_move_iterator(moving.begin()), std::make_move_iterator(moving.end()));
    std::erase_if(a.tracks, [](const AnimationTrack& t) { return t.isDrawn() && t.frames.empty(); });  // emptied: they go
    if (shownTracks(a) == 0)
        return Failure::failure(EditError::LastShownTrack);
    a.currentTrack = a.indexOfTrack(targetId);
    a.beat = currentTrack(s).startBeat(currentTrack(s).indexOfFrame(firstId));
    install(s);
    chooseTrackLayer(s);
    return {};
}

EditResult<int> addTrack(DocumentState& s) {
    ensureFrames(s);
    Animation& a = s.animation;
    AnimationTrack t = makeTrack(s);
    t.frames.push_back(blankFrame(s));
    const int at = a.currentTrack + 1;
    a.tracks.insert(a.tracks.begin() + at, std::move(t));
    a.currentTrack = at;
    a.beat = 0;  // its one frame, of one beat (the owner's answer of 2026-12-13: it doesn't hold up to the playhead)
    install(s);
    chooseTrackLayer(s);
    return at;
}

EditResult<int> duplicateTrack(DocumentState& s, int track) {
    Animation& a = s.animation;
    if (!validTrack(s, track) || !a.tracks[static_cast<std::size_t>(track)].isDrawn())
        return EditResult<int>::failure(EditError::NoSuchTrack);
    AnimationTrack copy = makeTrack(s);
    const AnimationTrack& from = a.tracks[static_cast<std::size_t>(track)];
    copy.name = QStringLiteral("%1 copy").arg(from.name);
    copy.hidden = from.hidden;
    copy.label = from.label;
    copy.colour = from.colour;
    copy.opacity = from.opacity;
    for (int i = 0; i < from.frameCount(); ++i) {
        if (const AnimationFrame& block = from.frames[static_cast<std::size_t>(i)]; block.isBlock()) {
            copy.frames.push_back(blockCopy(a, block));
            copy.frames.back().holdAlways = block.holdAlways;
            continue;
        }
        AnimationFrame f = makeFrame(a);
        f.hold = from.frames[static_cast<std::size_t>(i)].hold;
        f.holdAlways = from.frames[static_cast<std::size_t>(i)].holdAlways;
        std::map<LayerId, LayerId> renamed;
        FrameNodes nodes;
        for (const LayerNode* n : ownLayers(s, track, i))
            nodes.push_back(deepCopy(s.layers, *n, renamed));
        const LayerId was = from.current == i ? rememberedLayer(s, from) : from.frames[static_cast<std::size_t>(i)].current;
        if (nodes.empty())
            nodes.push_back(s.layers.makeRaster(s.layers.nextLayerName()));
        const auto it = renamed.find(was);
        f.current = it != renamed.end() ? it->second : nodes.back().props.id;
        f.layers = FrameLayers::make(std::move(nodes));
        copy.frames.push_back(std::move(f));
    }
    a.tracks.insert(a.tracks.begin() + track + 1, std::move(copy));
    a.currentTrack = track + 1;
    install(s);
    chooseTrackLayer(s);
    return track + 1;
}

EditResult<> deleteTrack(DocumentState& s, int track) {
    Animation& a = s.animation;
    if (!validTrack(s, track))
        return Failure::failure(EditError::NoSuchTrack);
    AnimationTrack& t = a.tracks[static_cast<std::size_t>(track)];
    if (t.locked)
        return Failure::failure(EditError::TrackLocked);
    if (t.isDrawn() && framesTracks(a) <= 1)
        return Failure::failure(EditError::LastTrack);
    if (t.isDrawn() && !t.hidden && shownTracks(a) <= 1)
        return Failure::failure(EditError::LastShownTrack);
    const int currentId = a.tracks[static_cast<std::size_t>(a.currentTrack)].id;
    stashTrack(s, t);
    std::erase_if(a.sounds, [&](const SoundClip& c) { return c.track == t.id; });
    a.tracks.erase(a.tracks.begin() + track);
    const int stays = a.indexOfTrack(currentId);
    a.currentTrack = nearestFramesTrack(a, stays >= 0 ? stays : std::min(track, a.trackCount() - 1));
    install(s);
    return {};
}

EditResult<> deleteTracks(DocumentState& s, std::vector<int> tracks) {
    std::ranges::sort(tracks, std::greater<>());
    tracks.erase(std::ranges::unique(tracks).begin(), tracks.end());
    if (tracks.empty())
        return Failure::failure(EditError::NoChange);
    for (int track : tracks)
        if (auto done = deleteTrack(s, track); !done)
            return done;
    return {};
}

EditResult<> setTrackLabel(DocumentState& s, int track, int label) {
    if (!validTrack(s, track) || label < 0 || label > AnimationTrack::kLabels)
        return Failure::failure(EditError::NoSuchTrack);
    AnimationTrack& t = s.animation.tracks[static_cast<std::size_t>(track)];
    if (t.label == label && !t.colour)
        return Failure::failure(EditError::NoChange);
    t.label = label;
    t.colour.reset();
    return {};
}

EditResult<> setTrackColour(DocumentState& s, int track, QRgb colour) {
    if (!validTrack(s, track))
        return Failure::failure(EditError::NoSuchTrack);
    std::optional<QRgb>& now = s.animation.tracks[static_cast<std::size_t>(track)].colour;
    const QRgb opaque = QColor::fromRgb(colour).rgb();
    if (now == opaque)
        return Failure::failure(EditError::NoChange);
    now = opaque;
    return {};
}

EditResult<> clearTrack(DocumentState& s, int track) {
    Animation& a = s.animation;
    if (!validTrack(s, track))
        return Failure::failure(EditError::NoSuchTrack);
    if (a.tracks[static_cast<std::size_t>(track)].locked)
        return Failure::failure(EditError::TrackLocked);
    if (a.tracks[static_cast<std::size_t>(track)].kind == TrackKind::Sound) {
        const int id = a.tracks[static_cast<std::size_t>(track)].id;
        return std::erase_if(a.sounds, [id](const SoundClip& c) { return c.track == id; }) ? Failure{}
                                                                                           : Failure::failure(EditError::NoChange);
    }
    if (!isFramesTrack(s, track))
        return Failure::failure(EditError::NoChange);
    const int wasCurrent = a.currentTrack;
    a.currentTrack = track;
    AnimationTrack& t = currentTrack(s);
    const bool empty = t.frameCount() == 1 && t.holdOf(0) == 1 && !t.frames.front().isBlock() && !frameHasDrawing(s, track, 0);
    if (empty) {
        a.currentTrack = wasCurrent;
        return Failure::failure(EditError::NoChange);
    }
    AnimationFrame f;
    if (const int at = t.frameAtBeat(a.beat); t.frames[static_cast<std::size_t>(at)].isBlock()) {
        f = blankFrame(s);  // its composite stays in the canvas
    } else {
        f = makeFrame(a);
        FrameNodes nodes = copiedLayers(s, at, true, f.current);
        if (nodes.empty()) {
            nodes.push_back(s.layers.makeRaster(s.layers.nextLayerName()));
            f.current = nodes.back().props.id;
        }
        f.layers = FrameLayers::make(std::move(nodes));
    }
    stashTrack(s, t);
    t.frames.clear();
    t.frames.push_back(std::move(f));
    install(s);
    a.currentTrack = wasCurrent;
    keepCurrentLayer(s);
    return {};
}

EditResult<> clearFrames(DocumentState& s, std::vector<int> frames) {
    frames = cleaned(s, std::move(frames));
    if (frames.empty())
        return Failure::failure(EditError::NoSuchFrame);
    if (auto locked = unlessLocked(s); !locked)
        return locked;
    std::erase_if(frames,
                  [&s](int f) { return s.animation.track() && s.animation.track()->frames[static_cast<std::size_t>(f)].isBlock(); });
    if (frames.empty())
        return Failure::failure(EditError::InComposite);
    if (static_cast<int>(frames.size()) == s.animation.frameCount())
        return clearTrack(s, s.animation.currentTrack);
    const auto clear = [&](const auto& self, LayerNode& n) -> bool {
        bool changed = false;
        if (!n.isFolder() && !n.pixels.isEmpty()) {
            n.pixels = TiledImage(s.layers.size());
            changed = true;
        }
        if (n.props.kind == LayerKind::Text) {
            n.props.kind = LayerKind::Raster;
            n.text.reset();
            changed = true;
        }
        for (LayerNode& c : n.children)
            changed = self(self, c) || changed;
        return changed;
    };
    AnimationTrack& t = currentTrack(s);
    bool changed = false;
    for (int f : frames) {
        if (f == t.current) {
            for (LayerNode& n : topLevel(s))
                if (t.owns(n.props.id))
                    changed = clear(clear, n) || changed;
        } else if (FrameHandle& held = t.frames[static_cast<std::size_t>(f)].layers) {
            FrameNodes nodes = *held->read();
            bool cleared = false;
            for (LayerNode& n : nodes)
                cleared = clear(clear, n) || cleared;
            if (cleared)
                held = FrameLayers::make(std::move(nodes));  // a new handle: the old one stays as it was for undo
            changed = cleared || changed;
        }
    }
    return changed ? Failure{} : Failure::failure(EditError::NoChange);
}

EditResult<> renameTrack(DocumentState& s, int track, const QString& name) {
    if (!validTrack(s, track))
        return Failure::failure(EditError::NoSuchTrack);
    QString& now = s.animation.tracks[static_cast<std::size_t>(track)].name;
    const QString wanted = name.trimmed();
    if (wanted.isEmpty() || wanted == now)
        return Failure::failure(EditError::NoChange);
    now = wanted;
    return {};
}

EditResult<> moveTrack(DocumentState& s, int track, int to) {
    Animation& a = s.animation;
    if (!validTrack(s, track))
        return Failure::failure(EditError::NoSuchTrack);
    to = std::clamp(to, 0, a.trackCount() - 1);
    if (to == track)
        return Failure::failure(EditError::NoChange);
    // The tracks' layers are in the stack in the tracks' order, so moving one moves its layers over or under the others'.
    const int currentId = a.tracks[static_cast<std::size_t>(a.currentTrack)].id;
    AnimationTrack moving = std::move(a.tracks[static_cast<std::size_t>(track)]);
    a.tracks.erase(a.tracks.begin() + track);
    a.tracks.insert(a.tracks.begin() + to, std::move(moving));
    a.currentTrack = a.indexOfTrack(currentId);
    arrange(s);
    return {};
}

EditResult<> setTrackHidden(DocumentState& s, int track, bool hidden) {
    Animation& a = s.animation;
    if (!validTrack(s, track))
        return Failure::failure(EditError::NoSuchTrack);
    AnimationTrack& t = a.tracks[static_cast<std::size_t>(track)];
    if (t.hidden == hidden)
        return Failure::failure(EditError::NoChange);
    if (hidden && t.isDrawn() && shownTracks(a) <= 1)
        return Failure::failure(EditError::LastShownTrack);
    t.hidden = hidden;
    if (hidden && track == a.currentTrack) {
        // The current track goes to the nearest one shown, with its layer.
        for (int d = 1; d < a.trackCount(); ++d)
            for (int other : {track - d, track + d})
                if (isFramesTrack(s, other) && !a.tracks[static_cast<std::size_t>(other)].hidden && a.currentTrack == track)
                    a.currentTrack = other;
    }
    install(s);
    return {};
}

EditResult<> setTrackLocked(DocumentState& s, int track, bool locked) {
    if (!validTrack(s, track))
        return Failure::failure(EditError::NoSuchTrack);
    bool& now = s.animation.tracks[static_cast<std::size_t>(track)].locked;
    if (now == locked)
        return Failure::failure(EditError::NoChange);
    now = locked;
    return {};
}

EditResult<> setTrackVolume(DocumentState& s, int track, int volume) {
    if (!validTrack(s, track))
        return Failure::failure(EditError::NoSuchTrack);
    AnimationTrack& t = s.animation.tracks[static_cast<std::size_t>(track)];
    if (t.kind != TrackKind::Sound)
        return Failure::failure(EditError::NoSuchTrack);
    if (t.locked)
        return Failure::failure(EditError::TrackLocked);
    volume = std::clamp(volume, 0, AnimationTrack::kFullVolume);
    if (t.volume == volume)
        return Failure::failure(EditError::NoChange);
    t.volume = volume;
    return {};
}

EditResult<> setTrackOpacity(DocumentState& s, int track, int opacity) {
    if (!validTrack(s, track))
        return Failure::failure(EditError::NoSuchTrack);
    AnimationTrack& t = s.animation.tracks[static_cast<std::size_t>(track)];
    if (!t.isDrawn())
        return Failure::failure(EditError::NoSuchTrack);
    if (t.locked)
        return Failure::failure(EditError::TrackLocked);
    opacity = std::clamp(opacity, 0, AnimationTrack::kFullOpacity);
    if (t.opacity == opacity)
        return Failure::failure(EditError::NoChange);
    t.opacity = opacity;
    return {};
}

EditResult<> setPlayback(DocumentState& s, double fps, bool loop) {
    fps = std::clamp(fps, Animation::kMinFps, Animation::kMaxFps);
    Animation& a = s.animation;
    if (std::abs(a.fps - fps) < 1e-9 && a.loop == loop)
        return Failure::failure(EditError::NoChange);
    a.fps = fps;
    a.loop = loop;
    separateCanvasSounds(a);  // the clips keep their beats, so their lengths in beats change
    return {};
}

EditResult<> setPlayRange(DocumentState& s, int start, int end) {
    Animation& a = s.animation;
    const int last = std::max(0, a.totalBeats() - 1);
    start = std::clamp(start, 0, last);
    end = end < 0 || end >= last ? -1 : std::max(end, start);  // the last beat: follow the animation's end
    if (a.playStart == start && a.playEnd == end)
        return Failure::failure(EditError::NoChange);
    a.playStart = start;
    a.playEnd = end;
    return {};
}

EditResult<int> addSound(DocumentState& s, SoundClip clip) {
    if (s.animation.parked)
        return EditResult<int>::failure(EditError::CompositeOpen);  // a composite holds no sound
    ensureFrames(s);
    Animation& a = s.animation;
    AnimationTrack t;
    t.id = a.nextTrackId++;
    t.kind = TrackKind::Sound;
    t.name = clip.name;
    t.current = -1;
    clip.id = a.nextSoundId++;
    clip.startBeat = std::max(0, clip.startBeat);
    clip.track = t.id;
    a.tracks.insert(a.tracks.begin(), std::move(t));  // imports go to the bottom
    ++a.currentTrack;
    a.sounds.push_back(std::move(clip));
    return a.sounds.back().id;
}

EditResult<> moveSound(DocumentState& s, int id, int startBeat, int track) {
    Animation& a = s.animation;
    SoundClip* c = findSound(a, id);
    if (!c)
        return Failure::failure(EditError::NoChange);
    if (a.lockedSound(*c))
        return Failure::failure(EditError::TrackLocked);
    SoundClip wanted = *c;
    wanted.startBeat = std::max(0, startBeat);
    // Onto another sound track only where it fits as it is dropped: sliding it past a clip there would carry it out of
    // sight (a report). Onto anything else, or where it doesn't fit, it stays on its own track.
    const int to = a.indexOfTrack(track);
    const bool soundTrack = to >= 0 && a.tracks[static_cast<std::size_t>(to)].kind == TrackKind::Sound;
    SoundClip there = wanted;
    there.track = track;
    if (track != c->track && soundTrack && !a.tracks[static_cast<std::size_t>(to)].locked && fits(a, there)) {
        *c = there;
        return {};
    }
    const std::optional<int> beat = nearestFreeBeat(a, wanted, wanted.startBeat);
    if (!beat)
        return Failure::failure(EditError::NoChange);
    wanted.startBeat = *beat;
    if (wanted == *c)
        return Failure::failure(EditError::NoChange);
    *c = wanted;
    return {};
}

EditResult<> placeSounds(DocumentState& s, const std::vector<SoundPlace>& places) {
    Animation& a = s.animation;
    Animation moved = a;
    const auto onOpenSoundTrack = [&](int track) {
        const int t = a.indexOfTrack(track);
        const AnimationTrack* on = t >= 0 ? &a.tracks[static_cast<std::size_t>(t)] : nullptr;
        return on && on->kind == TrackKind::Sound && !on->locked;
    };
    for (const SoundPlace& p : places) {
        SoundClip* c = findSound(moved, p.id);
        if (!c || p.startBeat < 0 || !onOpenSoundTrack(c->track) || !onOpenSoundTrack(p.track))
            return Failure::failure(EditError::NoChange);
        c->startBeat = p.startBeat;
        c->track = p.track;
    }
    const bool apart = std::ranges::all_of(moved.sounds, [&](const SoundClip& c) { return fits(moved, c); });
    if (moved.sounds == a.sounds || !apart)
        return Failure::failure(EditError::NoChange);
    a.sounds = std::move(moved.sounds);
    return {};
}

EditResult<> trimSound(DocumentState& s, int id, int startBeat, double trimStart, double trimEnd) {
    Animation& a = s.animation;
    SoundClip* c = findSound(a, id);
    if (!c)
        return Failure::failure(EditError::NoChange);
    if (a.lockedSound(*c))
        return Failure::failure(EditError::TrackLocked);
    SoundClip wanted = *c;
    wanted.startBeat = startBeat;
    wanted.trimStart = std::max(0.0, trimStart);
    wanted.trimEnd = std::max(0.0, trimEnd);
    const bool playsABeat = wanted.playedSeconds() * a.fps >= 1.0 - 1e-6;
    if (wanted == *c || startBeat < 0 || !playsABeat || !fits(a, wanted))
        return Failure::failure(EditError::NoChange);
    *c = wanted;
    return {};
}

EditResult<> setSoundMuted(DocumentState& s, int id, bool muted) {
    SoundClip* c = findSound(s.animation, id);
    if (!c || c->muted == muted)
        return Failure::failure(EditError::NoChange);
    if (s.animation.lockedSound(*c))
        return Failure::failure(EditError::TrackLocked);
    c->muted = muted;
    return {};
}

EditResult<> removeSound(DocumentState& s, int id) {
    const SoundClip* c = findSound(s.animation, id);
    if (!c)
        return Failure::failure(EditError::NoChange);
    if (s.animation.lockedSound(*c))
        return Failure::failure(EditError::TrackLocked);
    std::erase_if(s.animation.sounds, [id](const SoundClip& clip) { return clip.id == id; });
    return {};
}

EditResult<> removeSounds(DocumentState& s, const std::vector<int>& ids) {
    Animation& a = s.animation;
    const auto chosen = [&](const SoundClip& c) { return std::ranges::find(ids, c.id) != ids.end(); };
    if (std::ranges::none_of(a.sounds, chosen))
        return Failure::failure(EditError::NoChange);
    if (std::ranges::any_of(a.sounds, [&](const SoundClip& c) { return chosen(c) && a.lockedSound(c); }))
        return Failure::failure(EditError::TrackLocked);
    std::erase_if(a.sounds, chosen);
    return {};
}

namespace {

// "Match my animation to the video": a track's frames grow, one beat each and blank copies of its last frame's layers, until it lasts
// `beats`. Its layers are out of the stack afterwards (installed again after).
void growTrackTo(DocumentState& s, AnimationTrack& t, int beats) {
    stashTrack(s, t);
    std::map<LayerId, LayerId> renamed;
    while (t.totalBeats() < beats) {
        AnimationFrame f = makeFrame(s.animation);
        FrameNodes nodes;
        if (const FrameHandle& last = t.frames.back().layers)
            for (const FrameLease held = last->read(); const LayerNode& n : *held)
                nodes.push_back(blankCopy(s.layers, n, renamed));
        if (nodes.empty())
            nodes.push_back(s.layers.makeRaster(s.layers.nextLayerName()));
        f.current = nodes.back().props.id;
        f.layers = FrameLayers::make(std::move(nodes));
        t.frames.push_back(std::move(f));
    }
}

// A frame of a video's pictures: its picture as an ordinary raster layer at `opacity`, and the frame's only one, so it is the
// current layer. A layer to draw on is added where one is drawn, not made empty on every frame (asked for on 2026-12-13: one
// layer a picture). A null picture leaves the layer empty.
AnimationFrame pictureFrame(DocumentState& s, const QImage& picture, const QString& name, int opacity) {
    AnimationFrame f = makeFrame(s.animation);
    LayerNode shown = s.layers.makeRaster(name);
    shown.props.opacity = std::clamp(opacity, 0, 100);
    shown.pixels = TiledImage(s.layers.size());
    if (!picture.isNull())
        shown.pixels.writeImage(picture.convertToFormat(QImage::Format_RGBA8888_Premultiplied), QPoint(0, 0));
    f.current = shown.props.id;
    FrameNodes nodes;
    nodes.push_back(std::move(shown));
    f.layers = FrameLayers::make(std::move(nodes));
    return f;
}

}

EditResult<int> addPictureTrack(DocumentState& s, const PictureTrack& spec, const std::function<QImage(int)>& picture,
                                const FrameProgress& progress) {
    if (s.animation.parked)
        return EditResult<int>::failure(EditError::CompositeOpen);  // a composite holds no sound, nor a video's length of frames
    ensureFrames(s);
    Animation& a = s.animation;
    const int beats = spec.beats > 0 ? spec.beats : spec.pictures * spec.step;
    if (spec.loop)
        a.loop = *spec.loop;
    if (spec.follow) {
        a.fps = std::clamp(spec.fps, Animation::kMinFps, Animation::kMaxFps);
        growTrackTo(s, currentTrack(s), spec.startBeat + beats);
    }
    // Each picture makes a layer, and so does each frame before it: refused at once rather than made and then never saved (the
    // file's limit, DoodleFormat).
    const int leadFrames = (spec.startBeat + AnimationFrame::kMaxHold - 1) / AnimationFrame::kMaxHold;
    if (std::int64_t(layersAndFolders(s)) + leadFrames + spec.pictures > file_limits::kMaxLayers)
        return EditResult<int>::failure(EditError::TooManyLayers);
    AnimationTrack t = makeTrack(s);
    t.name = spec.name;
    for (int lead = spec.startBeat; lead > 0; lead -= AnimationFrame::kMaxHold) {
        AnimationFrame f = blankFrame(s);
        f.hold = std::min(lead, AnimationFrame::kMaxHold);
        t.frames.push_back(std::move(f));
    }
    const std::shared_ptr<FrameStore> store = FrameStore::shared();
    for (int i = 0; i < spec.pictures; ++i) {
        t.frames.push_back(pictureFrame(s, picture(i), QStringLiteral("%1 · %2").arg(spec.pictureName).arg(i + 1), spec.opacity));
        t.frames.back().hold = i < std::ssize(spec.holds) ? std::clamp(spec.holds[std::size_t(i)], 1, AnimationFrame::kMaxHold)
                                                          : std::clamp(beats - i * spec.step, 1, spec.step);
        if (store)
            store->waitForJobsAtMost(FrameStore::kJobsAhead);  // into the store as it is made, no faster than it packs
        if (progress && !progress(i + 1, spec.pictures))
            return EditResult<int>::failure(EditError::Cancelled);
    }
    if (t.frames.empty())
        t.frames.push_back(blankFrame(s));
    a.tracks.insert(a.tracks.begin(), std::move(t));  // under the drawings: the lowest track
    ++a.currentTrack;
    const int trackId = a.tracks.front().id;
    install(s);
    if (spec.sound)
        if (auto added = addSound(s, *spec.sound); !added)  // on a sound track of its own, under the video's
            return EditResult<int>::failure(added.error());
    return a.indexOfTrack(trackId);
}

namespace {

// `op` on a frame's layers held out of the stack, with the selection and size the stack has. The changed layers become a new
// handle; the old one stays as it was, held meanwhile, so the copies share its tiles and never write them in place.
EditResult<> onHeldLayers(DocumentState& s, FrameHandle& layers, const std::function<EditResult<>(DocumentState&)>& op) {
    if (!layers)
        return {};
    const FrameLease held = layers->read();
    DocumentState t;
    t.layers = LayerStack(s.layers.size());
    t.layers.setNextIdValue(s.layers.nextIdValue());
    t.layers.root().children = *held;
    t.current = t.layers.root().children.back().props.id;
    t.selection = s.selection;
    t.background = s.background;
    t.globalLight = s.globalLight;
    const EditResult<> done = op(t);
    if (!done)
        return done.error() == EditError::NoChange ? EditResult<>{} : done;
    layers = FrameLayers::make(std::move(t.layers.root().children));
    s.layers.setNextIdValue(std::max(s.layers.nextIdValue(), t.layers.nextIdValue()));
    return {};
}

}

EditResult<> onEveryFrame(DocumentState& s, const std::function<EditResult<>(DocumentState&)>& op, const FrameProgress& progress) {
    Animation& a = s.animation;
    const std::vector<FramePlace> places = everyFrame(a);
    const int total = static_cast<int>(std::ranges::count_if(places, [](const FramePlace& p) { return p.frame().layers != nullptr; }));
    // A block's copies out of the stack, or `op` would change them too: they come back as their composite's frames are by then.
    const bool onBlock = std::ranges::any_of(a.tracks, &AnimationTrack::onBlock);
    for (AnimationTrack& t : a.tracks)
        if (t.onBlock())
            stashTrack(s, t);
    const std::shared_ptr<FrameStore> store = FrameStore::shared();
    int done = 0;
    EditResult<> result;
    editEveryTimeline(a, [&](std::vector<AnimationTrack>& tracks) {
        bool changed = false;
        for (AnimationTrack& track : tracks) {
            for (AnimationFrame& f : track.frames) {
                if (!f.layers || !result)
                    continue;
                const FrameHandle before = f.layers;
                result = onHeldLayers(s, f.layers, op);
                changed = changed || f.layers != before;
                if (!result)
                    continue;
                if (store)
                    store->waitForJobsAtMost(FrameStore::kJobsAhead);
                if (progress && !progress(++done, total))
                    result = Failure::failure(EditError::Cancelled);
            }
        }
        return changed;
    });
    if (!result)
        return result;
    result = op(s);
    if (result && onBlock) {
        install(s);
        chooseTrackLayer(s);
    }
    return result;
}

EditResult<> onFrames(DocumentState& s, std::vector<FrameCell> cells, const std::function<EditResult<>(DocumentState&)>& op,
                      const FrameProgress& progress) {
    cells = cleanedCells(s, std::move(cells));
    if (cells.empty())
        return Failure::failure(EditError::NoSuchFrame);
    const auto trackOf = [&](const FrameCell& c) -> AnimationTrack& { return s.animation.tracks[static_cast<std::size_t>(c.track)]; };
    if (std::ranges::any_of(cells, [&](const FrameCell& c) { return trackOf(c).locked; }))
        return Failure::failure(EditError::TrackLocked);
    std::erase_if(cells, [&](const FrameCell& c) { return trackOf(c).frames[static_cast<std::size_t>(c.frame)].isBlock(); });
    if (cells.empty())
        return Failure::failure(EditError::InComposite);  // their composites' frames are changed inside them
    for (const FrameCell& c : cells)
        stashTrack(s, trackOf(c));  // the frames at the playhead held out of the stack too, as the others are
    const std::shared_ptr<FrameStore> store = FrameStore::shared();
    bool changed = false;
    int done = 0;
    for (const FrameCell& c : cells) {
        FrameHandle& layers = trackOf(c).frames[static_cast<std::size_t>(c.frame)].layers;
        const FrameHandle before = layers;
        if (auto edited = onHeldLayers(s, layers, op); !edited)
            return edited;
        changed = changed || layers != before;
        if (store)
            store->waitForJobsAtMost(FrameStore::kJobsAhead);
        if (progress && !progress(++done, static_cast<int>(cells.size())))
            return Failure::failure(EditError::Cancelled);
    }
    install(s);
    return changed ? Failure{} : Failure::failure(EditError::NoChange);
}

EditResult<> onEachTrack(DocumentState& s, std::vector<FrameCell> cells,
                         const std::function<EditResult<>(DocumentState&, std::vector<int>)>& op) {
    // A new canvas has no track until a frame command makes one: its one frame is the cell the timeline gives.
    ensureFrames(s);
    cells = cleanedCells(s, std::move(cells));
    if (cells.empty())
        return Failure::failure(EditError::NoSuchFrame);
    std::map<int, std::vector<int>> byTrack;
    for (const FrameCell& c : cells)
        byTrack[c.track].push_back(c.frame);
    Animation& a = s.animation;
    const int home = a.currentTrack;
    const int beat = a.beat;
    const LayerId layer = s.current;
    bool changed = false;
    const auto run = [&](int track, std::vector<int> frames) -> EditResult<> {
        a.currentTrack = track;
        const EditResult<> done = op(s, std::move(frames));
        if (!done && done.error() != EditError::NoChange)
            return done;
        changed = changed || done;
        return {};
    };
    for (auto& [track, frames] : byTrack) {
        if (track == home)
            continue;
        if (auto done = run(track, std::move(frames)); !done)
            return done;
        a.currentTrack = home;
        a.beat = beat;
        install(s);
        s.current = layer;
        keepCurrentLayer(s);
    }
    if (const auto own = byTrack.find(home); own != byTrack.end())
        if (auto done = run(home, std::move(own->second)); !done)
            return done;
    return changed ? Failure{} : Failure::failure(EditError::NoChange);
}

EditResult<> repeatFrames(DocumentState& s, const std::vector<FrameCell>& cells, int times) {
    ensureFrames(s);
    const int copies = times - 1;
    const std::vector<FrameCell> repeated = cleanedCells(s, cells);
    // Frames bring layers with them, held to the limit below; blocks don't.
    const bool blocks = std::ranges::any_of(repeated, [&](const FrameCell& c) {
        return s.animation.tracks[static_cast<std::size_t>(c.track)].frames[static_cast<std::size_t>(c.frame)].isBlock();
    });
    if (blocks && std::ssize(everyFrame(s.animation)) + std::int64_t{std::ssize(repeated)} * copies > file_limits::kMaxFrames)
        return Failure::failure(EditError::MoreThanAFileHolds);
    std::int64_t selected = 0;  // the layers and folders of the frames, which each repeat adds again
    for (const FrameCell& c : repeated) {
        if (s.animation.tracks[static_cast<std::size_t>(c.track)].frames[static_cast<std::size_t>(c.frame)].isBlock())
            continue;  // its composite's layers are held once, however often it plays
        for (const LayerNode* n : ownOutline(s, c.track, c.frame))
            selected += nodesIn(*n);
    }
    if (layersAndFolders(s) + selected * copies > file_limits::kMaxLayers)
        return Failure::failure(EditError::TooManyLayers);
    return onEachTrack(s, cells, [copies](DocumentState& t, std::vector<int> frames) {
        const EditResult<int> copied = copyFramesAfter(t, std::move(frames), copies);
        return copied ? Failure{} : Failure::failure(copied.error());
    });
}

namespace {

void collectNamed(const LayerNode& n, const QString& name, std::vector<LayerId>& out) {
    if (n.props.name == name)
        out.push_back(n.props.id);
    for (const LayerNode& c : n.children)
        collectNamed(c, name, out);
}

}

std::vector<LayerId> layersNamed(const LayerStack& layers, const QString& name) {
    std::vector<LayerId> out;
    for (const LayerNode& n : layers.root().children)
        collectNamed(n, name, out);
    return out;
}

std::vector<FrameCell> framesWithout(const DocumentState& s, const std::vector<FrameCell>& cells, const QString& name) {
    std::vector<FrameCell> out;
    for (const FrameCell& c : cleanedCells(s, cells)) {
        if (!s.animation.tracks.empty() &&
            s.animation.tracks[static_cast<std::size_t>(c.track)].frames[static_cast<std::size_t>(c.frame)].isBlock())
            continue;  // passed by whatever its layers are named (onFrames)
        std::vector<LayerId> found;
        for (const LayerNode* n : ownOutline(s, c.track, c.frame).nodes)
            collectNamed(*n, name, found);
        if (found.empty())
            out.push_back(c);
    }
    return out;
}

EditResult<> clearToOneLayer(DocumentState& frame) {
    std::vector<LayerNode>& kids = frame.layers.root().children;
    const bool alreadyOne =
        kids.size() == 1 && !kids.front().isFolder() && !kids.front().isText() && kids.front().pixels.isEmpty() && !kids.front().mask;
    if (alreadyOne)
        return Failure::failure(EditError::NoChange);
    kids.clear();
    kids.push_back(frame.layers.makeRaster(LayerStack::layerName(1)));
    frame.current = kids.back().props.id;
    return {};
}

DocumentState stashed(DocumentState s) {
    for (AnimationTrack& t : s.animation.tracks)
        if (t.hasFrames())
            stashTrack(s, t);
    return s;
}

DocumentState unstashed(DocumentState s) {
    if (!s.animation.tracks.empty())
        install(s);  // the current layer, in one of the frames put back, stays current
    return s;
}

void sealStack(DocumentState& s) {
    for (AnimationTrack& t : s.animation.tracks) {
        if (t.current < 0 || t.onBlock())
            continue;
        const std::vector<const LayerNode*> own = stackLayers(s, t);
        if (t.loadedNodes && sameLayers(*t.loadedNodes, own))
            continue;
        FrameNodes nodes;
        for (const LayerNode* n : own)
            nodes.push_back(*n);
        t.loaded = FrameLayers::make(std::move(nodes));
        t.loadedNodes = t.loaded ? t.loaded->read() : nullptr;
    }
}

LayerStack beatStack(const DocumentState& s, int beat) {
    LayerStack out = s.layers;
    const Animation& a = s.animation;
    // A block's copies are those of one picture of its composite, and none in the canvas as a file keeps it (withoutCopies).
    const bool installed = std::ranges::all_of(a.tracks, [&](const AnimationTrack& t) {
        return t.hidden || !t.hasFrames() ||
               (t.current == (t.showsAt(beat) ? t.frameAtBeat(beat) : -1) && (!t.onBlock() || copiesShow(a, t, beat)));
    });
    std::vector<LayerNode>& kids = out.root().children;
    if (installed) {
        fadeTracks(a, kids);
        return out;
    }
    kids.clear();
    for (int i = 0; i < a.trackCount(); ++i) {
        const AnimationTrack& t = a.tracks[static_cast<std::size_t>(i)];
        if (t.hidden || !t.hasFrames() || !t.showsAt(beat))
            continue;
        const int frame = t.frameAtBeat(beat);
        std::vector<LayerNode> own;
        if (t.frames[static_cast<std::size_t>(frame)].isBlock())
            own = blockLayers(a, t, beat);
        else
            for (const LayerNode* n : ownLayers(s, i, frame))
                own.push_back(*n);
        if (t.faded())
            kids.push_back(trackFolder(t, std::move(own)));
        else
            kids.insert(kids.end(), std::make_move_iterator(own.begin()), std::make_move_iterator(own.end()));
    }
    return out;
}

std::vector<FrameHandle> handlesAt(const DocumentState& s, int beat) {
    std::vector<FrameHandle> out;
    for (const AnimationTrack& t : s.animation.tracks) {
        if (t.hidden || !t.hasFrames())
            continue;
        for (const ShownFrame& shown : shownAt(s.animation, t, beat))
            if (const FrameHandle& handle = shown.frame->layers; handle && std::ranges::find(out, handle) == out.end())
                out.push_back(handle);
    }
    return out;
}

int layersAndFolders(const DocumentState& s) {
    const Animation& a = s.animation;
    int count = 0;
    for (const LayerNode& n : s.layers.root().children) {
        const int t = a.trackOfLayer(n.props.id);
        if (t < 0 || !a.tracks[static_cast<std::size_t>(t)].onBlock())  // a block's copies are never saved
            count += nodesIn(n);
    }
    for (const FramePlace& place : everyFrame(a))
        count += place.frame().layers ? place.frame().layers->nodeCount() : 0;
    return count;
}

LayerStack frameStack(const DocumentState& s, int frame) {
    return beatStack(s, s.animation.startBeat(frame));
}

OwnLayers ownLayers(const DocumentState& s, int track, int frame) {
    OwnLayers out;
    const Animation& a = s.animation;
    if (a.tracks.empty()) {
        for (const LayerNode& n : s.layers.root().children)
            out.nodes.push_back(&n);
        return out;
    }
    if (!validTrack(s, track))
        return out;
    const AnimationTrack& t = a.tracks[static_cast<std::size_t>(track)];
    if (frame < 0 || frame >= t.frameCount())
        return out;
    if (frame == t.current) {
        out.nodes = stackLayers(s, t);
        return out;
    }
    if (const FrameHandle& handle = t.frames[static_cast<std::size_t>(frame)].layers) {
        out.held = handle->read();
        for (const LayerNode& n : *out.held)
            out.nodes.push_back(&n);
    }
    return out;
}

OwnLayers ownLayers(const DocumentState& s, int frame) {
    return ownLayers(s, s.animation.currentTrack, frame);
}

OwnLayers ownOutline(const DocumentState& s, int frame) {
    return ownOutline(s, s.animation.currentTrack, frame);
}

OwnLayers ownOutline(const DocumentState& s, int track, int frame) {
    const Animation& a = s.animation;
    const AnimationTrack* t = validTrack(s, track) ? &a.tracks[static_cast<std::size_t>(track)] : nullptr;
    if (!t || frame < 0 || frame >= t->frameCount() || frame == t->current)
        return ownLayers(s, track, frame);  // a picture's, or the frame at the playhead's: the stack's own
    OwnLayers out;
    if (const FrameHandle& handle = t->frames[static_cast<std::size_t>(frame)].layers) {
        out.held = handle->outline();
        if (out.held)
            for (const LayerNode& n : *out.held)
                out.nodes.push_back(&n);
    }
    return out;
}

std::vector<LayerId> frameLayers(const DocumentState& s) {
    std::vector<LayerId> out;
    const Animation& a = s.animation;
    for (const LayerNode& n : s.layers.root().children)
        if (a.tracks.empty() || a.trackOfLayer(n.props.id) == a.currentTrack)
            out.push_back(n.props.id);
    return out;
}

bool inChosenFrame(const DocumentState& s, LayerId id) {
    const std::vector<LayerId> listed = frameLayers(s);
    return std::ranges::any_of(listed, [&](LayerId top) {
        const LayerNode* n = s.layers.find(top);
        return n && contains(*n, id);
    });
}

FrameSlice takeFrame(DocumentState& s) {
    const Animation& a = s.animation;
    std::vector<LayerNode>& kids = topLevel(s);
    // arrange keeps a track's layers together, in the tracks' order: they lie over every lower track's.
    const auto mine = [&](const LayerNode& n) { return a.trackOfLayer(n.props.id) == a.currentTrack; };
    const auto over = [&](const LayerNode& n) { return a.trackOfLayer(n.props.id) > a.currentTrack; };
    const auto first = std::ranges::find_if(kids, [&](const LayerNode& n) { return mine(n) || over(n); });
    const auto last = std::find_if_not(first, kids.end(), mine);
    FrameSlice slice;
    slice.at = static_cast<std::size_t>(first - kids.begin());
    DocumentState& f = slice.state;
    f.layers = LayerStack(s.layers.size());
    f.layers.setNextIdValue(s.layers.nextIdValue());
    f.layers.root().children.assign(std::make_move_iterator(first), std::make_move_iterator(last));
    kids.erase(first, last);
    f.selection = s.selection;
    f.background = s.background;
    f.globalLight = s.globalLight;
    if (f.layers.find(s.current)) {
        f.current = s.current;
        f.maskTarget = s.maskTarget;
    } else if (!f.layers.root().children.empty()) {
        f.current = f.layers.root().children.back().props.id;
    }
    return slice;
}

void putFrame(DocumentState& s, FrameSlice slice) {
    DocumentState& f = slice.state;
    AnimationTrack& t = currentTrack(s);
    t.layers.clear();
    for (const LayerNode& n : f.layers.root().children)
        t.layers.push_back(n.props.id);  // a layer the command made is the frame's, wherever it lies among them
    std::vector<LayerNode>& kids = topLevel(s);
    kids.insert(kids.begin() + static_cast<std::ptrdiff_t>(slice.at), std::make_move_iterator(f.layers.root().children.begin()),
                std::make_move_iterator(f.layers.root().children.end()));
    s.layers.setNextIdValue(std::max(s.layers.nextIdValue(), f.layers.nextIdValue()));
    if (f.current != kNoLayer) {
        s.current = f.current;
        s.maskTarget = f.maskTarget;
    }
    s.selection = f.selection;
}

// An away frame's handle knows without reading its layers back: the timeline asks for every cell it draws.
bool frameHasDrawing(const DocumentState& s, int track, int frame) {
    if (validTrack(s, track)) {
        const AnimationTrack& t = s.animation.tracks[static_cast<std::size_t>(track)];
        if (frame >= 0 && frame < t.frameCount() && t.frames[static_cast<std::size_t>(frame)].isBlock()) {
            const CompositeHandle c = s.animation.composite(t.frames[static_cast<std::size_t>(frame)].composite);
            return c && std::ranges::any_of(c->tracks, [](const AnimationTrack& inner) {
                       return std::ranges::any_of(inner.frames, [](const AnimationFrame& f) { return f.layers && f.layers->hasDrawing(); });
                   });
        }
        if (frame >= 0 && frame < t.frameCount() && frame != t.current) {
            const FrameHandle& handle = t.frames[static_cast<std::size_t>(frame)].layers;
            return handle && handle->hasDrawing();
        }
    }
    const OwnLayers own = ownLayers(s, track, frame);
    return std::ranges::any_of(own, [](const LayerNode* n) { return layerHasDrawing(*n); });
}

bool frameHasDrawing(const DocumentState& s, int frame) {
    return frameHasDrawing(s, s.animation.currentTrack, frame);
}

QImage exportedBeat(const DocumentState& s, int beat) {
    const LayerStack stack = beatStack(s, beat);
    QImage out(stack.size(), QImage::Format_RGBA8888_Premultiplied);
    Compositor::renderOpaque(stack, QRect(QPoint(0, 0), stack.size()), s.background.paperColor(), &out);
    return out;
}

QImage exportedBeatClear(const DocumentState& s, int beat) {
    const LayerStack stack = beatStack(s, beat);
    std::vector<const LayerNode*> nodes;
    for (const LayerNode& n : stack.root().children)
        nodes.push_back(&n);
    return Compositor::flatten(nodes, stack.size()).toImage();
}

std::vector<LayerNode> onionSkins(const DocumentState& s) {
    std::vector<LayerNode> out;
    const Animation& a = s.animation;
    const AnimationTrack* t = a.track();
    if (!t || t->hidden || t->current < 0 || !a.view.onionSkin)
        return out;  // a track ended at the playhead shows nothing, nor do its neighbours
    const auto fade = [&](int distance, int count) { return std::max(1, a.view.onionOpacity * (count - distance + 1) / count); };
    // Farthest first, so the nearest lie on top.
    const std::vector<std::vector<ShownFrame>> before = picturesBefore(a, *t, a.beat, a.view.onionBefore);
    for (int d = static_cast<int>(before.size()); d >= 1; --d)
        out.push_back(onionOf(s, before[static_cast<std::size_t>(d - 1)], fade(d, a.view.onionBefore), kOnionBefore));
    const std::vector<std::vector<ShownFrame>> after = picturesAfter(a, *t, a.beat, a.view.onionAfter);
    for (int d = static_cast<int>(after.size()); d >= 1; --d)
        out.push_back(onionOf(s, after[static_cast<std::size_t>(d - 1)], fade(d, a.view.onionAfter), kOnionAfter));
    return out;
}

void putOlderPictures(DocumentState& s, const OlderVideo& older, const std::function<QImage(int)>& picture,
                      const FrameProgress& progress) {
    Animation& a = s.animation;
    const int at = a.indexOfTrack(older.track);
    if (at < 0)
        return;
    AnimationTrack& t = a.tracks[static_cast<std::size_t>(at)];
    stashTrack(s, t);
    const QString name = QFileInfo(older.video.path).fileName();
    const std::shared_ptr<FrameStore> store = FrameStore::shared();
    int done = 0;
    const int total = static_cast<int>(t.frames.size());
    for (AnimationFrame& f : t.frames) {
        FrameNodes nodes = f.layers ? *f.layers->read() : FrameNodes{};
        const auto shown = std::ranges::find(older.pictures, f.id, &std::pair<int, int>::first);
        const QImage image = shown != older.pictures.end() ? picture(shown->second) : QImage();
        if (!image.isNull()) {
            LayerNode layer = s.layers.makeRaster(QStringLiteral("%1 · %2").arg(name).arg(shown->second + 1));
            layer.props.opacity = std::clamp(older.video.opacity, 0, 100);
            layer.pixels = TiledImage(s.layers.size());
            layer.pixels.writeImage(image.convertToFormat(QImage::Format_RGBA8888_Premultiplied), QPoint(0, 0));
            nodes.insert(nodes.begin(), std::move(layer));  // under what was drawn over it
        }
        // A frame with no drawing keeps its picture alone, current, as Add Video makes it; one with neither gets an empty layer.
        if (nodes.empty())
            nodes.push_back(s.layers.makeRaster(LayerStack::layerName(1)));
        if (nodes.size() == 1)
            f.current = nodes.front().props.id;
        f.layers = FrameLayers::make(std::move(nodes));
        if (store)
            store->waitForJobsAtMost(FrameStore::kJobsAhead);
        if (progress)
            (void)progress(++done, total);
    }
    install(s);
}

LayerStack displayStack(const DocumentState& s, const std::vector<LayerNode>& onions) {
    LayerStack out = s.layers;
    std::vector<LayerNode>& kids = out.root().children;
    const Animation& a = s.animation;
    const AnimationTrack* t = a.track();
    // Right under the current track's frame's layers: over the lower tracks.
    const auto under = std::ranges::find_if(
        kids, [&](const LayerNode& n) { return !t || t->owns(n.props.id) || a.trackOfLayer(n.props.id) > a.currentTrack; });
    kids.insert(under, onions.begin(), onions.end());
    fadeTracks(a, kids);  // after the onions are placed by the tracks' layer ids; they stay out of the folders
    return out;
}

}
