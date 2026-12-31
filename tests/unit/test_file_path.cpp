#include "ShortName.h"

#include "core/io/FilePath.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QTemporaryDir>

#include <gtest/gtest.h>

// Paths of one file told from another's (FilePath.h), by which a file already open is found and a save finds the frames waiting in it.
using namespace doodlebold;

namespace {

void makeFile(const QString& path) {
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
}

// A path from the root, whole on every system: Windows gives one that only starts with "/" its drive when it asks for the folder.
QString fromRoot(const QString& path) {
    return QDir::root().filePath(path);
}

// Windows' long names, of what is there: a stand-in for its own call.
QString spelledOut(const QString& path) {
    static const QMap<QString, QString> there = {
        {QStringLiteral("/art/WALKAN~1.DOO"), QStringLiteral("/art/Walk animation.doodle")},
        {fromRoot(QStringLiteral("MYPICT~1")), fromRoot(QStringLiteral("My pictures"))},
        {QStringLiteral("/art/plain~.doodle"), QStringLiteral("/art/plain~.doodle")},
    };
    return there.value(path);
}

}

TEST(FilePath, ShortNamesAreSpelledOut) {
    EXPECT_EQ(io::longPathBy(QStringLiteral("/art/WALKAN~1.DOO"), spelledOut), QStringLiteral("/art/Walk animation.doodle"));
    EXPECT_EQ(io::longPathBy(QStringLiteral("/art/plain~.doodle"), spelledOut), QStringLiteral("/art/plain~.doodle"));
}

// A file about to be made has no names yet, but its folder may be given by its short one.
TEST(FilePath, NewFileTakesItsLongFolder) {
    EXPECT_EQ(io::longPathBy(fromRoot(QStringLiteral("MYPICT~1/new.doodle")), spelledOut),
              fromRoot(QStringLiteral("My pictures/new.doodle")));
    const QString gone = fromRoot(QStringLiteral("GONE~1/new.doodle"));
    EXPECT_EQ(io::longPathBy(gone, spelledOut), gone);
}

// Without a "~" there is no short name: the path is left as it is, the disk not asked.
TEST(FilePath, OrdinaryPathsAreLeft) {
    const auto asked = [](const QString& path) {
        ADD_FAILURE() << qPrintable(path);
        return QString();
    };
    for (const QString& path : {QStringLiteral("/art/../art/walk.doodle"), QStringLiteral("walk.doodle"), QString()})
        EXPECT_EQ(io::longPathBy(path, asked), path);
}

// One key for every path of a file, whether it is there or about to be made; another file's is another.
TEST(FilePath, AFileHasOneKey) {
    QTemporaryDir dir;
    ASSERT_TRUE(QDir(dir.path()).mkdir(QStringLiteral("art")));
    makeFile(dir.filePath(QStringLiteral("art/there.doodle")));
    makeFile(dir.filePath(QStringLiteral("art/other.doodle")));
    QStringList folders = {dir.filePath(QStringLiteral("art/")), dir.filePath(QStringLiteral("art/../art/./"))};
#ifdef Q_OS_UNIX
    ASSERT_TRUE(QFile::link(dir.filePath(QStringLiteral("art")), dir.filePath(QStringLiteral("linked"))));
    folders << dir.filePath(QStringLiteral("linked/"));
#endif
    for (const char* name : {"there.doodle", "to be made.doodle"}) {
        const QString key = io::pathKey(folders[0] + QLatin1String(name));
        for (const QString& folder : folders) {
            EXPECT_EQ(io::pathKey(folder + QLatin1String(name)), key) << qPrintable(folder) << name;
            EXPECT_TRUE(io::samePath(io::canonicalPath(folder + QLatin1String(name)), io::canonicalPath(folders[0] + QLatin1String(name))));
        }
        EXPECT_NE(io::pathKey(folders[0] + QStringLiteral("other.doodle")), key);
    }
#ifdef Q_OS_UNIX
    const QString link = dir.filePath(QStringLiteral("link.doodle"));
    ASSERT_TRUE(QFile::link(folders[0] + QStringLiteral("there.doodle"), link));
    EXPECT_EQ(io::pathKey(link), io::pathKey(folders[0] + QStringLiteral("there.doodle")));
#endif
}

// The key keeps to what the system calls the same name.
TEST(FilePath, LetterCaseIsTheSystems) {
#ifdef Q_OS_WIN
    constexpr bool kSame = true;
#else
    constexpr bool kSame = false;
#endif
    const QString lower = QDir::tempPath() + QStringLiteral("/walk.doodle"), upper = QDir::tempPath() + QStringLiteral("/WALK.doodle");
    EXPECT_EQ(io::samePath(lower, upper), kSame);
    EXPECT_EQ(io::pathKey(lower) == io::pathKey(upper), kSame);
}

#ifdef Q_OS_WIN
// What the system itself does with short names: a file's, a folder's, and a new file's in such a folder.
TEST(FilePath, ShortNameIsTheSameFile) {
    QTemporaryDir dir;
    const QString folder = dir.filePath(QStringLiteral("My long pictures"));
    ASSERT_TRUE(QDir().mkpath(folder));
    const QString path = folder + QStringLiteral("/Walk animation.doodle");
    makeFile(path);
    const QString shortFile = doodlebold::test::shortNameOf(path);
    const QString shortFolder = doodlebold::test::shortNameOf(folder);
    if (shortFile.isEmpty() || shortFolder.isEmpty())
        GTEST_SKIP() << "this drive gives files no short names";
    EXPECT_EQ(QFileInfo(io::longPath(shortFile)).fileName(), QStringLiteral("Walk animation.doodle"));
    EXPECT_FALSE(io::longPath(shortFile).contains(QLatin1Char('?')));
    EXPECT_TRUE(io::samePath(io::canonicalPath(shortFile), io::canonicalPath(path)));
    EXPECT_EQ(io::pathKey(shortFile), io::pathKey(path));
    EXPECT_EQ(io::pathKey(shortFolder + QStringLiteral("/new.doodle")), io::pathKey(folder + QStringLiteral("/new.doodle")));
}
#endif
