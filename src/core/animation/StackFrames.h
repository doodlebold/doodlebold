#pragma once

#include "core/animation/AnimationOps.h"

#include <map>
#include <vector>

// How the tracks' frames go in and out of the layer stack at the playhead, and the small parts the frame operations are made of:
// shared by AnimationOps.cpp and Composites.cpp, for no one else.
namespace doodlebold::animation_ops {

// New ids for a layer and everything inside it; with `renamed`, which old one became which.
void reassignIds(LayerStack& stack, LayerNode& n, std::map<LayerId, LayerId>* renamed = nullptr);
// The same layer with new ids.
LayerNode deepCopy(LayerStack& stack, const LayerNode& n, std::map<LayerId, LayerId>& renamed);
AnimationFrame makeFrame(Animation& a);
LayerNode folderNode(const QString& name, int opacity, std::vector<LayerNode> children);
// A faded track's layers as one folder at its opacity (AnimationTrack::kFullOpacity says why a folder).
LayerNode trackFolder(const AnimationTrack& t, std::vector<LayerNode> layers);
std::vector<LayerNode>& topLevel(DocumentState& s);
AnimationTrack& currentTrack(DocumentState& s);
bool validTrack(const DocumentState& s, int track);
bool isFramesTrack(const DocumentState& s, int track);
bool contains(const LayerNode& n, LayerId id);

// The track's layers in the stack, in the stack's order.
std::vector<const LayerNode*> stackLayers(const DocumentState& s, const AnimationTrack& t);
// Moves a track's layers out of the stack into its frame's handle, remembering which of them was current.
void stashTrack(DocumentState& s, AnimationTrack& t);
// Puts a track's frame's layers into the stack (where normalize's order puts them), copies sharing the handle's tiles; the
// track holds the handle and its layers while they are there (AnimationTrack::loaded).
void loadTrack(DocumentState& s, AnimationTrack& t, int frame);
// Takes a block's copies out of the stack. The track stays on the block, as a file has it: nothing of its own in the stack.
void dropBlockCopies(DocumentState& s, AnimationTrack& t);
// Each track's layers, the lowest track first.
void arrange(DocumentState& s);
// The layer a track's frame had current; its top layer if that one is gone.
LayerId rememberedLayer(const DocumentState& s, const AnimationTrack& t);
void keepMaskTarget(DocumentState& s);
// The current track's layer becomes the current layer, when the track is shown and has one.
void chooseTrackLayer(DocumentState& s);
// The frame in the stack that holds the current layer remembers it.
void noteCurrentLayer(DocumentState& s);
// A current layer that left the stack is replaced: by the one in use on the current track, else on the topmost track with layers
// there, and its frame remembers it. Files call the same one current, so a canvas read back has the one it was saved with.
void keepCurrentLayer(DocumentState& s);
// Every shown track puts its frame at the playhead into the stack; a hidden one none.
void install(DocumentState& s);

// The track's frame that a frame edit leaves the playhead on: the same frame (by id) if it is still there.
void stayOnFrame(DocumentState& s, int frameId);
AnimationTrack makeTrack(DocumentState& s);
// A new frame as New Frame and + Track make it: a frame's layers are its own, so it starts with one empty layer, named as a
// frame's first ("Layer1"), not copied from or numbered after another frame's.
AnimationFrame blankFrame(DocumentState& s);
// A track whose last frames were taken out with a block among them gets one, empty.
void keepOneFrame(DocumentState& s, AnimationTrack& t);
// A layer or folder and everything inside it, counted.
int nodesIn(const LayerNode& n);
// The cells of drawn tracks' frames, in order, without repeats or ones outside them.
std::vector<FrameCell> cleanedCells(const DocumentState& s, std::vector<FrameCell> cells);

}
