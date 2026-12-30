#pragma once

#include "core/io/ReplacingFile.h"

#include <QString>

namespace doodlebold {

// The file an export has FFmpeg write where the user chose. FFmpeg never gets the user's own path: it empties a file there as it
// starts, so a Cancel or a failure would cost the user the file they had. It writes io::ReplacingFile's temporary file beside it, which
// takes the old one's place in one step once it is whole. Until then the old file stays as it was, and destroying this removes the
// temporary one: only once FFmpeg has ended, as Windows removes no file that is open.
class FfmpegOutput {
public:
    explicit FfmpegOutput(const QString& target) : m_file(target) {}

    // Makes the temporary file. False with `error` set if the target can't be replaced (read-only, or its folder is).
    bool open(QString* error);
    // What FFmpeg writes, with -y as it is there already. Its name doesn't end as the target's does, so FFmpeg must be told the format.
    const QString& path() const { return m_file.temporaryPath(); }
    // Once FFmpeg has ended well: puts the file in the target's place. False with `error` set, the target as it was, if it can't.
    bool finish(QString* error);

private:
    io::ReplacingFile m_file;
};

}
