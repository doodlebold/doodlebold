#include "core/io/FilePath.h"

#include <QDir>
#include <QFileInfo>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace doodlebold::io {

namespace {

#ifdef Q_OS_WIN
constexpr Qt::CaseSensitivity kNamesCase = Qt::CaseInsensitive;

const QString kSystemPrefix = QStringLiteral(R"(\\?\)");
const QString kSystemSharePrefix = QStringLiteral(R"(\\?\UNC\)");
const QString kSharePrefix = QStringLiteral(R"(\\)");  // a network share, \\server\share

QString withoutSystemPrefix(const QString& path) {
    if (path.startsWith(kSystemSharePrefix))
        return kSharePrefix + path.mid(kSystemSharePrefix.size());
    return path.startsWith(kSystemPrefix) ? path.mid(kSystemPrefix.size()) : path;
}

QString systemsLongPath(const QString& path) {
    const std::wstring given = systemPath(QDir::cleanPath(QFileInfo(path).absoluteFilePath()));
    const DWORD room = ::GetLongPathNameW(given.c_str(), nullptr, 0);  // with the terminating zero
    if (room == 0)
        return {};
    std::wstring spelledOut(room, L'\0');
    const DWORD length = ::GetLongPathNameW(given.c_str(), spelledOut.data(), room);
    if (length == 0 || length >= room)
        return {};
    spelledOut.resize(length);
    return QDir::fromNativeSeparators(withoutSystemPrefix(QString::fromStdWString(spelledOut)));
}
#else
constexpr Qt::CaseSensitivity kNamesCase = Qt::CaseSensitive;
#endif

}

#ifdef Q_OS_WIN
std::wstring systemPath(const QString& path) {
    const QString native = QDir::toNativeSeparators(path);
    if (native.startsWith(kSystemPrefix))
        return native.toStdWString();
    if (native.startsWith(kSharePrefix))
        return (kSystemSharePrefix + native.mid(kSharePrefix.size())).toStdWString();
    return (kSystemPrefix + native).toStdWString();
}
#endif

QString longPathBy(const QString& path, const std::function<QString(const QString&)>& spelledOut) {
    if (!path.contains(QLatin1Char('~')))  // every short name has one: other paths stay exactly as given
        return path;
    if (const QString whole = spelledOut(path); !whole.isEmpty())
        return whole;
    const QFileInfo file(path);
    const QString folder = spelledOut(file.absolutePath());
    return folder.isEmpty() ? path : QDir(folder).filePath(file.fileName());
}

QString longPath(const QString& path) {
#ifdef Q_OS_WIN
    return longPathBy(path, systemsLongPath);
#else
    return path;
#endif
}

QString canonicalPath(const QString& path) {
    const QFileInfo file(longPath(path));
    if (const QString there = file.canonicalFilePath(); !there.isEmpty())
        return there;
    const QString folder = QFileInfo(file.absolutePath()).canonicalFilePath();
    return folder.isEmpty() ? file.absoluteFilePath() : QDir(folder).filePath(file.fileName());
}

bool samePath(const QString& canonicalA, const QString& canonicalB) {
    return canonicalA.compare(canonicalB, kNamesCase) == 0;
}

QString pathKey(const QString& path) {
    const QString canonical = canonicalPath(path);
    return kNamesCase == Qt::CaseSensitive ? canonical : canonical.toCaseFolded();
}

}
