#pragma once

#include <QFile>
#include <QString>

namespace doodlebold::io {

// A file written without ever leaving its old version damaged: written whole to a temporary file in the same folder, made
// durable, and only then put in the old one's place in one step. What QSaveFile does, except that the temporary file can be read
// back before it replaces anything (QSaveFile's is write-only), which is how a save checks what it wrote (DoodleFormat).
// - The temporary file is "<name>.<random>.saving" beside the target, created new (never an existing file), with the target's
//   permissions where the target exists, and a new file's otherwise.
// - A symbolic link is followed: the file it names is replaced, and the link stays.
// - The replacement is one rename: rename(2) on POSIX, then the folder synced (best effort) so the rename survives a power cut; MoveFileExW with
//   MOVEFILE_REPLACE_EXISTING and MOVEFILE_WRITE_THROUGH on Windows, as QSaveFile does there. Where the old file is open
//   elsewhere without leave to delete it (another program, on Windows), the rename is tried again for half a second, then fails
//   and the old file stays.
// - Until replace() succeeds, the old file is untouched; a failure, or destroying this, removes the temporary file. A process
//   killed while writing leaves the old file whole and the temporary file behind.
class ReplacingFile {
public:
    explicit ReplacingFile(const QString& target);
    ~ReplacingFile();
    ReplacingFile(const ReplacingFile&) = delete;
    ReplacingFile& operator=(const ReplacingFile&) = delete;

    // Creates the temporary file, open to read and write. False with `why` set if it can't be made (a read-only folder, …), or if
    // the target is read-only.
    bool open(QString* why);
    QFile& file() { return m_file; }
    // The file replace() puts this in place of: the target, or the file a symbolic link there names.
    const QString& target() const { return m_target; }
    const QString& temporaryPath() const { return m_temporary; }
    // Everything written on the disk itself (flushed, closed and synced), so a read-back by its path reads what the disk holds.
    // Nothing more is written after it.
    bool syncToDisk(QString* why);
    // Puts the temporary file in the target's place. False with `why` set, the target as it was, if it can't.
    bool replace(QString* why);
    // Once replaced: removes the temporary files that saves of the same file left beside it when they were killed, those named
    // exactly as open() names them and unchanged for kLeftoverMinutes, so a save of it at work in another window or instance is
    // never touched. Symbolic links are left, never followed.
    void removeLeftovers() const;

private:
    QString m_target;
    QString m_temporary;
    QFile m_file;
    bool m_replaced = false;
};

}
