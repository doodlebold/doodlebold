#include "core/io/RunFolder.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QLockFile>

#include <atomic>

namespace doodlebold::run_folder {

namespace {

const QString kRunPattern = QStringLiteral("run-*");
const QString kLockName = QStringLiteral("run.lock");

QString lockOf(const QString& run) {
    return run + QLatin1Char('/') + kLockName;
}

}

Opened open(const QString& root) {
    // The start time as well, as a process number comes round again, so a new run never takes up an old run's folder; and a
    // count, so two runs made in the same millisecond never share one.
    static std::atomic<int> made{0};
    const QString run = root + QStringLiteral("/run-%1-%2-%3")
                                   .arg(QCoreApplication::applicationPid())
                                   .arg(QDateTime::currentMSecsSinceEpoch())
                                   .arg(++made);
    if (!QDir().mkpath(run))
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
