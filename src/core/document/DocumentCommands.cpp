#include "core/document/DocumentCommands.h"

#include <QDebug>

namespace doodlebold {

StateCommand::StateCommand(Document* doc, DocumentState before, DocumentState after, const QString& text, int mergeKey, LayerId mergeLayer,
                           StepChanges changes)
    : QUndoCommand(text),
      m_doc(doc),
      m_before(animation_ops::stashed(std::move(before))),
      m_after(animation_ops::stashed(std::move(after))),
      m_mergeKey(mergeKey),
      m_mergeLayer(mergeLayer),
      m_changes(changes) {}

void StateCommand::undo() {
    m_doc->restoreState(animation_ops::unstashed(m_before));
}

void StateCommand::redo() {
    if (m_firstRedo) {
        m_firstRedo = false;
        return;
    }
    m_doc->restoreState(animation_ops::unstashed(m_after));
}

bool StateCommand::mergeWith(const QUndoCommand* other) {
    const auto* o = static_cast<const StateCommand*>(other);
    if (o->m_mergeLayer != m_mergeLayer)
        return false;
    m_after = o->m_after;
    return true;
}

TileEditCommand::TileEditCommand(Document* doc, LayerId layer, TileMap before, TileMap after, const QString& text)
    : QUndoCommand(text), m_doc(doc), m_layer(layer), m_before(std::move(before)), m_after(std::move(after)) {}

// The undo stack deletes a step at its limit, or with the redo steps a new step replaces: its file goes with it.
TileEditCommand::~TileEditCommand() {
    if (m_disk)
        m_disk->forget(m_diskId);
}

void TileEditCommand::undo() {
    putBack(m_before, true);
}

void TileEditCommand::redo() {
    if (m_firstRedo) {
        m_firstRedo = false;
        return;
    }
    putBack(m_after, false);
}

// A step on disk reads its tiles back, unless Document::undo or redo already did (bringBack), and keeps them no longer than
// it takes to put them back.
void TileEditCommand::putBack(const TileMap& held, bool before) {
    if (m_place != Place::Disk) {
        m_doc->restoreTiles(m_layer, held);
        return;
    }
    if (!m_broughtBack || m_broughtBack->first != before)
        bringBack(before);
    if (m_broughtBack)
        m_doc->restoreTiles(m_layer, m_broughtBack->second);
    m_broughtBack.reset();
}

bool TileEditCommand::bringBack(bool before) {
    if (m_place != Place::Disk)
        return true;
    std::optional<TileMap> tiles = m_disk->read(m_diskId, before);
    if (!tiles) {
        qWarning().noquote() << "An undo step on disk could not be read back:" << text();
        m_broughtBack.reset();
        return false;
    }
    m_broughtBack.emplace(before, std::move(*tiles));
    return true;
}

std::int64_t TileEditCommand::heldBytes() const {
    std::int64_t tiles = 0;
    for (const auto& [coord, tile] : m_before)
        tiles += tile ? 1 : 0;
    return tiles * static_cast<std::int64_t>(sizeof(Tile));
}

void TileEditCommand::letPixelsGo() {
    if (m_disk)
        m_disk->forget(m_diskId);
    m_disk.reset();
    m_before = {};
    m_after = {};
    m_broughtBack.reset();
    m_place = Place::LetGo;
}

void TileEditCommand::sendToDisk(std::shared_ptr<UndoDisk> disk) {
    m_disk = std::move(disk);
    m_diskId = m_disk->write(this, m_before, m_after, heldBytes());
    m_place = Place::Writing;
}

void TileEditCommand::writeDone(bool written) {
    if (!written) {
        mustLetGo();
        return;
    }
    m_before = {};
    m_after = {};
    m_place = Place::Disk;
}

void TileEditCommand::mustLetGo() {
    m_doc->letUndoGoThrough(this);
}

}
