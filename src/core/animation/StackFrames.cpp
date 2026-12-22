#include "core/animation/StackFrames.h"

#include "core/animation/Composites.h"

#include <algorithm>
#include <atomic>
#include <limits>
#include <numeric>
#include <ranges>

namespace doodlebold::animation_ops {

void reassignIds(LayerStack& stack, LayerNode& n, std::map<LayerId, LayerId>* renamed) {
    const LayerId old = n.props.id;
    n.props.id = stack.allocateId();
    if (renamed)
        (*renamed)[old] = n.props.id;
    for (LayerNode& c : n.children)
        reassignIds(stack, c, renamed);
}

LayerNode deepCopy(LayerStack& stack, const LayerNode& n, std::map<LayerId, LayerId>& renamed) {
    LayerNode out = n;  // shares tiles until either side is painted
    reassignIds(stack, out, &renamed);
    return out;
}

AnimationFrame makeFrame(Animation& a) {
    AnimationFrame f;
    f.id = a.nextFrameId++;
    return f;
}

LayerNode folderNode(const QString& name, int opacity, std::vector<LayerNode> children) {
    LayerNode n;
    n.props.kind = LayerKind::Folder;
    n.props.name = name;
    n.props.mode = BlendMode::Normal;
    n.props.opacity = opacity;
    n.children = std::move(children);
    return n;
}

LayerNode trackFolder(const AnimationTrack& t, std::vector<LayerNode> layers) {
    return folderNode(t.name, t.opacity, std::move(layers));
}

std::vector<LayerNode>& topLevel(DocumentState& s) {
    return s.layers.root().children;
}

AnimationTrack& currentTrack(DocumentState& s) {
    return s.animation.tracks[static_cast<std::size_t>(s.animation.currentTrack)];
}

bool validTrack(const DocumentState& s, int track) {
    return track >= 0 && track < s.animation.trackCount();
}

bool isFramesTrack(const DocumentState& s, int track) {
    return validTrack(s, track) && s.animation.tracks[static_cast<std::size_t>(track)].hasFrames();
}

bool contains(const LayerNode& n, LayerId id) {
    return n.props.id == id || std::ranges::any_of(n.children, [id](const LayerNode& c) { return contains(c, id); });
}

std::vector<const LayerNode*> stackLayers(const DocumentState& s, const AnimationTrack& t) {
    std::vector<const LayerNode*> out;
    for (const LayerNode& n : s.layers.root().children)
        if (t.owns(n.props.id))
            out.push_back(&n);
    return out;
}

namespace {

// The handle for a track's layers in the stack: the one they were loaded from while they are still exactly its layers, so
// looking at frames never makes a handle; else a new one.
FrameHandle handleFor(const AnimationTrack& t, FrameNodes own) {
    std::vector<const LayerNode*> listed;
    for (const LayerNode& n : own)
        listed.push_back(&n);
    if (t.loadedNodes && sameLayers(*t.loadedNodes, listed))
        return t.loaded;
    return FrameLayers::make(std::move(own));
}

}

void dropBlockCopies(DocumentState& s, AnimationTrack& t) {
    std::erase_if(topLevel(s), [&](const LayerNode& n) { return t.owns(n.props.id); });
    t.layers.clear();
    t.loadedNodes.reset();
    t.shown.reset();
    t.shownBeat = 0;
}

void stashTrack(DocumentState& s, AnimationTrack& t) {
    if (t.current < 0)
        return;
    if (t.onBlock()) {  // copies: the frames they are of keep the layers
        dropBlockCopies(s, t);
        t.current = -1;
        return;
    }
    AnimationFrame& f = t.frames[static_cast<std::size_t>(t.current)];
    std::vector<LayerNode>& kids = topLevel(s);
    const auto own = std::ranges::stable_partition(kids, [&](const LayerNode& n) { return !t.owns(n.props.id); }).begin();
    if (std::any_of(own, kids.end(), [&](const LayerNode& n) { return contains(n, s.current); }))
        f.current = s.current;
    FrameNodes taken(std::make_move_iterator(own), std::make_move_iterator(kids.end()));
    kids.erase(own, kids.end());
    f.layers = handleFor(t, std::move(taken));
    t.loaded.reset();
    t.loadedNodes.reset();
    t.layers.clear();
    t.current = -1;
}

void loadTrack(DocumentState& s, AnimationTrack& t, int frame) {
    t.current = frame;
    AnimationFrame& f = t.frames[static_cast<std::size_t>(frame)];
    if (!f.layers)
        return;
    t.loadedNodes = f.layers->read();
    t.loaded = std::exchange(f.layers, nullptr);
    for (const LayerNode& n : *t.loadedNodes) {
        t.layers.push_back(n.props.id);
        topLevel(s).push_back(n);
    }
}

namespace {

// The ids block copies get, handed out in turn over the whole program: going back to an earlier state never gives an id it had to
// another picture, which whatever keeps something by a layer's id would then show. They start over after a thousand million.
LayerId nextCopyId() {
    static std::atomic<std::uint32_t> next{0};
    constexpr std::uint32_t kCopyIds = std::numeric_limits<std::uint32_t>::max() - kFirstCopyId;
    return LayerId(kFirstCopyId + next++ % kCopyIds);
}

void giveCopyIds(LayerNode& n) {
    n.props.id = nextCopyId();
    for (LayerNode& c : n.children)
        giveCopyIds(c);
}

// Whether the copies in the stack are what the block at `beat` shows.
bool showsBlockAt(const Animation& a, const AnimationTrack& t, int beat) {
    return t.shown && t.shown == a.composite(t.frames[static_cast<std::size_t>(t.current)].composite) &&
           t.shownBeat == compositeBeat(a, t, beat);
}

// Copies of what the block at the playhead shows into the stack, sharing the frames' tiles, for the canvas to show and colours and
// pixels to be taken from as from any layer. With ids of their own: the same composite can be on two tracks at one beat, and
// undoing a stroke must find the layer it was painted on, never a copy.
void loadBlock(DocumentState& s, AnimationTrack& t) {
    FrameNodes copies = blockLayers(s.animation, t, s.animation.beat);
    for (LayerNode& n : copies) {
        giveCopyIds(n);
        t.layers.push_back(n.props.id);
        topLevel(s).push_back(n);
    }
    t.loadedNodes = std::make_shared<const FrameNodes>(std::move(copies));
    t.shown = s.animation.composite(t.frames[static_cast<std::size_t>(t.current)].composite);
    t.shownBeat = compositeBeat(s.animation, t, s.animation.beat);
}

// A shown track has its frame at the playhead in the stack, a hidden one none. On a block the frame may be the same and the picture
// not: the playhead moved inside it, or its composite changed.
void installTrack(DocumentState& s, AnimationTrack& t) {
    const int beat = s.animation.beat;
    const int wanted = t.hidden || !t.showsAt(beat) ? -1 : t.frameAtBeat(beat);
    if (t.current == wanted && (!t.onBlock() || showsBlockAt(s.animation, t, beat)))
        return;
    stashTrack(s, t);
    if (wanted < 0)
        return;
    loadTrack(s, t, wanted);
    if (t.onBlock())
        loadBlock(s, t);
}

}

void arrange(DocumentState& s) {
    const Animation& a = s.animation;
    const auto rank = [&](const LayerNode& n) { return a.trackOfLayer(n.props.id); };
    std::stable_sort(topLevel(s).begin(), topLevel(s).end(), [&](const LayerNode& x, const LayerNode& y) { return rank(x) < rank(y); });
}

LayerId rememberedLayer(const DocumentState& s, const AnimationTrack& t) {
    if (t.current < 0)
        return kNoLayer;
    const LayerId remembered = t.frames[static_cast<std::size_t>(t.current)].current;
    const auto holds = [&](LayerId top) {
        const LayerNode* n = s.layers.find(top);
        return n && contains(*n, remembered);
    };
    const bool mine = std::ranges::any_of(t.layers, holds);
    return mine ? remembered : t.layers.empty() ? kNoLayer : t.layers.back();
}

void keepMaskTarget(DocumentState& s) {
    if (const LayerNode* n = s.layers.find(s.current); !n || !n->mask)
        s.maskTarget = false;
}

void chooseTrackLayer(DocumentState& s) {
    if (const LayerId id = rememberedLayer(s, currentTrack(s)); id != kNoLayer)
        s.current = id;
    keepMaskTarget(s);
}

void keepCurrentLayer(DocumentState& s) {
    if (s.layers.find(s.current))
        return;
    s.current = rememberedLayer(s, currentTrack(s));
    if (s.current == kNoLayer && !topLevel(s).empty())
        s.current = topLevel(s).back().props.id;
    keepMaskTarget(s);
}

void install(DocumentState& s) {
    for (AnimationTrack& t : s.animation.tracks)
        if (t.hasFrames())
            installTrack(s, t);
    arrange(s);
    keepCurrentLayer(s);
}

void stayOnFrame(DocumentState& s, int frameId) {
    const int at = currentTrack(s).indexOfFrame(frameId);
    if (at >= 0 && currentTrack(s).frameAtBeat(s.animation.beat) != at)
        s.animation.beat = currentTrack(s).startBeat(at);
}

AnimationTrack makeTrack(DocumentState& s) {
    Animation& a = s.animation;
    AnimationTrack t;
    t.id = a.nextTrackId++;
    t.name = QStringLiteral("Track %1").arg(t.id);
    t.current = -1;
    return t;
}

AnimationFrame blankFrame(DocumentState& s) {
    AnimationFrame f = makeFrame(s.animation);
    FrameNodes nodes;
    nodes.push_back(s.layers.makeRaster(LayerStack::layerName(1)));
    f.current = nodes.back().props.id;
    f.layers = FrameLayers::make(std::move(nodes));
    return f;
}

int nodesIn(const LayerNode& n) {
    return std::accumulate(n.children.begin(), n.children.end(), 1, [](int count, const LayerNode& c) { return count + nodesIn(c); });
}

std::vector<FrameCell> cleanedCells(const DocumentState& s, std::vector<FrameCell> cells) {
    std::ranges::sort(cells);
    cells.erase(std::ranges::unique(cells).begin(), cells.end());
    std::erase_if(cells, [&](const FrameCell& c) {
        return !isFramesTrack(s, c.track) || c.frame < 0 || c.frame >= s.animation.tracks[static_cast<std::size_t>(c.track)].frameCount();
    });
    return cells;
}

}
