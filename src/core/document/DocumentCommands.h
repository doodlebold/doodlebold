#pragma once

#include "core/document/Document.h"
#include "core/document/UndoDisk.h"

#include <QUndoCommand>

#include <memory>
#include <optional>
#include <utility>

namespace doodlebold {

// Undo step for structural and property edits: the whole document state before and after (tiles are shared, so this costs
// pointers), each with its frames at the playhead put away into their handles (animation_ops::stashed), so a step never keeps a
// frame's layers in memory after the frame has left it. The first redo() is a no-op because the edit was already applied when
// it was pushed.
class StateCommand : public QUndoCommand {
public:
    StateCommand(Document* doc, DocumentState before, DocumentState after, const QString& text, int mergeKey, LayerId mergeLayer,
                 StepChanges changes = StepChanges::Any);
    void undo() override;
    void redo() override;
    int id() const override { return m_mergeKey > 0 ? m_mergeKey : -1; }
    bool mergeWith(const QUndoCommand* other) override;
    StepChanges changes() const { return m_changes; }

private:
    Document* m_doc;
    DocumentState m_before;
    DocumentState m_after;
    int m_mergeKey;
    LayerId m_mergeLayer;
    StepChanges m_changes;
    bool m_firstRedo = true;
};

// Undo step for painting: the tiles a stroke or fill changed, before and after. Kept in RAM, or written to disk (UndoDisk) and
// read back for each undo and redo, or let go (its pixels freed and undoing to it refused).
class TileEditCommand : public QUndoCommand, private UndoDisk::Step {
public:
    TileEditCommand(Document* doc, LayerId layer, TileMap before, TileMap after, const QString& text);
    ~TileEditCommand() override;
    TileEditCommand(const TileEditCommand&) = delete;
    TileEditCommand& operator=(const TileEditCommand&) = delete;
    void undo() override;
    void redo() override;
    // Only the tiles it puts back: its after tiles are the layer's own, or the next step's before, and would be counted twice.
    // None once its tiles are on disk or let go.
    std::int64_t heldBytes() const;
    void letPixelsGo();
    bool pixelsLetGo() const { return m_place == Place::LetGo; }
    // In RAM and not sent to disk.
    bool inMemory() const { return m_place == Place::Memory; }
    // Its tiles are written on the disk's thread; it keeps them in RAM, and undoes and redoes with them, until that's done.
    void sendToDisk(std::shared_ptr<UndoDisk> disk);
    bool onDisk() const { return m_place == Place::Disk; }
    // Reads the tiles undo (before) or redo (after) puts back, if they are on disk, for that undo or redo to take; false if they
    // can't be read.
    bool bringBack(bool before);

private:
    enum class Place {
        Memory,
        Writing,
        Disk,
        LetGo
    };
    void writeDone(bool written) override;
    void mustLetGo() override;
    void putBack(const TileMap& held, bool before);

    Document* m_doc;
    LayerId m_layer;
    TileMap m_before;
    TileMap m_after;
    bool m_firstRedo = true;
    Place m_place = Place::Memory;
    std::shared_ptr<UndoDisk> m_disk;
    UndoDisk::StepId m_diskId = 0;
    std::optional<std::pair<bool, TileMap>> m_broughtBack;  // which map bringBack read (true: before), and its tiles
};

}
