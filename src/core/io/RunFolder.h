#pragma once

#include <QFileInfoList>
#include <QString>

#include <memory>

class QLockFile;

// A folder of one run of Doodlebold under a root, root/run-<process>-<start>-<n>, that holds a lock while the run lives: another
// copy of the program running at the same time leaves it alone, and a run that ended without closing (a crash, a kill) shows by
// a lock whose process is gone. The recovery copies (RecoveryStore) and the undo files (UndoDisk) each keep their runs this way.
namespace doodlebold::run_folder {

struct Opened {
    QString path;  // empty if the folder couldn't be made or locked
    std::unique_ptr<QLockFile> lock;
};

// Makes a new run's folder under `root` and locks it.
Opened open(const QString& root);
// The runs' folders under `root`, live or not.
QFileInfoList runs(const QString& root);
// Whether a live run holds the folder's lock.
bool inUse(const QString& run);

}
