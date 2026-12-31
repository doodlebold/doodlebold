#pragma once

#include <QtGlobal>

#ifdef Q_OS_WIN
#include <QDir>
#include <QFileInfo>
#include <QString>

#include <qt_windows.h>

#include <string>

namespace doodlebold::test {

// The path of a file or folder there with its short names ("WALKAN~1.DOO"), as Windows makes them. Nothing where its drive gives files
// none, which Windows can be set to: the test then has nothing to test, and skips.
inline QString shortNameOf(const QString& path) {
    const std::wstring given = QDir::toNativeSeparators(path).toStdWString();
    const DWORD room = ::GetShortPathNameW(given.c_str(), nullptr, 0);  // with the terminating zero
    if (room == 0)
        return {};
    std::wstring found(room, L'\0');
    found.resize(::GetShortPathNameW(given.c_str(), found.data(), room));
    const QString made = QDir::fromNativeSeparators(QString::fromStdWString(found));
    return QFileInfo(made).fileName().contains(QLatin1Char('~')) ? made : QString();
}

}
#endif
