#include "core/io/RunFolder.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QLockFile>

#include <atomic>

namespace doodlebold::run_folder {

namespace {

const QString kRunPattern = QStringLiteral("run-*");
const QString kLockName = QStringLiteral("run.lock");

// What a run's folder, and a root the program makes, allow: the owner alone. They hold the user's paintings (recovery copies, undo
// steps, animation frames), which other people on the machine must not read wherever the folder sits.
constexpr QFile::Permissions kOwnerOnly = QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner;

QString lockOf(const QString& run) {
    return run + QLatin1Char('/') + kLockName;
}

// Makes `root` where it is missing: owner-only when the program makes it. A folder that is already there (one chosen in Options,
// say) keeps the permissions it has, as the user may share it on purpose. The runs inside are owner-only on Linux and macOS; on
// Windows they take that folder's permissions (makeRun).
bool makeRoot(const QString& root) {
    if (QFileInfo(root).isDir())
        return true;
    if (!QDir().mkpath(root))
        return false;
#ifndef Q_OS_WIN
    QFile::setPermissions(root, kOwnerOnly);
#endif
    return true;
}

// Makes the run's folder, new: a folder already there under that name isn't taken, as someone else may have made it. On Linux and
// macOS it is made owner-only from the start. On Windows the folder inherits its parent's permissions, by default the user's own
// AppData\Local.
bool makeRun(const QString& root, const QString& name) {
#ifdef Q_OS_WIN
    return QDir(root).mkdir(name);
#else
    return QDir(root).mkdir(name, kOwnerOnly);
#endif
}

}

Opened open(const QString& root) {
    // The start time as well, as a process number comes round again, so a new run never takes up an old run's folder; and a
    // count, so two runs made in the same millisecond never share one.
    static std::atomic<int> made{0};
    const QString name = QStringLiteral("run-%1-%2-%3")
                             .arg(QCoreApplication::applicationPid())
                             .arg(QDateTime::currentMSecsSinceEpoch())
                             .arg(++made);
    const QString run = root + QLatin1Char('/') + name;
    if (!makeRoot(root) || !makeRun(root, name))
        return {};
    auto lock = std::make_unique<QLockFile>(lockOf(run));
    if (!lock->tryLock(0))
        return {};
    return {run, std::move(lock)};
}

QFileInfoList runs(const QString& root) {
    return QDir(root).entryInfoList({kRunPattern}, QDir::Dirs | QDir::NoDotAndDotDot);
}

// A run's lock is taken only by a process that is gone when nothing holds it. Never stale by age: a run lasts for hours.
bool inUse(const QString& run) {
    QLockFile lock(lockOf(run));
    lock.setStaleLockTime(0);
    if (lock.tryLock(0)) {
        lock.unlock();
        return false;
    }
    return lock.error() == QLockFile::LockFailedError;
}

}
