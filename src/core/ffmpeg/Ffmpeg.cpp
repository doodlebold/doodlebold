#include "core/ffmpeg/Ffmpeg.h"

#include "core/ffmpeg/ExternalProcess.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStandardPaths>

#include <array>
#include <string>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace doodlebold {

QString describe(FfmpegError error) {
    switch (error) {
    case FfmpegError::NotFound:
        return QCoreApplication::translate("Ffmpeg", "FFmpeg was not found on this computer or in Doodlebold's own folder.");
    case FfmpegError::NotRunnable: return QCoreApplication::translate("Ffmpeg", "The FFmpeg program that was found does not run.");
    case FfmpegError::NoProbe:
        return QCoreApplication::translate("Ffmpeg", "FFmpeg was found, but its companion program ffprobe is missing.");
    case FfmpegError::NotApproved:
        return QCoreApplication::translate("Ffmpeg", "FFmpeg was found on this computer's PATH, and Doodlebold may not run it yet.");
    }
    return {};
}

QString mediaUrl(const QString& localFile) {
    return QStringLiteral("file:") + QDir::toNativeSeparators(QFileInfo(localFile).absoluteFilePath());
}

QStringList inputArguments(const QString& url, const char* formats) {
    QStringList args = {QStringLiteral("-protocol_whitelist"), QLatin1String(ffmpeg_input::kProtocols)};
    if (formats)
        args << QStringLiteral("-format_whitelist") << QLatin1String(formats);
    return args << QStringLiteral("-i") << url;
}

QString FfmpegLocator::defaultToolsFolder() {
    return QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)).filePath(QStringLiteral("ffmpeg"));
}

QString FfmpegLocator::executableName(const QString& base) {
#ifdef Q_OS_WIN
    return base + QStringLiteral(".exe");
#else
    return base;
#endif
}

namespace {

// The program in `place`: `place` itself if it is a file, else `name` inside it (or inside its bin/ folder, as the FFmpeg
QString programIn(const QString& place, const QString& name) {
    const QFileInfo info(place);
    if (info.isFile())
        return info.absoluteFilePath();
    if (!info.isDir())
        return {};
    for (const QString& candidate : {QDir(place).filePath(name), QDir(place).filePath(QStringLiteral("bin/") + name)})
        if (QFileInfo(candidate).isFile())
            return QFileInfo(candidate).absoluteFilePath();
    return {};
}

#ifdef Q_OS_WIN
// The folders of the PATH Windows keeps for programs started from now on, the machine's first and then the user's, as it joins them.
QStringList keptPath() {
    struct Place {
        HKEY root;
        const wchar_t* key;
    };
    const std::array places = {Place{HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Environment"},
                               Place{HKEY_CURRENT_USER, L"Environment"}};
    QStringList folders;
    for (const Place& place : places) {
        DWORD bytes = 0;
        const auto read = [&](wchar_t* to) { return RegGetValueW(place.root, place.key, L"Path", RRF_RT_REG_SZ, nullptr, to, &bytes); };
        if (read(nullptr) != ERROR_SUCCESS)
            continue;
        LSTATUS result = ERROR_SUCCESS;
        std::wstring value;
        do {  // again if it grew, as it does when a name in it is filled in
            value.resize(bytes / sizeof(wchar_t));
            result = read(value.data());
        } while (result == ERROR_MORE_DATA);
        if (result == ERROR_SUCCESS)
            folders += QString::fromWCharArray(value.c_str()).split(QDir::listSeparator(), Qt::SkipEmptyParts);
    }
    return folders;
}
#endif

QString programOnPath(const QString& name) {
    const QString found = QStandardPaths::findExecutable(name);
#ifdef Q_OS_WIN
    // A program keeps the PATH it started with, so one installed since is only in the PATH Windows keeps.
    if (found.isEmpty())
        if (const QStringList folders = keptPath(); !folders.isEmpty())
            return QStandardPaths::findExecutable(name, folders);
#endif
    return found;
}

}

QString FfmpegLocator::parseVersion(const QByteArray& versionOutput) {
    static const QRegularExpression re(QStringLiteral("^ffmpeg version (\\S+)"), QRegularExpression::MultilineOption);
    const auto m = re.match(QString::fromUtf8(versionOutput));
    return m.hasMatch() ? m.captured(1) : QString();
}

QStringList FfmpegLocator::parseEncoders(const QByteArray& encodersOutput) {
    // Each encoder is a line " V....D libx264   libx264 H.264 …": six flag characters (the first V, A or S), then the name.
    // The legend above the list (" V..... = Video") has the same flags but "=" where the name would be.
    static const QRegularExpression re(QStringLiteral("^ [VAS][F.][S.][X.][B.][D.] ([^=\\s]\\S*)"), QRegularExpression::MultilineOption);
    QStringList names;
    auto it = re.globalMatch(QString::fromUtf8(encodersOutput));
    while (it.hasNext())
        names << it.next().captured(1);
    return names;
}

Result<FfmpegTools, FfmpegError> FfmpegLocator::check(const QString& ffmpegPath, bool probeOnPath) {
    using R = Result<FfmpegTools, FfmpegError>;
    const ProcessOutput version = runProcess(ffmpegPath, {QStringLiteral("-hide_banner"), QStringLiteral("-version")}, kTimeoutMs);
    FfmpegTools tools;
    tools.ffmpeg = ffmpegPath;
    tools.version = parseVersion(version.out);
    if (!version.succeeded() || tools.version.isEmpty())
        return R::failure(FfmpegError::NotRunnable);
    const ProcessOutput encoders = runProcess(ffmpegPath, {QStringLiteral("-hide_banner"), QStringLiteral("-encoders")}, kTimeoutMs);
    tools.encoders = parseEncoders(encoders.out);

    const QString probeName = executableName(QStringLiteral("ffprobe"));
    QString probe = QDir(QFileInfo(ffmpegPath).absolutePath()).filePath(probeName);
    // A probe that isn't there is not started: there is nothing to run, and under the thread sanitizer a QProcess whose program
    // is missing waits forever for its child's exit signal, which the sanitizer holds back.
    if (!QFileInfo(probe).isFile())
        probe = probeOnPath ? programOnPath(QStringLiteral("ffprobe")) : QString();
    if (probe.isEmpty() || !runProcess(probe, {QStringLiteral("-version")}, kTimeoutMs).succeeded())
        return R::failure(FfmpegError::NoProbe);
    tools.ffprobe = probe;
    return tools;
}

QString FfmpegLocator::onPath() {
    return programOnPath(QStringLiteral("ffmpeg"));
}

Result<FfmpegTools, FfmpegError> FfmpegLocator::locate(const QString& configured, const QString& toolsFolder, const QString& approvedOnPath) {
    const QString name = executableName(QStringLiteral("ffmpeg"));
    for (const QString& place : {configured, toolsFolder}) {
        if (place.isEmpty())
            continue;
        if (const QString program = programIn(place, name); !program.isEmpty())
            return check(program);
    }
    if (const QString found = onPath(); !found.isEmpty()) {
        if (approvedOnPath.isEmpty() || QFileInfo(found).canonicalFilePath() != QFileInfo(approvedOnPath).canonicalFilePath())
            return Result<FfmpegTools, FfmpegError>::failure(FfmpegError::NotApproved);
        return check(found, true);
    }
    return Result<FfmpegTools, FfmpegError>::failure(FfmpegError::NotFound);
}

}
