#include "core/animation/Composites.h"

#include "core/animation/StackFrames.h"
#include "core/document/LayerOps.h"
#include "core/io/FileLimits.h"

#include <QColor>
#include <QRandomGenerator>

#include <algorithm>
#include <array>
#include <limits>
#include <map>
#include <numeric>
#include <ranges>
#include <set>
#include <utility>

namespace doodlebold::animation_ops {

namespace {

using Failure = EditResult<>;

const AnimationFrame& frameOf(const AnimationTrack& t, int frame) {
    return t.frames[static_cast<std::size_t>(frame)];
}

// The canvas's own tracks, also while a composite is open: those that hold blocks.
const std::vector<AnimationTrack>& canvasTracks(const Animation& a) {
    return a.parked ? a.parked->tracks : a.tracks;
}

void replaceComposite(Animation& a, Composite now) {
    for (CompositeHandle& c : a.composites)
        if (c->id == now.id) {
            c = std::make_shared<const Composite>(std::move(now));
            return;
        }
}

int framesIn(const std::vector<AnimationTrack>& tracks) {
    return std::accumulate(tracks.begin(), tracks.end(), 0, [](int n, const AnimationTrack& t) { return n + t.frameCount(); });
}

int layersOf(const AnimationTrack& t, std::size_t frame) {
    const FrameHandle& held = static_cast<int>(frame) == t.current ? t.loaded : t.frames[frame].layers;
    return held ? held->nodeCount() : 0;
}

// The most copies a block of these tracks puts in the stack at one beat: at most each shown track's largest frame, and the folder
// a faded one's layers go in.
std::int64_t mostCopies(const std::vector<AnimationTrack>& tracks) {
    std::int64_t copies = 0;
    for (const AnimationTrack& t : tracks) {
        if (t.hidden)
            continue;
        int largest = 0;
        for (std::size_t f = 0; f < t.frames.size(); ++f)
            largest = std::max(largest, layersOf(t, f));
        copies += largest + (t.faded() ? 1 : 0);
    }
    return copies;
}

// The most copies the canvas's blocks put in the stack at one beat, or more.
std::int64_t mostCopies(const Animation& a) {
    std::map<int, std::int64_t> byComposite;
    for (const CompositeHandle& c : a.composites)
        byComposite[c->id] = mostCopies(c->id == a.openComposite() ? a.tracks : c->tracks);
    std::int64_t copies = 0;
    for (const AnimationTrack& t : canvasTracks(a)) {
        std::int64_t largest = 0;
        for (const AnimationFrame& f : t.frames)
            if (f.isBlock())
                largest = std::max(largest, byComposite[f.composite]);
        copies += largest;
    }
    return copies;
}

}

std::vector<ShownFrame> shownAt(const Animation& a, const AnimationTrack& t, int beat) {
    std::vector<ShownFrame> out;
    if (!t.showsAt(beat) || t.frames.empty())
        return out;
    const AnimationFrame& frame = frameOf(t, t.frameAtBeat(beat));
    if (!frame.isBlock())
        return {ShownFrame{&t, &frame}};
    const CompositeHandle composite = a.composite(frame.composite);
    if (!composite)
        return out;
    return shownInside(*composite, compositeBeat(a, t, beat));
}

std::vector<ShownFrame> shownInside(const Composite& composite, int beat) {
    std::vector<ShownFrame> out;
    // Nested composites: an inner frame could be a block itself, and this would go on into the composite it plays.
    for (const AnimationTrack& inner : composite.tracks)
        if (!inner.hidden && inner.showsAt(beat) && !inner.frames.empty())
            out.push_back({&inner, &frameOf(inner, inner.frameAtBeat(beat)), inner.opacity});
    return out;
}

int compositeBeat(const Animation& a, const AnimationTrack& t, int beat) {
    const int block = t.frameAtBeat(beat);
    const CompositeHandle composite = a.composite(frameOf(t, block).composite);
    return composite ? (beat - t.startBeat(block)) % composite->beats() : 0;
}

std::vector<LayerNode> shownLayers(const std::vector<ShownFrame>& shown) {
    std::vector<LayerNode> out;
    for (const ShownFrame& s : shown) {
        if (!s.frame->layers)
            continue;
        const FrameLease own = s.frame->layers->read();
        if (s.opacity < AnimationTrack::kFullOpacity)
            out.push_back(trackFolder(*s.track, *own));
        else
            out.insert(out.end(), own->begin(), own->end());
    }
    return out;
}

std::vector<LayerNode> blockLayers(const Animation& a, const AnimationTrack& t, int beat) {
    return shownLayers(shownAt(a, t, beat));
}

namespace {

// The beats of a composite on each side of `beat` where a shown track of it goes to another frame or ends: the first beat of what
// shows at `beat`, and the first after it. A composite begins and ends there too.
std::pair<int, int> pictureSpan(const Composite& composite, int beat) {
    int from = 0, to = composite.beats();
    for (const AnimationTrack& t : composite.tracks) {
        if (t.hidden || t.frames.empty())
            continue;
        if (!t.showsAt(beat)) {
            from = std::max(from, t.totalBeats());
            continue;
        }
        const int frame = t.frameAtBeat(beat), start = t.startBeat(frame);
        from = std::max(from, start);
        to = std::min(to, start + t.holdOf(frame));
    }
    return {from, to};
}

// picturesBefore with `step` -1, picturesAfter with 1.
std::vector<std::vector<ShownFrame>> picturesBeside(const Animation& a, const AnimationTrack& t, int beat, int count, int step) {
    std::vector<std::vector<ShownFrame>> out;
    if (t.frames.empty())
        return out;
    int at = t.frameAtBeat(beat);
    CompositeHandle playing = a.composite(frameOf(t, at).composite);
    int inside = std::min(beat - t.startBeat(at), t.holdOf(at) - 1);  // which beat of the block
    const auto shown = [&] {
        return playing ? shownInside(*playing, inside % playing->beats()) : std::vector<ShownFrame>{{&t, &frameOf(t, at)}};
    };
    std::vector<ShownFrame> last = shown();
    int unchanged = 0;  // beats of the composite gone over since the picture changed
    while (static_cast<int>(out.size()) < count) {
        const int before = inside;
        if (playing) {
            const auto [from, to] = pictureSpan(*playing, inside % playing->beats());
            inside += (step < 0 ? from - 1 : to) - inside % playing->beats();
            unchanged += std::abs(inside - before);
        }
        // A whole repeat without another picture: the composite has one, and so has the rest of the block.
        if (!playing || inside < 0 || inside >= t.holdOf(at) || unchanged > playing->beats()) {
            at += step;
            if (at < 0 || at >= t.frameCount())
                break;
            playing = a.composite(frameOf(t, at).composite);
            inside = step < 0 ? t.holdOf(at) - 1 : 0;
            unchanged = 0;
        }
        std::vector<ShownFrame> next = shown();
        if (next == last)
            continue;
        out.push_back(next);
        last = std::move(next);
        unchanged = 0;
    }
    return out;
}

}

int pictureStart(const Composite& composite, int beat) {
    return pictureSpan(composite, beat).first;
}

std::vector<std::vector<ShownFrame>> picturesBefore(const Animation& a, const AnimationTrack& t, int beat, int count) {
    return picturesBeside(a, t, beat, count, -1);
}

std::vector<std::vector<ShownFrame>> picturesAfter(const Animation& a, const AnimationTrack& t, int beat, int count) {
    return picturesBeside(a, t, beat, count, 1);
}

bool copiesShow(const Animation& a, const AnimationTrack& t, int beat) {
    if (!t.shown || t.shown != a.composite(frameOf(t, t.current).composite))
        return false;
    const int inside = compositeBeat(a, t, beat);
    return inside == t.shownBeat || shownInside(*t.shown, inside) == shownInside(*t.shown, t.shownBeat);
}

bool blocksUntouched(const DocumentState& s) {
    return std::ranges::all_of(s.animation.tracks, [&](const AnimationTrack& t) {
        return !t.onBlock() || (t.loadedNodes && sameLayers(*t.loadedNodes, stackLayers(s, t)));
    });
}

std::vector<FramePlace> everyFrame(const Animation& a) {
    std::vector<FramePlace> out;
    const auto add = [&out](const std::vector<AnimationTrack>& tracks, const Composite* composite) {
        for (const AnimationTrack& t : tracks)
            for (std::size_t f = 0; f < t.frames.size(); ++f)
                out.push_back({composite, &t, f});
    };
    add(a.tracks, nullptr);
    if (a.parked)
        add(a.parked->tracks, nullptr);
    // Nested composites: the list stays flat, each composite once however many others play it, so this stays as it is.
    for (const CompositeHandle& c : a.composites)
        add(c->tracks, c.get());
    return out;
}

void editEveryTimeline(Animation& a, const std::function<bool(std::vector<AnimationTrack>&)>& edit) {
    (void)edit(a.tracks);
    if (a.parked) {
        ParkedTimeline parked = *a.parked;
        if (edit(parked.tracks))
            a.parked = std::make_shared<const ParkedTimeline>(std::move(parked));
    }
    for (CompositeHandle& c : a.composites) {
        Composite composite = *c;
        if (edit(composite.tracks))
            c = std::make_shared<const Composite>(std::move(composite));
    }
}

namespace {

// Counted in 64 bits, as what is asked is whether an int can hold it.
bool lastsTooLong(const AnimationTrack& t) {
    static_assert(file_limits::kMaxTrackBeats == std::int64_t{file_limits::kMaxFrames} * AnimationFrame::kMaxBlockBeats);
    std::int64_t beats = 0;
    for (const AnimationFrame& f : t.frames)
        beats += f.hold;
    return beats > file_limits::kMaxTrackBeats;
}

}

std::optional<EditError> pastFileLimits(const Animation& a) {
    if (a.nextTrackId > file_limits::kMaxNextId || a.nextCompositeId > file_limits::kMaxNextId ||
        std::ranges::any_of(a.tracks, lastsTooLong) || (a.parked && std::ranges::any_of(a.parked->tracks, lastsTooLong)))
        return EditError::MoreThanAFileHolds;
    if (a.composites.empty())
        return std::nullopt;
    std::int64_t frames = framesIn(a.tracks) + (a.parked ? framesIn(a.parked->tracks) : 0);
    bool tooLong = a.parked && a.totalBeats() > AnimationFrame::kMaxBlockBeats;
    for (const CompositeHandle& c : a.composites) {
        frames += framesIn(c->tracks);
        tooLong = tooLong || c->beats() > AnimationFrame::kMaxBlockBeats;
    }
    if (tooLong || frames > file_limits::kMaxFrames || a.composites.size() > std::size_t(file_limits::kMaxComposites))
        return EditError::MoreThanAFileHolds;
    // Nested composites: a composite would count the copies of those it plays too, still each composite's own layers once in the file.
    if (mostCopies(a) > file_limits::kMaxLayers)
        return EditError::MoreLayersThanAFile;
    return std::nullopt;
}

EditResult<> blockMayGo(bool inside) {
    return inside ? Failure::failure(EditError::NestedComposite) : Failure{};
}

// ---- Opening and closing ----

namespace {

int firstShown(const std::vector<AnimationTrack>& tracks) {
    const auto shown = std::ranges::find_if(tracks, [](const AnimationTrack& t) { return !t.hidden; });
    return shown != tracks.end() ? static_cast<int>(shown - tracks.begin()) : 0;
}

void stashAll(DocumentState& s) {
    for (AnimationTrack& t : s.animation.tracks)
        if (t.hasFrames())
            stashTrack(s, t);
}

// A composite that lasted `was` beats lasts `now`: the blocks that played it a whole number of times still do. One held always
// is worked out from the timeline (resolveHoldAlways).
void followLength(std::vector<AnimationTrack>& tracks, int composite, int was, int now) {
    // Nested composites: the length of each composite that plays this one would follow too, and then its blocks.
    for (AnimationTrack& t : tracks)
        for (AnimationFrame& f : t.frames)
            if (f.composite == composite && f.hold % was == 0)
                f.hold = static_cast<int>(std::min(std::int64_t{f.hold} / was * now, std::int64_t{AnimationFrame::kMaxBlockBeats}));
}

}

EditResult<> openComposite(DocumentState& s, int id, int beat) {
    Animation& a = s.animation;
    const CompositeHandle wanted = a.composite(id);
    if (!wanted)
        return Failure::failure(EditError::NoSuchComposite);
    if (a.openComposite() == id)
        return Failure::failure(EditError::NoChange);
    // Nested composites: opened from inside another, the open one would be set aside as the canvas's timeline is, not closed.
    (void)closeComposite(s);
    stashAll(s);
    a.parked = std::make_shared<const ParkedTimeline>(ParkedTimeline{id, wanted->beats(), std::move(a.tracks), a.currentTrack, a.beat,
                                                                     a.playStart, a.playEnd, std::exchange(a.sounds, {})});
    Composite emptied = *wanted;
    a.tracks = std::exchange(emptied.tracks, {});
    replaceComposite(a, std::move(emptied));
    a.currentTrack = firstShown(a.tracks);
    a.beat = std::clamp(beat, 0, a.totalBeats() - 1);
    a.playStart = 0;
    a.playEnd = -1;
    install(s);
    chooseTrackLayer(s);
    return {};
}

EditResult<> closeComposite(DocumentState& s) {
    Animation& a = s.animation;
    if (!a.parked)
        return Failure::failure(EditError::NoChange);
    const std::shared_ptr<const ParkedTimeline> back = std::exchange(a.parked, nullptr);
    stashAll(s);
    Composite closing = *a.composite(back->composite);  // its name and label, which may have changed since
    closing.tracks = std::exchange(a.tracks, back->tracks);
    const int beats = closing.beats();
    replaceComposite(a, std::move(closing));
    a.currentTrack = back->currentTrack;
    a.beat = back->beat;
    a.playStart = back->playStart;
    a.playEnd = back->playEnd;
    a.sounds = back->sounds;
    const int stayOn = a.frameId(a.currentFrame());
    followLength(a.tracks, back->composite, back->compositeBeats, beats);
    resolveHoldAlways(a.tracks);
    stayOnFrame(s, stayOn);
    install(s);
    chooseTrackLayer(s);
    return {};
}

EditResult<> openTimelineOf(DocumentState& s, LayerId id) {
    for (const FramePlace& place : everyFrame(s.animation)) {
        if (!place.frame().layers || !place.frame().layers->holds(id))
            continue;
        if (place.composite)
            return openComposite(s, place.composite->id);
        const std::vector<AnimationTrack>& shown = s.animation.tracks;
        const bool parked = std::ranges::none_of(shown, [&](const AnimationTrack& t) { return &t == place.track; });
        return parked ? closeComposite(s) : Failure::failure(EditError::NoChange);
    }
    return Failure::failure(EditError::NoSuchLayer);
}

namespace {

// A layer for the file to call current, where the canvas's own was a block's copy. By keepCurrentLayer's rule, not what was current
// before, so the canvas read back and taken through withoutCopies again has the same one, and no frame remembers another.
void chooseLayerInFile(DocumentState& s) {
    s.current = kNoLayer;
    keepCurrentLayer(s);
}

}

DocumentState withoutCopies(DocumentState s) {
    (void)closeComposite(s);
    normalize(s);  // as the reader leaves the canvas it reads
    for (AnimationTrack& t : s.animation.tracks)
        if (t.onBlock())
            dropBlockCopies(s, t);
    if (currentTrack(s).onBlock() || !s.layers.find(s.current))
        chooseLayerInFile(s);
    // Of an ended track's layers only when the playhead is on no other: a canvas read back takes those out of the stack again, and
    // would then choose another.
    s = withEndedTracksLoaded(std::move(s));
    keepMaskTarget(s);
    return s;
}

// ---- To Composite ----

namespace {

// `beats` of nothing: empty frames, as long as a hold may be each.
std::vector<AnimationFrame> emptyBeats(DocumentState& s, int beats) {
    std::vector<AnimationFrame> out;
    for (int left = beats; left > 0; left -= AnimationFrame::kMaxHold) {
        out.push_back(blankFrame(s));
        out.back().hold = std::min(left, AnimationFrame::kMaxHold);
    }
    return out;
}

void append(std::vector<AnimationFrame>& to, std::vector<AnimationFrame> frames) {
    to.insert(to.end(), std::make_move_iterator(frames.begin()), std::make_move_iterator(frames.end()));
}

int pickAtRandom(int count) {
    return static_cast<int>(QRandomGenerator::global()->bounded(count));
}

std::function<int(int)>& labelPick() {
    static std::function<int(int)> pick = pickAtRandom;
    return pick;
}

// pickNewLabelsWith.
int newLabel(const Animation& a) {
    std::array<int, Composite::kLabels> uses{};
    for (const CompositeHandle& c : a.composites)
        if (!c->colour && c->label <= Composite::kLabels)
            ++uses[static_cast<std::size_t>(c->label - 1)];
    std::vector<int> fewest;
    for (int label = 1; label <= Composite::kLabels; ++label)
        if (uses[static_cast<std::size_t>(label - 1)] == *std::ranges::min_element(uses))
            fewest.push_back(label);
    return fewest[static_cast<std::size_t>(labelPick()(static_cast<int>(fewest.size())))];
}

QString nameOfNew(int id) {
    return QStringLiteral("Composite %1").arg(id);
}

using FramesByTrack = std::map<int, std::vector<int>>;  // a track's index, its frames' in order

bool selected(const std::vector<int>& frames, int frame) {
    return std::ranges::binary_search(frames, frame);
}

// A track's selected frames taken out of it. With `fill`, an empty frame takes their place wherever others follow, so those stay at
// their beats; the frames before and after a gap in the selection each have their own.
std::vector<AnimationFrame> takeSelected(DocumentState& s, AnimationTrack& t, const std::vector<int>& frames, bool fill) {
    std::vector<AnimationFrame> taken, left;
    int removed = 0;  // beats, since the last frame that stays
    for (int f = 0; f < t.frameCount(); ++f) {
        AnimationFrame& frame = t.frames[static_cast<std::size_t>(f)];
        if (selected(frames, f)) {
            removed += frame.hold;
            taken.push_back(std::move(frame));
            continue;
        }
        if (fill)
            append(left, emptyBeats(s, removed));
        removed = 0;
        left.push_back(std::move(frame));
    }
    t.frames = std::move(left);
    return taken;
}

// Where a composite of several tracks goes: the lowest of them shown, where its block shows; the lowest if none is.
int homeTrack(const Animation& a, const FramesByTrack& picked) {
    for (const auto& [track, frames] : picked)
        if (!a.tracks[static_cast<std::size_t>(track)].hidden)
            return track;
    return picked.begin()->first;
}

// Selected frames that are all held always have no length but the timeline's: they keep what it gives them now.
void holdPlainlyIfAllAlways(Animation& a, const FramesByTrack& picked) {
    std::vector<AnimationFrame*> frames;
    for (const auto& [track, chosen] : picked)
        for (const int f : chosen)
            frames.push_back(&a.tracks[static_cast<std::size_t>(track)].frames[static_cast<std::size_t>(f)]);
    if (!std::ranges::all_of(frames, [](const AnimationFrame* f) { return f->holdAlways; }))
        return;
    for (AnimationFrame* f : frames) {
        f->holdAlways = false;
        f->hold = std::min(f->hold, AnimationFrame::kMaxHold);
    }
}

AnimationFrame blockOf(Animation& a, const Composite& c, int beats) {
    AnimationFrame block = makeFrame(a);
    block.composite = c.id;
    block.hold = beats;
    return block;
}

// The tracks inside a new composite, the selected frames moved into them.
std::vector<AnimationTrack> innerTracks(DocumentState& s, const FramesByTrack& picked, int home) {
    Animation& a = s.animation;
    int earliest = std::numeric_limits<int>::max();
    for (const auto& [track, frames] : picked)
        earliest = std::min(earliest, a.tracks[static_cast<std::size_t>(track)].startBeat(frames.front()));
    const bool allHidden = a.tracks[static_cast<std::size_t>(home)].hidden;
    std::vector<AnimationTrack> out;
    for (const auto& [track, frames] : picked) {
        AnimationTrack& from = a.tracks[static_cast<std::size_t>(track)];
        AnimationTrack inner = makeTrack(s);
        inner.name = from.name;
        inner.label = from.label;
        inner.colour = from.colour;
        inner.opacity = from.opacity;
        inner.hidden = from.hidden && !allHidden;  // a composite shows something
        inner.frames = emptyBeats(s, from.startBeat(frames.front()) - earliest);
        append(inner.frames, takeSelected(s, from, frames, track != home));
        out.push_back(std::move(inner));
    }
    resolveHoldAlways(out);
    return out;
}

}

EditResult<int> makeComposite(DocumentState& s, std::vector<FrameCell> cells, const QString& name) {
    using R = EditResult<int>;
    ensureFrames(s);
    Animation& a = s.animation;
    cells = cleanedCells(s, std::move(cells));
    if (cells.empty())
        return R::failure(EditError::NoSuchFrame);
    const auto trackOf = [&a](const FrameCell& c) -> const AnimationTrack& { return a.tracks[static_cast<std::size_t>(c.track)]; };
    // Nested composites: the selection may hold blocks once a composite may, unless they play the one that is open.
    const bool holdsBlock = std::ranges::any_of(cells, [&](const FrameCell& c) { return frameOf(trackOf(c), c.frame).isBlock(); });
    if (auto may = blockMayGo(a.parked || holdsBlock); !may)
        return R::failure(may.error());
    if (std::ranges::any_of(cells, [&](const FrameCell& c) { return trackOf(c).locked; }))
        return R::failure(EditError::TrackLocked);
    if (s.layers.nextIdValue() >= kFirstCopyId)
        return R::failure(EditError::MoreLayersThanAFile);
    FramesByTrack picked;
    for (const FrameCell& c : cells)
        picked[c.track].push_back(c.frame);
    stashAll(s);
    holdPlainlyIfAllAlways(a, picked);
    const int home = homeTrack(a, picked);
    const int at = picked[home].front();
    Composite c;
    c.id = a.nextCompositeId++;
    c.name = name.trimmed().isEmpty() ? nameOfNew(c.id) : name.trimmed();
    c.label = newLabel(a);
    c.tracks = innerTracks(s, picked, home);
    const int beats = c.beats();
    if (beats > AnimationFrame::kMaxBlockBeats)
        return R::failure(EditError::MoreThanAFileHolds);
    AnimationTrack& on = a.tracks[static_cast<std::size_t>(home)];
    on.frames.insert(on.frames.begin() + at, blockOf(a, c, beats));
    // One fade, not two: the track's own where the block is all it holds, else the track goes on fading everything on it.
    if (on.frameCount() == 1)
        on.opacity = AnimationTrack::kFullOpacity;
    else
        c.tracks[static_cast<std::size_t>(std::distance(picked.begin(), picked.find(home)))].opacity = AnimationTrack::kFullOpacity;
    const int homeId = on.id;
    std::erase_if(a.tracks, [](const AnimationTrack& t) { return t.isDrawn() && t.frames.empty(); });
    const int id = c.id;
    a.composites.push_back(std::make_shared<const Composite>(std::move(c)));
    if (layersAndFolders(s) > file_limits::kMaxLayers)  // the empty frames that keep the timing have a layer each
        return R::failure(EditError::MoreLayersThanAFile);
    a.currentTrack = a.indexOfTrack(homeId);
    a.beat = currentTrack(s).startBeat(at);
    install(s);
    chooseTrackLayer(s);
    return id;
}

EditResult<int> newComposite(DocumentState& s) {
    using R = EditResult<int>;
    ensureFrames(s);
    Animation& a = s.animation;
    if (s.layers.nextIdValue() >= kFirstCopyId)
        return R::failure(EditError::MoreLayersThanAFile);
    Composite c;
    c.id = a.nextCompositeId++;
    c.name = nameOfNew(c.id);
    c.label = newLabel(a);
    AnimationTrack only = makeTrack(s);
    only.frames.push_back(blankFrame(s));
    c.tracks.push_back(std::move(only));
    const int id = c.id;
    a.composites.push_back(std::make_shared<const Composite>(std::move(c)));
    if (layersAndFolders(s) > file_limits::kMaxLayers)
        return R::failure(EditError::MoreLayersThanAFile);
    return id;
}

// ---- Blocks ----

EditResult<int> placeComposite(DocumentState& s, int id, int track, int at) {
    using R = EditResult<int>;
    Animation& a = s.animation;
    // Nested composites: allowed inside an open one unless it plays that one, itself or through another.
    if (auto may = blockMayGo(a.parked != nullptr); !may)
        return R::failure(may.error());
    const CompositeHandle c = a.composite(id);
    if (!c)
        return R::failure(EditError::NoSuchComposite);
    if (track == -1) {
        AnimationTrack added = makeTrack(s);
        added.name = c->name;
        a.tracks.insert(a.tracks.begin(), std::move(added));
        ++a.currentTrack;
        track = 0;
    }
    if (!isFramesTrack(s, track))
        return R::failure(EditError::NoSuchTrack);
    if (a.tracks[static_cast<std::size_t>(track)].locked)
        return R::failure(EditError::TrackLocked);
    a.currentTrack = track;
    AnimationTrack& t = currentTrack(s);
    stashTrack(s, t);
    at = std::clamp(at, 0, t.frameCount());
    t.frames.insert(t.frames.begin() + at, blockOf(a, *c, c->beats()));
    a.beat = t.startBeat(at);
    install(s);
    chooseTrackLayer(s);
    return track;
}

EditResult<int> placeComposites(DocumentState& s, const std::vector<int>& ids, int track, int at) {
    if (ids.empty())
        return EditResult<int>::failure(EditError::NoSuchComposite);
    // The last first, so each goes in front of those that follow it and the playhead ends on the first.
    for (auto id = ids.rbegin(); id != ids.rend(); ++id) {
        const EditResult<int> placed = placeComposite(s, *id, track, at);
        if (!placed)
            return placed;
        track = placed.value();
    }
    return track;
}

namespace {

// Whether `block` of `track` is a block that may be changed.
EditResult<> changeableBlock(const DocumentState& s, int track, int block) {
    if (!isFramesTrack(s, track))
        return Failure::failure(EditError::NoSuchTrack);
    const AnimationTrack& t = s.animation.tracks[static_cast<std::size_t>(track)];
    if (block < 0 || block >= t.frameCount() || !frameOf(t, block).isBlock())
        return Failure::failure(EditError::NoSuchFrame);
    return t.locked ? Failure::failure(EditError::TrackLocked) : Failure{};
}

}

EditResult<> repeatComposite(DocumentState& s, int track, int block, int times) {
    if (auto may = changeableBlock(s, track, block); !may)
        return may;
    Animation& a = s.animation;
    AnimationFrame& f = a.tracks[static_cast<std::size_t>(track)].frames[static_cast<std::size_t>(block)];
    const std::int64_t beats = std::int64_t{std::max(1, times)} * a.composite(f.composite)->beats();
    if (beats > AnimationFrame::kMaxBlockBeats)
        return Failure::failure(EditError::MoreThanAFileHolds);
    if (f.hold == beats && !f.holdAlways)
        return Failure::failure(EditError::NoChange);
    const int stayOn = a.frameId(a.currentFrame());
    f.hold = static_cast<int>(beats);
    f.holdAlways = false;  // a hold set on it
    stayOnFrame(s, stayOn);
    install(s);
    return {};
}

// ---- Break Apart ----

namespace {

// A stretch of a track that comes out of a composite: one of its frames held `beats`, or nothing for so long (null).
struct Piece {
    const AnimationFrame* frame = nullptr;
    int beats = 0;
};

// What `inner` shows over `beats` beats of a block, its composite of `length` starting over as often as fits, no piece longer than a
// hold may be. With `toTheEnd`, the beats after its last frame are pieces too. No more pieces than a file holds layers, each making
// one at least: past that the caller refuses.
std::vector<Piece> piecesOf(const AnimationTrack& inner, int length, int beats, bool toTheEnd) {
    std::vector<Piece> out;
    int kept = 0;  // the pieces up to the last frame
    const auto add = [&](const AnimationFrame* frame, int hold) {
        for (int left = hold; left > 0 && out.size() <= std::size_t(file_limits::kMaxLayers); left -= AnimationFrame::kMaxHold)
            out.push_back({frame, std::min(left, AnimationFrame::kMaxHold)});
        if (frame)
            kept = static_cast<int>(out.size());
    };
    for (int start = 0; start < beats && out.size() <= std::size_t(file_limits::kMaxLayers); start += length) {
        int at = start;
        for (const AnimationFrame& f : inner.frames) {
            const int hold = std::min(f.hold, beats - at);
            add(&f, hold);
            at += std::max(0, hold);
        }
        add(nullptr, std::min(start + length, beats) - at);
    }
    if (!toTheEnd)
        out.resize(static_cast<std::size_t>(kept));
    return out;
}

// The layers the pieces make, in a file.
std::int64_t layersOf(const std::vector<Piece>& pieces, bool inFolder) {
    std::int64_t count = 0;
    for (const Piece& p : pieces)
        count += p.frame && p.frame->layers ? p.frame->layers->nodeCount() + (inFolder ? 1 : 0) : 1;
    return count;
}

// A frame of a composite as an ordinary one: its layers with new ids, sharing their pixels; inside a folder at `folder`'s opacity,
// if given, where the track they go on has another.
AnimationFrame ordinaryFrame(DocumentState& s, const AnimationFrame& from, const FrameNodes& layers, const AnimationTrack* folder) {
    AnimationFrame f = makeFrame(s.animation);
    std::map<LayerId, LayerId> renamed;
    FrameNodes nodes;
    for (const LayerNode& n : layers)
        nodes.push_back(deepCopy(s.layers, n, renamed));
    const auto current = renamed.find(from.current);
    f.current = current != renamed.end() ? current->second : nodes.empty() ? kNoLayer : nodes.back().props.id;
    if (folder) {
        LayerNode in = trackFolder(*folder, std::move(nodes));
        in.props.id = s.layers.allocateId();
        nodes = FrameNodes{};
        nodes.push_back(std::move(in));
    }
    f.layers = FrameLayers::make(std::move(nodes));
    return f;
}

std::vector<AnimationFrame> framesOf(DocumentState& s, const std::vector<Piece>& pieces, const AnimationTrack* folder) {
    std::vector<AnimationFrame> out(pieces.size());
    std::map<const AnimationFrame*, std::vector<std::size_t>> places;
    for (std::size_t i = 0; i < pieces.size(); ++i)
        places[pieces[i].frame].push_back(i);
    for (const auto& [frame, at] : places) {
        const FrameLease layers = frame && frame->layers ? frame->layers->read() : nullptr;  // read once for all its repeats
        for (const std::size_t i : at) {
            out[i] = layers ? ordinaryFrame(s, *frame, *layers, folder) : blankFrame(s);
            out[i].hold = pieces[i].beats;
        }
    }
    return out;
}

bool roomForFolder(const AnimationTrack& inner) {
    return std::ranges::all_of(inner.frames, [](const AnimationFrame& f) {
        const FrameLease own = f.layers ? f.layers->outline() : nullptr;
        return !own ||
               std::ranges::all_of(*own, [](const LayerNode& n) { return LayerStack::folderLevels(n) < LayerStack::kMaxFolderLevels; });
    });
}

}

EditResult<> breakApart(DocumentState& s, int track, int block) {
    if (auto may = changeableBlock(s, track, block); !may)
        return may;
    Animation& a = s.animation;
    AnimationTrack& home = a.tracks[static_cast<std::size_t>(track)];
    const CompositeHandle c = a.composite(frameOf(home, block).composite);
    const int beats = frameOf(home, block).hold, start = home.startBeat(block);
    const std::size_t lowest = static_cast<std::size_t>(firstShown(c->tracks));
    // A fade of the track that takes the block's place goes onto the track where the block was all it held, else into the frames.
    const bool alone = home.frameCount() == 1 && !home.faded();
    const bool inFolder = c->tracks[lowest].faded() && !alone;
    if (inFolder && !roomForFolder(c->tracks[lowest]))
        return Failure::failure(EditError::FoldersTooDeep);
    std::vector<std::vector<Piece>> pieces;
    std::int64_t layers = layersAndFolders(s);
    for (std::size_t i = 0; i < c->tracks.size(); ++i) {
        pieces.push_back(piecesOf(c->tracks[i], c->beats(), beats, i == lowest));
        layers += layersOf(pieces.back(), inFolder && i == lowest) + (i == lowest ? 0 : start / AnimationFrame::kMaxHold + 1);
        if (layers > file_limits::kMaxLayers)
            return Failure::failure(EditError::MoreLayersThanAFile);
    }
    stashAll(s);
    std::vector<AnimationTrack> broken;
    for (std::size_t i = 0; i < c->tracks.size(); ++i) {
        const AnimationTrack& inner = c->tracks[i];
        if (i == lowest) {
            AnimationTrack t = home;
            t.frames.erase(t.frames.begin() + block);
            std::vector<AnimationFrame> own = framesOf(s, pieces[i], inFolder ? &inner : nullptr);
            t.frames.insert(t.frames.begin() + block, std::make_move_iterator(own.begin()), std::make_move_iterator(own.end()));
            if (alone)
                t.opacity = inner.opacity;
            broken.push_back(std::move(t));
            continue;
        }
        AnimationTrack t = makeTrack(s);
        t.name = inner.name;
        t.label = inner.label;
        t.colour = inner.colour;
        t.hidden = inner.hidden || home.hidden;
        t.opacity = (inner.opacity * home.opacity + AnimationTrack::kFullOpacity / 2) / AnimationTrack::kFullOpacity;  // to the nearest
        t.frames = emptyBeats(s, start);
        append(t.frames, framesOf(s, pieces[i], nullptr));
        if (!pieces[i].empty())
            broken.push_back(std::move(t));
    }
    const int homeId = home.id;
    a.tracks.erase(a.tracks.begin() + track);
    a.tracks.insert(a.tracks.begin() + track, std::make_move_iterator(broken.begin()), std::make_move_iterator(broken.end()));
    a.currentTrack = a.indexOfTrack(homeId);
    a.beat = start;
    install(s);
    chooseTrackLayer(s);
    return {};
}

// ---- The list ----

EditResult<> renameComposite(DocumentState& s, int id, const QString& name) {
    const CompositeHandle c = s.animation.composite(id);
    if (!c)
        return Failure::failure(EditError::NoSuchComposite);
    const QString wanted = name.trimmed();
    if (wanted.isEmpty() || wanted == c->name)
        return Failure::failure(EditError::NoChange);
    Composite named = *c;
    named.name = wanted;
    replaceComposite(s.animation, std::move(named));
    return {};
}

void pickNewLabelsWith(std::function<int(int count)> pick) {
    labelPick() = pick ? std::move(pick) : pickAtRandom;
}

namespace {

EditResult<> setColours(DocumentState& s, const std::vector<int>& ids, const std::function<void(Composite&)>& set) {
    bool changed = false;
    for (const int id : ids) {
        const CompositeHandle c = s.animation.composite(id);
        if (!c)
            return Failure::failure(EditError::NoSuchComposite);
        Composite coloured = *c;
        set(coloured);
        if (coloured.label == c->label && coloured.colour == c->colour)
            continue;
        replaceComposite(s.animation, std::move(coloured));
        changed = true;
    }
    return changed ? EditResult<>{} : Failure::failure(EditError::NoChange);
}

}

EditResult<> labelComposites(DocumentState& s, const std::vector<int>& ids, int label) {
    return setColours(s, ids, [label](Composite& c) {
        c.label = label;
        c.colour.reset();
    });
}

EditResult<> colourComposites(DocumentState& s, const std::vector<int>& ids, QRgb colour) {
    return setColours(s, ids, [colour](Composite& c) { c.colour = QColor::fromRgb(colour).rgb(); });  // opaque
}

std::vector<FrameCell> ordinaryFrames(const Animation& a, std::vector<FrameCell> cells) {
    std::erase_if(cells, [&a](const FrameCell& c) {
        return !a.tracks.empty() && a.tracks[static_cast<std::size_t>(c.track)].frames[static_cast<std::size_t>(c.frame)].isBlock();
    });
    return cells;
}

std::vector<CompositeUse> usesOf(const Animation& a, const std::vector<int>& ids) {
    const auto among = [&ids](const AnimationFrame& f) { return f.isBlock() && std::ranges::find(ids, f.composite) != ids.end(); };
    std::vector<CompositeUse> uses;
    for (const int id : ids)
        for (const AnimationTrack& t : std::views::reverse(canvasTracks(a)))
            if (const auto times = std::ranges::count(t.frames, id, &AnimationFrame::composite); times > 0)
                uses.push_back({id, t.name, static_cast<int>(times), t.locked, std::ranges::all_of(t.frames, among)});
    return uses;
}

int blocksOf(const Animation& a, int id) {
    int count = 0;
    for (const CompositeUse& use : usesOf(a, {id}))
        count += use.times;
    return count;
}

CompositeDeletion deletionOf(const Animation& a, const std::vector<int>& ids) {
    CompositeDeletion out;
    for (const int id : ids) {
        if (!a.composite(id))
            continue;
        std::vector<CompositeUse> locked = usesOf(a, {id});
        std::erase_if(locked, [](const CompositeUse& use) { return !use.locked; });
        if (id == a.openComposite()) {
            out.open = id;
        } else if (!locked.empty()) {
            out.locked.push_back(id);
            out.lockedUses.insert(out.lockedUses.end(), locked.begin(), locked.end());
        } else {
            out.gone.push_back(id);
        }
    }
    out.uses = usesOf(a, out.gone);
    return out;
}

namespace {

// The blocks of `gone` out of a timeline's tracks. `beat` stays in the frame the current track shows there, or goes to the start of
// the first frame after it that stays, else of the last.
void takeBlocksOut(DocumentState& s, std::vector<AnimationTrack>& tracks, int currentTrack, int& beat, const std::vector<int>& gone) {
    const auto goes = [&gone](const AnimationFrame& f) { return f.isBlock() && std::ranges::find(gone, f.composite) != gone.end(); };
    for (std::size_t i = 0; i < tracks.size(); ++i) {
        AnimationTrack& t = tracks[i];
        if (std::ranges::none_of(t.frames, goes))
            continue;
        const int shown = t.frameAtBeat(beat);
        const int into = goes(frameOf(t, shown)) ? 0 : beat - t.startBeat(shown);
        const auto stays = std::find_if_not(t.frames.begin() + shown, t.frames.end(), goes);
        const int keep = stays != t.frames.end() ? stays->id : 0;
        std::erase_if(t.frames, goes);
        keepOneFrame(s, t);
        if (static_cast<int>(i) == currentTrack)
            beat = keep ? t.startBeat(t.indexOfFrame(keep)) + into : t.startBeat(t.frameCount() - 1);
    }
    resolveHoldAlways(tracks);
    // Past its own track's end the playhead may have been on beats that only another track had.
    beat = std::min(beat, std::ranges::max(tracks | std::views::transform(&AnimationTrack::totalBeats)) - 1);
}

}

EditResult<> deleteComposites(DocumentState& s, const std::vector<int>& ids) {
    Animation& a = s.animation;
    const CompositeDeletion plan = deletionOf(a, ids);
    if (plan.gone.empty())
        return Failure::failure(plan.open             ? EditError::CompositeOpen
                                : plan.locked.empty() ? EditError::NoSuchComposite
                                                      : EditError::TrackLocked);
    std::erase_if(a.composites, [&](const CompositeHandle& c) { return std::ranges::find(plan.gone, c->id) != plan.gone.end(); });
    if (plan.uses.empty())
        return {};
    if (a.parked) {
        ParkedTimeline parked = *a.parked;
        takeBlocksOut(s, parked.tracks, parked.currentTrack, parked.beat, plan.gone);
        a.parked = std::make_shared<const ParkedTimeline>(std::move(parked));
        return {};
    }
    stashAll(s);
    takeBlocksOut(s, a.tracks, a.currentTrack, a.beat, plan.gone);
    install(s);
    chooseTrackLayer(s);
    return {};
}

namespace {

// "Walk" where no composite has the name, else "Walk copy", then "Walk copy 2" and so on.
QString freeName(const Animation& a, const QString& wanted) {
    const auto taken = [&a](const QString& name) {
        return std::ranges::any_of(a.composites, [&](const CompositeHandle& c) { return c->name == name; });
    };
    if (!taken(wanted))
        return wanted;
    const QString copy = QStringLiteral("%1 copy").arg(wanted);
    QString name = copy;
    for (int n = 2; taken(name); ++n)
        name = QStringLiteral("%1 %2").arg(copy).arg(n);
    return name;
}

// A frame's layers as Canvas Size leaves them on a canvas of `to`, kept in the middle.
FrameNodes fitted(FrameNodes layers, const QSize& from, const QSize& to) {
    if (from == to || layers.empty())
        return layers;
    DocumentState t;
    t.layers = LayerStack(from);
    t.layers.root().children = std::move(layers);
    (void)layer_ops::resizeCanvas(t, to, layer_ops::canvasOffset(from, to, Qt::AlignCenter));
    return std::move(t.layers.root().children);
}

int layersIn(const Composite& c) {
    int count = 0;
    for (const AnimationTrack& t : c.tracks)
        for (const AnimationFrame& f : t.frames)
            count += f.layers ? f.layers->nodeCount() : 0;
    return count;
}

}

EditResult<int> adoptComposite(DocumentState& s, const Composite& from, const QSize& canvas) {
    Animation& a = s.animation;
    if (layersAndFolders(s) + layersIn(from) > file_limits::kMaxLayers || s.layers.nextIdValue() >= kFirstCopyId)
        return EditResult<int>::failure(EditError::MoreLayersThanAFile);
    if (a.composites.size() >= std::size_t(file_limits::kMaxComposites))
        return EditResult<int>::failure(EditError::MoreThanAFileHolds);
    Composite c = from;
    c.id = a.nextCompositeId++;
    c.name = freeName(a, from.name);
    c.label = newLabel(a);
    c.colour.reset();
    for (AnimationTrack& t : c.tracks) {
        t.id = a.nextTrackId++;
        for (AnimationFrame& f : t.frames) {
            FrameNodes own = f.layers ? fitted(*f.layers->read(), canvas, s.layers.size()) : FrameNodes{};
            layer_ops::relight(own, s.globalLight);
            AnimationFrame copy = ordinaryFrame(s, f, own, nullptr);
            copy.hold = f.hold;
            copy.holdAlways = f.holdAlways;
            f = std::move(copy);
        }
    }
    a.composites.push_back(std::make_shared<const Composite>(std::move(c)));
    return a.composites.back()->id;
}

CopiedComposites copiedComposites(const DocumentState& s, const std::vector<int>& ids) {
    CopiedComposites out{s.layers.size(), {}};
    for (const CompositeHandle& c : s.animation.composites) {
        if (std::ranges::find(ids, c->id) == ids.end())
            continue;
        if (c->id != s.animation.openComposite()) {
            out.composites.push_back(c);
            continue;
        }
        Composite open = *c;  // its tracks are the timeline's
        open.tracks = stashed(s).animation.tracks;
        out.composites.push_back(std::make_shared<const Composite>(std::move(open)));
    }
    return out;
}

EditResult<std::vector<int>> pasteComposites(DocumentState& s, const CopiedComposites& copied) {
    using R = EditResult<std::vector<int>>;
    if (copied.composites.empty())
        return R::failure(EditError::NoSuchComposite);
    ensureFrames(s);
    std::vector<int> ids;
    for (const CompositeHandle& c : copied.composites) {
        const EditResult<int> added = adoptComposite(s, *c, copied.canvas);
        if (!added)
            return R::failure(added.error());
        ids.push_back(added.value());
    }
    return ids;
}

}
