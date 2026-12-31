#include "core/ffmpeg/FfmpegOutput.h"

#include "core/io/FileError.h"

namespace doodlebold {

namespace {

QString cannotWrite(const QString& why) {
    return FileError(FileError::Kind::CannotWrite, why).describe();
}

}

bool FfmpegOutput::open(QString* error) {
    QString why;
    if (!m_file.open(&why)) {
        *error = cannotWrite(why);
        return false;
    }
    m_file.file().close();  // FFmpeg alone has it open while it writes
    return true;
}

bool FfmpegOutput::finish(QString* error) {
    QString why;
    // On the disk before the old file goes, so a disk that fails late, or a power cut, still leaves one of the two whole.
    if (!m_file.syncToDisk(&why) || !m_file.replace(&why)) {
        *error = cannotWrite(why);
        return false;
    }
    m_file.removeLeftovers();
    return true;
}

}
