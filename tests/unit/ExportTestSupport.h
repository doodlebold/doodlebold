#pragma once

#include "core/ffmpeg/Ffmpeg.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>

#include <gtest/gtest.h>

namespace doodlebold::test {

// A file the user chose to overwrite, alone in a folder of its own, so that anything an export leaves beside it shows.
class OldFile {
public:
    explicit OldFile(const QString& name) : m_name(name) {
        QFile file(path());
        EXPECT_TRUE(file.open(QIODevice::WriteOnly) && file.write(kBytes) == kBytes.size()) << name.toStdString();
    }

    QString path() const { return m_folder.filePath(m_name); }
    QString folder() const { return m_folder.path(); }
    bool alone() const { return QDir(folder()).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot) == QStringList{m_name}; }
    // Byte for byte as it was.
    bool untouched() const {
        QFile file(path());
        return file.open(QIODevice::ReadOnly) && file.readAll() == kBytes;
    }

private:
    inline static const QByteArray kBytes = QByteArrayLiteral("the file the user had before");
    QTemporaryDir m_folder;
    QString m_name;
};

// Names an export must be able to replace: a plain one, one in other scripts with what FFmpeg or a shell could read as its own
// (%d, a colon, a quote), and a long one, 230 characters with its suffix, near the 255 a file's name can have.
inline QStringList namesToReplace(const QString& suffix) {
    constexpr int kLongName = 226;
#ifdef Q_OS_WIN
    const QString odd = QStringLiteral("動く絵 рисунок é %d 'a'");  // Windows takes no colon in a name
#else
    const QString odd = QStringLiteral("動く絵 рисунок é %d 'a' b:c");
#endif
    return {QStringLiteral("old") + suffix, odd + suffix, QString(kLongName, QLatin1Char('n')) + suffix};
}

#ifndef Q_OS_WIN
// A stand-in for FFmpeg that writes a part of its output and then does `stop`, a shell command. A GIF's palette, which only goes to
// the work folder, it passes over. `folder` is where it is kept.
class StoppingFfmpeg {
public:
    static constexpr const char* kFails = "exit 1";
    static constexpr const char* kIsKilled = "kill -9 $$";
    static constexpr const char* kNeverEnds = "exec sleep 60";  // seconds, far past the Cancel that ends it

    StoppingFfmpeg(const QString& folder, const char* stop) : m_wrote(QDir(folder).filePath(QStringLiteral("wrote"))) {
        m_tools.ffmpeg = QDir(folder).filePath(QStringLiteral("ffmpeg"));
        m_tools.encoders = {QStringLiteral("libx264")};
        QFile program(m_tools.ffmpeg);
        EXPECT_TRUE(program.open(QIODevice::WriteOnly));
        program.write("#!/bin/sh\ncase \"$*\" in *palettegen*) exit 0;; esac\nfor output; do :; done\n"
                      "printf 'half a file' > \"${output#file:}\"\n: > '" +
                      m_wrote.toUtf8() + "'\n" + stop + "\n");
        program.close();
        program.setPermissions(program.permissions() | QFileDevice::ExeOwner | QFileDevice::ExeUser);
    }

    const FfmpegTools& tools() const { return m_tools; }
    // Its part of the output is written: Cancel now finds it in the middle.
    bool wrote() const { return QFile::exists(m_wrote); }

private:
    QString m_wrote;
    FfmpegTools m_tools;
};

// The real FFmpeg on a disk that fills up: nothing it writes may pass `ulimit`'s one block (512 or 1024 bytes, by the shell), and it
// is told so by a failed write, as by a full disk, not by the signal. A GIF's palette is left alone.
inline FfmpegTools ffmpegOnAFullDisk(const FfmpegTools& real, const QString& folder) {
    FfmpegTools tools = real;
    tools.ffmpeg = QDir(folder).filePath(QStringLiteral("ffmpeg"));
    QFile program(tools.ffmpeg);
    EXPECT_TRUE(program.open(QIODevice::WriteOnly));
    program.write("#!/bin/sh\ncase \"$*\" in *palettegen*) ;; *) trap '' XFSZ; ulimit -f 1;; esac\nexec '" + real.ffmpeg.toUtf8() +
                  "' \"$@\"\n");
    program.close();
    program.setPermissions(program.permissions() | QFileDevice::ExeOwner | QFileDevice::ExeUser);
    return tools;
}
#endif

}
