#include "core/io/ReplacingFile.h"

#include <QDir>
#include <QFileInfo>
#include <QRandomGenerator>

#ifdef Q_OS_WIN
#include <io.h>
#include <qt_windows.h>
#else
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace doodlebold::io {

namespace {

// Names tried for the temporary file before giving up: each is random, so a clash means another save of the same file is writing
// at that moment, or debris of killed ones is lying there.
constexpr int kNameAttempts = 16;

// The file a save to `path` replaces: a symbolic link's final target (the link stays a link), else the path itself.
QString replacedFile(const QString& path) {
    const QFileInfo info(path);
    if (!info.isSymLink())
        return info.absoluteFilePath();
    return info.exists() ? info.canonicalFilePath() : info.symLinkTarget();
}

#ifndef Q_OS_WIN
// The folder's entry for a renamed file synced, so the rename itself survives a power cut (POSIX may keep it in memory till then).
bool syncFolder(const QString& folder) {
    const int fd = ::open(QFile::encodeName(folder).constData(), O_RDONLY | O_DIRECTORY);
    if (fd < 0)
        return false;
    const bool synced = ::fsync(fd) == 0;
    ::close(fd);
    return synced;
}
#endif

} // namespace

ReplacingFile::ReplacingFile(const QString& target) : m_target(replacedFile(target)) {}

ReplacingFile::~ReplacingFile() {
    if (m_replaced || m_temporary.isEmpty())
        return;
    m_file.close();
    QFile::remove(m_temporary);
}

bool ReplacingFile::open(QString* why) {
    const QFileInfo target(m_target);
    for (int attempt = 0; attempt < kNameAttempts; ++attempt) {
        const QString name =
            QStringLiteral("%1.%2.saving").arg(target.fileName()).arg(QRandomGenerator::global()->generate(), 8, 16, QLatin1Char('0'));
        m_file.setFileName(target.dir().filePath(name));
        if (m_file.open(QIODevice::ReadWrite | QIODevice::NewOnly)) {
            m_temporary = m_file.fileName();
            if (target.exists())
                m_file.setPermissions(QFile::permissions(m_target));  // as the file it replaces; a new file's otherwise
            return true;
        }
        if (m_file.error() != QFileDevice::OpenError || QFile::exists(m_file.fileName()) == false)
            break;  // not a name already taken: trying others won't help
    }
    *why = m_file.errorString();
    return false;
}

bool ReplacingFile::syncToDisk(QString* why) {
    if (!m_file.flush()) {
        *why = m_file.errorString();
        return false;
    }
#ifdef Q_OS_WIN
    const bool synced = ::_commit(m_file.handle()) == 0;
#else
    const bool synced = ::fsync(m_file.handle()) == 0;
#endif
    if (!synced)
        *why = QStringLiteral("(the file could not be written to the disk)");
    return synced;
}

bool ReplacingFile::replace(QString* why) {
    m_file.close();  // Windows renames no file that is open
#ifdef Q_OS_WIN
    const std::wstring from = QDir::toNativeSeparators(m_temporary).toStdWString();
    const std::wstring to = QDir::toNativeSeparators(m_target).toStdWString();
    if (!::MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        *why = QStringLiteral("(it could not replace the file: Windows error %1)").arg(::GetLastError());
        return false;
    }
#else
    if (::rename(QFile::encodeName(m_temporary).constData(), QFile::encodeName(m_target).constData()) != 0) {
        *why = QString::fromLocal8Bit(std::strerror(errno));
        return false;
    }
    // Best effort, as QSaveFile doesn't even try: the file is in place either way, and a folder that can't be synced (some
    // network shares) is no reason to call the save failed.
    (void)syncFolder(QFileInfo(m_target).absolutePath());
#endif
    m_replaced = true;
    return true;
}

}
