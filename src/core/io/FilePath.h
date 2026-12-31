#pragma once

#include <QString>

#include <functional>
#include <string>

// Whether two paths name one file. Windows gives a file several names: any letter case, and, for one longer than 8.3 characters, a
// short one as well ("WALKAN~1.DOO" for "Walk animation.doodle"), which programs still pass on.
namespace doodlebold::io {

// `path` with the short names in it spelled out, for a file not there yet its folder's alone; as it is on other systems. A save goes to
// this: one put in the place of "WALKAN~1.DOO" would take that for its name, and ".DOO" is no format's extension.
QString longPath(const QString& path);

// Where a file is, links followed and short names spelled out, so two paths of one file are the same but for letter case (samePath). For
// a file not there, its folder's with its name.
QString canonicalPath(const QString& path);

// Whether two canonical paths are one file's. Doesn't look at the disk, so a list with files on drives that are away stays quick.
bool samePath(const QString& canonicalA, const QString& canonicalB);

// A file's one name to list it by: the same for every path of it.
QString pathKey(const QString& path);

// longPath's rule, apart from the system's own call so every system's tests reach it. `spelledOut` gives an existing file's or folder's
// path with its long names, and nothing for one that isn't there.
QString longPathBy(const QString& path, const std::function<QString(const QString&)>& spelledOut);

#ifdef Q_OS_WIN
// An absolute path as Windows' own calls take it at any length. Without the prefix they refuse one past 260 characters, which QFile
// opens (it adds the same), and a save's temporary file's longer name passes that before the file's own does.
std::wstring systemPath(const QString& path);
#endif

}
