#include "core/io/ReplacingFile.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QRandomGenerator>
#include <QRegularExpression>

#ifdef Q_OS_WIN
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
// The random part of a temporary file's name: a 32-bit number in hexadecimal, 8 digits with leading zeros.
constexpr int kRandomDigits = 8;
constexpr int kHexadecimal = 16;
// How long a temporary file of a save of the same file must have lain unchanged before a later save removes it (removeLeftovers).
// Only killed saves (or a machine that stopped) leave one. A save at work in another window or instance writes its file and reads
// it back within seconds, the largest canvas too (about 1.5 s for 15000 px), longer only while it gives way to a stroke being
// painted: its file's time is its last write, so ten minutes is far past any save still running, and waiting longer to remove a
// leftover costs only the disk space until the next save.
constexpr qint64 kLeftoverMinutes = 10;
constexpr qint64 kSecondsPerMinute = 60;

#ifdef Q_OS_WIN
// Renames tried, and the wait between them (ms), where Windows refuses one because something else has the file open for a moment:
// half a second in all, about what an indexer or a scanner holds a new file for, and short beside a save. This program's own readers
// can take longer, and are kept out while a save replaces a file (FileSwap).
constexpr int kRenameAttempts = 10;
constexpr DWORD kRenameRetryMs = 50;

// An absolute path as Windows' own calls take it at any length. Without the prefix they refuse one past 260 characters, which QFile
// opens (it adds the same), and the temporary file's longer name passes that before the file's own does.
std::wstring systemPath(const QString& path) {
    const QString native = QDir::toNativeSeparators(path);
    if (native.startsWith(QStringLiteral(R"(\\?\)")))
        return native.toStdWString();
    if (native.startsWith(QStringLiteral(R"(\\)")))  // a network share, \\server\share
        return (QStringLiteral(R"(\\?\UNC)") + native.mid(1)).toStdWString();
    return (QStringLiteral(R"(\\?\)") + native).toStdWString();
}
#endif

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
    // Refused before anything is made, as QSaveFile refuses it: the temporary file would take its permissions and could then be
    // neither synced (opened again to write) nor, on Windows, removed (a read-only file isn't deleted there).
    if (target.exists() && !target.isWritable()) {
        *why = QStringLiteral("(the file is read-only)");
        return false;
    }
    for (int attempt = 0; attempt < kNameAttempts; ++attempt) {
        // Joined, not .arg() twice: a second .arg() would also fill a "%2" in the file's own name.
        const QString name =
            target.fileName() + QLatin1Char('.') +
            QStringLiteral("%1").arg(QRandomGenerator::global()->generate(), kRandomDigits, kHexadecimal, QLatin1Char('0')) +
            QStringLiteral(".saving");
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
    m_file.close();
    // Synced through a handle of its own: QFile's isn't one the system's sync call takes on every platform.
#ifdef Q_OS_WIN
    const std::wstring name = systemPath(m_temporary);
    const HANDLE handle = ::CreateFileW(name.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    const bool synced = handle != INVALID_HANDLE_VALUE && ::FlushFileBuffers(handle);
    if (handle != INVALID_HANDLE_VALUE)
        ::CloseHandle(handle);
#else
    const int fd = ::open(QFile::encodeName(m_temporary).constData(), O_RDWR);
    const bool synced = fd >= 0 && ::fsync(fd) == 0;
    if (fd >= 0)
        ::close(fd);
#endif
    if (!synced)
        *why = QStringLiteral("(the file could not be written to the disk)");
    return synced;
}

bool ReplacingFile::replace(QString* why) {
    m_file.close();  // Windows renames no file that is open
#ifdef Q_OS_WIN
    const std::wstring from = systemPath(m_temporary);
    const std::wstring to = systemPath(m_target);
    // A file just written is often opened for a moment by the indexer or a virus scanner, which refuses the rename while it
    // reads; tried again a few times before the save is called failed (the old file whole all along).
    bool moved = false;
    DWORD error = 0;
    for (int attempt = 0; attempt < kRenameAttempts && !moved; ++attempt) {
        moved = ::MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
        error = moved ? 0 : ::GetLastError();
        if (!moved && error != ERROR_SHARING_VIOLATION && error != ERROR_ACCESS_DENIED)
            break;
        if (!moved)
            ::Sleep(kRenameRetryMs);
    }
    if (!moved) {
        *why = QStringLiteral("(it could not replace the file: Windows error %1)").arg(error);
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

void ReplacingFile::removeLeftovers() const {
    const QFileInfo target(m_target);
    // The names open() makes, and no other: lower-case digits, as QString::arg writes them.
    const QRegularExpression made(
        QStringLiteral("^%1\\.[0-9a-f]{%2}\\.saving$").arg(QRegularExpression::escape(target.fileName()), QString::number(kRandomDigits)));
    const QDateTime unchangedSince = QDateTime::currentDateTimeUtc().addSecs(-kLeftoverMinutes * kSecondsPerMinute);
    const QFileInfoList files = target.dir().entryInfoList(QDir::Files | QDir::Hidden | QDir::System | QDir::NoSymLinks);
    for (const QFileInfo& file : files)
        if (made.match(file.fileName()).hasMatch() && !file.isSymLink() && file.lastModified().toUTC() < unchangedSince)
            QFile::remove(file.absoluteFilePath());
}
}
