#pragma once

#include "core/layers/LayerStack.h"

#include <QImage>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace doodlebold {

class FrameStore;
struct PackedFrame;
struct FramePreview;
struct FrameFileRef;  // where in a saved .doodle a frame's pixels are (DoodleFormat): for recovery copies to point at

using FrameNodes = std::vector<LayerNode>;
// A frame's layers held in memory: whoever holds one keeps them there while using them (a composite, an export worker, the file
// writer), so they never vanish under it. Give it a name: `for (n : *h->read())` lets go of them before its first turn.
using FrameLease = std::shared_ptr<const FrameNodes>;

// The layers of a frame away from the playhead, bottom → top: one value that never changes, shared by every copy of the
// document's state (Document::apply's, the undo steps', export's and saving's). Undo steps hold whole states, so a frame's tiles
// can only leave memory if every copy lets go of them at once: they all hold this one handle. An edit to such a frame makes a
// new handle and leaves this one as it was.
//
// With a frame store (FrameStore::shared), the store packs every handle once, on its own thread, and lets go of the layers of
// those used least recently past its budget; read() brings them back. Safe to use on any thread.
class FrameLayers : public std::enable_shared_from_this<FrameLayers> {
public:
    // A handle holding `nodes`, given to the frame store if there is one; none for no layers (a frame without layers has a null
    // handle).
    static std::shared_ptr<const FrameLayers> make(FrameNodes nodes);
    // Reads a frame's layers from the file it was opened from: `outline`'s with their pixels, or nothing if they can't be read.
    using Loader = std::function<std::optional<FrameNodes>(const FrameNodes& outline)>;
    // A frame whose pixels wait in its file until read (opening on demand, frames-off-memory design part 6): its layers without
    // pixels, whether it has a drawing, and how to read them. The file stays its copy: read, its layers are kept in memory while
    // used and let go of again at no cost, never packed into the store (storage item 1).
    static std::shared_ptr<const FrameLayers> fromFile(FrameNodes outline, bool hasDrawing, Loader load,
                                                       std::shared_ptr<const FrameFileRef> ref = nullptr);
    // The frame was just saved into a file, as `load` reads it back: the file is its copy from now on, as for a frame opened from
    // it, and any copy the store packed is let go of. Only after the file is committed (FileController's Save and Save As).
    void keepIn(Loader load, std::shared_ptr<const FrameFileRef> ref = nullptr) const;
    // Whether a file is the frame's copy (fromFile, keepIn), and where in it, if known: a recovery copy writes that, not the pixels.
    bool inFile() const;
    std::shared_ptr<const FrameFileRef> fileRef() const;
    // The file stops being the frame's copy, before it is written over where files aren't held open: the store packs the frame
    // like any other. Only while its layers are in memory (held by the caller); else nothing changes.
    void dropFile() const;

    ~FrameLayers();
    FrameLayers(const FrameLayers&) = delete;
    FrameLayers& operator=(const FrameLayers&) = delete;

    // The layers, held in memory while the lease lives: read back from the store if it let go of them, or from the file.
    FrameLease read() const;
    // The layers without needing their pixels (the file's manifest): with them where they are in memory, else without.
    FrameLease outline() const;
    // Where the tiles of a frame packed in the store are, while its layers aren't in memory: for counting them without reading any.
    // Null otherwise.
    std::shared_ptr<const PackedFrame> packedOnly() const;
    // The layers for one look, kept nowhere: from memory where they are, else unpacked from the store's copy or read from the file,
    // without the store adopting them, so nothing stays in memory once the lease is let go. Null if they can't be read (from a
    // damaged packing or a file that changed). For a save checking what it wrote against what it read back (DoodleFormat).
    FrameLease peek() const;

    // What is known of the layers without reading them.
    bool holds(LayerId id) const;      // a layer or folder of them, at any depth
    int nodeCount() const { return static_cast<int>(m_ids.size()); }  // their layers and folders, at any depth
    bool hasDrawing() const { return m_hasDrawing; }
    // Whether their layers are in memory now, for tests and the store's own accounting.
    bool inMemory() const;
    // Whether some of their tiles could not be read back from the store's files, or the last read from the file they wait in
    // failed: those show transparent, and the frame must not be saved as if they were (DoodleFormat refuses). A frame waiting in
    // its file tries it again at each read until one succeeds.
    bool damaged() const { return m_damaged; }
    // Its preview (FramePreview), decoded; null until the store has made it, or without a store.
    QImage previewImage() const;

private:
    friend class FrameStore;
    struct Key {};  // only make() makes one

public:
    FrameLayers(Key, FrameNodes nodes);
    FrameLayers(Key, FrameLease outline, bool hasDrawing, Loader load);

private:
    // The layers in memory, if anyone holds them.
    FrameLease liveNodes() const;

    mutable std::mutex m_mutex;  // guards the ones below up to m_store; taken before any of the store's own locks, never after
    mutable FrameLease m_resident;                 // held by the store while it keeps the layers in memory
    mutable std::weak_ptr<const FrameNodes> m_live;  // the layers in memory while anyone holds them: never two copies
    mutable std::shared_ptr<const PackedFrame> m_packed;  // set once packed, for its whole life: letting go again is free
    mutable std::shared_ptr<const FramePreview> m_preview;  // made with the packing
    mutable Loader m_load;          // for a frame whose copy is a file: how to read it from there
    mutable FrameLease m_outline;   // then, its layers without pixels, what m_load reads into
    mutable std::shared_ptr<const FrameFileRef> m_fileRef;  // and where in the file, when known
    std::weak_ptr<FrameStore> m_store;
    mutable std::atomic<bool> m_damaged{false};
    std::vector<LayerId> m_ids;  // sorted
    bool m_hasDrawing = false;
};

using FrameHandle = std::shared_ptr<const FrameLayers>;

// Whether a layer, or anything inside a folder, has pixels.
bool layerHasDrawing(const LayerNode& n);
// Whether two lists of layers are the same: the same settings, masks and text, and the same tiles by address (tiles are
// shared until painted, so a layer loaded from a handle and not painted since still has the handle's own).
bool sameLayers(const FrameNodes& a, const std::vector<const LayerNode*>& b);

}
