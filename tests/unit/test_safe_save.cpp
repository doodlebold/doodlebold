#include "IoTestSupport.h"

#include "core/io/DoodleFormat.h"
#include "core/io/FileIo.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QThread>

#include <array>
#include <cstdio>
#include <cstdlib>
#include <optional>

#ifdef Q_OS_LINUX
#include <csignal>
#include <sys/resource.h>
#include <unistd.h>
#endif

#include <gtest/gtest.h>

// Save and recovery copies write to a temporary file, read it back and compare it, and only then replace the old file
// (DoodleFormat.cpp's saveSafely, io::ReplacingFile). Whatever goes wrong, the old file stays byte for byte and nothing is left
// beside it: faults put into the written bytes and into what is read back, a read-only folder, a process killed mid-save, a disk
// that fills. And what a save should keep, it keeps: permissions, a symbolic link, the file the canvas was opened from.

using namespace doodlebold;
using namespace doodlebold::testing;

namespace {

QByteArray bytesOf(const QString& path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

// The files in the folder: the saved file alone, once a save is over, whether it worked or not.
QStringList filesIn(const QString& folder) {
    return QDir(folder).entryList(QDir::Files | QDir::Hidden | QDir::System);
}

// richContent with its background layer's pixels changed: another canvas to save over the first.
DocumentContent otherContent() {
    DocumentContent c = richContent();
    scribble(c.state.layers.root().children[0].pixels, QRect(0, 0, 200, 150), 99);
    return c;
}

// The faults set for a test, cleared when it ends however it ends.
struct Faults {
    explicit Faults(DoodleFormat::SaveFaults faults) { DoodleFormat::setSaveFaultsForTests(std::move(faults)); }
    ~Faults() { DoodleFormat::setSaveFaultsForTests({}); }
};

// A canvas big enough that saving it takes a while: 2048 × 2048 of noise, so a process can be killed in the middle of it.
DocumentContent bigContent(unsigned seed) {
    constexpr int kSide = 2048;
    DocumentContent c;
    LayerStack& s = c.state.layers;
    s = LayerStack(QSize(kSide, kSide));
    LayerNode layer = raster(s, QStringLiteral("Noise"), BlendMode::Normal, 100);
    layer.pixels = TiledImage(s.size());
    scribble(layer.pixels, QRect(0, 0, kSide, kSide), seed);
    c.state.current = s.insert(std::move(layer), kNoLayer, -1);
    return c;
}

struct Saved {
    QTemporaryDir dir;
    QString path = dir.filePath(QStringLiteral("canvas.doodle"));
    QByteArray before;
    Saved() {
        EXPECT_TRUE(DoodleFormat::saveKeepingFrames(richContent(), path));
        before = bytesOf(path);
    }
};

}  // namespace

// ---- Faults ----

TEST(SafeSave, DamagedBytesKeepTheOldFile) {
    Saved saved;
    const Faults faults({.written =
                             [](const QString& temporary) {
                                 QFile f(temporary);
                                 ASSERT_TRUE(f.open(QIODevice::ReadWrite));
                                 f.seek(f.size() / 2);
                                 const char byte = f.peek(1).at(0);
                                 f.write(QByteArray(1, char(byte ^ 0x40)));
                             },
                         .readBack = {}});
    const auto done = DoodleFormat::saveKeepingFrames(otherContent(), saved.path);
    ASSERT_FALSE(done);
    EXPECT_EQ(done.error().kind, FileError::Kind::CannotWrite);
    EXPECT_TRUE(done.error().describe().contains(QStringLiteral("didn't read back")));
    EXPECT_EQ(bytesOf(saved.path), saved.before);
    EXPECT_EQ(filesIn(saved.dir.path()), QStringList{QStringLiteral("canvas.doodle")});
}

TEST(SafeSave, CutShortBytesKeepTheOldFile) {
    Saved saved;
    const Faults faults(
        {.written = [](const QString& temporary) { QFile::resize(temporary, QFileInfo(temporary).size() / 3); }, .readBack = {}});
    ASSERT_FALSE(DoodleFormat::saveKeepingFrames(otherContent(), saved.path));
    EXPECT_EQ(bytesOf(saved.path), saved.before);
    EXPECT_EQ(filesIn(saved.dir.path()), QStringList{QStringLiteral("canvas.doodle")});
}

// A file whose checksums are all right but whose pixels aren't what was saved: the comparison, not the reader, catches it.
TEST(SafeSave, WrongReadBackKeepsTheOldFile) {
    Saved saved;
    const Faults faults({.written = {}, .readBack = [](DocumentContent& back) {
                             back.state.layers.root().children[0].pixels.writableTile(0, 0)->px[0] ^= 1;
                         }});
    const auto done = DoodleFormat::saveKeepingFrames(otherContent(), saved.path);
    ASSERT_FALSE(done);
    EXPECT_TRUE(done.error().describe().contains(QStringLiteral("the pixels of layer"))) << qPrintable(done.error().describe());
    EXPECT_EQ(bytesOf(saved.path), saved.before);
    EXPECT_EQ(filesIn(saved.dir.path()), QStringList{QStringLiteral("canvas.doodle")});
}

TEST(SafeSave, WrongSettingsKeepTheOldFile) {
    Saved saved;
    const Faults faults({.written = {}, .readBack = [](DocumentContent& back) { back.resolution += 1; }});
    ASSERT_FALSE(DoodleFormat::saveKeepingFrames(otherContent(), saved.path));
    EXPECT_EQ(bytesOf(saved.path), saved.before);
}

TEST(SafeSave, RecoveryCopyFaultKeepsOld) {
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("recovery.doodle"));
    ASSERT_TRUE(DoodleFormat::writeRecoveryCopy(richContent(), path));
    const QByteArray before = bytesOf(path);
    {
        const Faults faults({.written = {}, .readBack = [](DocumentContent& back) { back.state.selection.reset(); }});
        ASSERT_FALSE(DoodleFormat::writeRecoveryCopy(otherContent(), path));
    }
    EXPECT_EQ(bytesOf(path), before);
    EXPECT_EQ(filesIn(dir.path()), QStringList{QStringLiteral("recovery.doodle")});
    ASSERT_TRUE(DoodleFormat::writeRecoveryCopy(otherContent(), path));  // and with no fault, it is written
    const auto back = DoodleFormat::loadRecoveryCopy(path);
    ASSERT_TRUE(back);
    expectSameContent(otherContent(), back.value().content);
}

// ---- Files and folders ----

#ifdef Q_OS_UNIX
TEST(SafeSave, ReadOnlyFolderKeepsTheFile) {
    if (::geteuid() == 0)
        GTEST_SKIP() << "root writes in a read-only folder";
    Saved saved;
    const QFile::Permissions folder = QFile::permissions(saved.dir.path());
    ASSERT_TRUE(QFile::setPermissions(saved.dir.path(), QFile::ReadOwner | QFile::ExeOwner));
    const auto done = DoodleFormat::saveKeepingFrames(otherContent(), saved.path);
    QFile::setPermissions(saved.dir.path(), folder);
    ASSERT_FALSE(done);
    EXPECT_EQ(done.error().kind, FileError::Kind::CannotWrite);
    EXPECT_EQ(bytesOf(saved.path), saved.before);
    EXPECT_EQ(filesIn(saved.dir.path()), QStringList{QStringLiteral("canvas.doodle")});
}

TEST(SafeSave, PermissionsAreKept) {
    Saved saved;
    const QFile::Permissions chosen = QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup;
    ASSERT_TRUE(QFile::setPermissions(saved.path, chosen));
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(otherContent(), saved.path));
    EXPECT_EQ(QFile::permissions(saved.path) & ~(QFile::ReadUser | QFile::WriteUser | QFile::ExeUser), chosen);
}

// A new file gets a new file's permissions (the umask's), as one QFile makes, not a temporary file's owner-only ones.
TEST(SafeSave, NewFileHasUsualPermissions) {
    QTemporaryDir dir;
    QFile plain(dir.filePath(QStringLiteral("plain")));
    ASSERT_TRUE(plain.open(QIODevice::WriteOnly));
    plain.close();
    const QString path = dir.filePath(QStringLiteral("new.doodle"));
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(richContent(), path));
    EXPECT_EQ(QFile::permissions(path), QFile::permissions(plain.fileName()));
}

TEST(SafeSave, SymbolicLinkStaysALink) {
    Saved saved;
    const QString link = saved.dir.filePath(QStringLiteral("link.doodle"));
    ASSERT_TRUE(QFile::link(saved.path, link));
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(otherContent(), link));
    EXPECT_TRUE(QFileInfo(link).isSymLink());
    EXPECT_NE(bytesOf(saved.path), saved.before) << "the file the link names is the one saved";
    const auto back = io::loadFile(link);
    ASSERT_TRUE(back);
    expectSameContent(otherContent(), back.value().content);
}
#endif

// Saving over the file the canvas was opened from, and then under another name (Save As): each opens as what was saved.
TEST(SafeSave, OverTheOpenFileAndSaveAs) {
    Saved saved;
    auto opened = io::loadFile(saved.path);
    ASSERT_TRUE(opened);
    DocumentContent c = opened.value().content;
    scribble(c.state.layers.root().children[0].pixels, QRect(10, 10, 30, 30), 7);
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(c, saved.path));
    const QString other = saved.dir.filePath(QStringLiteral("other name.doodle"));
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(c, other));
    for (const QString& path : {saved.path, other}) {
        const auto back = io::loadFile(path);
        ASSERT_TRUE(back) << qPrintable(path);
        expectSameContent(c, back.value().content);
    }
    EXPECT_EQ(filesIn(saved.dir.path()).size(), 2);
}

// ---- A process killed, or out of room, mid-save (Linux: the test runs itself as a child process) ----

#ifdef Q_OS_LINUX
namespace {

constexpr char kChildVariable[] = "DOODLEBOLD_SAFE_SAVE_CHILD";
constexpr unsigned kBigSeedA = 1;
constexpr unsigned kBigSeedB = 2;
// A file-size limit far under what the big canvas takes (about 33 MB), standing for a disk that fills in the middle of a save.
constexpr rlim_t kFullDiskBytes = 1 << 20;
constexpr int kKills = 6;
constexpr int kMostKillDelayMs = 900;
constexpr int kChildMs = 60000;

// Runs this test binary's SafeSaveChild.Saves with `mode` and the file's path; its exit code.
int runChild(const QString& mode, const QString& path, std::optional<int> killAfterMs = std::nullopt) {
    QProcess child;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QString::fromLatin1(kChildVariable), mode + QLatin1Char('|') + path);
    child.setProcessEnvironment(env);
    child.start(QFile::symLinkTarget(QStringLiteral("/proc/self/exe")), {QStringLiteral("--gtest_filter=SafeSaveChild.Saves")});
    if (!child.waitForStarted())
        return -1;
    if (killAfterMs) {
        child.waitForReadyRead(kChildMs);  // its canvases made, it is saving (and saves till killed)
        QThread::msleep(static_cast<unsigned long>(*killAfterMs));
        child.kill();  // SIGKILL: no cleanup of any kind
    }
    child.waitForFinished(kChildMs);
    return child.exitStatus() == QProcess::NormalExit ? child.exitCode() : -1;
}

}  // namespace

// The child: what the parent tests below start. Run on its own (no variable set) it does nothing.
TEST(SafeSaveChild, Saves) {
    const QString job = qEnvironmentVariable(kChildVariable);
    if (job.isEmpty())
        return;
    const QString mode = job.section(QLatin1Char('|'), 0, 0);
    const QString path = job.section(QLatin1Char('|'), 1);
    if (mode == QLatin1String("loop")) {  // saves A and B in turn until killed, once it has said it is saving
        const std::array<DocumentContent, 2> canvases = {bigContent(kBigSeedA), bigContent(kBigSeedB)};
        std::fputs("saving\n", stdout);
        std::fflush(stdout);
        for (unsigned i = 0;; ++i)
            (void)DoodleFormat::saveKeepingFrames(canvases[i % 2], path);
    }
    if (mode == QLatin1String("die")) {  // ends the process once the temporary file is written, before anything replaces the file
        DoodleFormat::setSaveFaultsForTests({.written = [](const QString&) { std::_Exit(0); }, .readBack = {}});
        (void)DoodleFormat::saveKeepingFrames(bigContent(kBigSeedB), path);
        std::_Exit(1);
    }
    if (mode == QLatin1String("full")) {  // the disk fills: writing past the limit fails (EFBIG) instead of ending the process
        std::signal(SIGXFSZ, SIG_IGN);
        const rlimit limit{kFullDiskBytes, kFullDiskBytes};
        ::setrlimit(RLIMIT_FSIZE, &limit);
        std::_Exit(DoodleFormat::saveKeepingFrames(bigContent(kBigSeedB), path) ? 1 : 0);
    }
}

// Killed at random moments while saving over and over, the file is always one whole save or the other, never damaged.
TEST(SafeSave, KilledMidSaveLeavesAWholeFile) {
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("big.doodle"));
    const QString a = dir.filePath(QStringLiteral("a.doodle")), b = dir.filePath(QStringLiteral("b.doodle"));
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(bigContent(kBigSeedA), a));
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(bigContent(kBigSeedB), b));
    const QByteArray bytesA = bytesOf(a), bytesB = bytesOf(b);
    ASSERT_TRUE(QFile::copy(a, path));
    for (int k = 0; k < kKills; ++k) {
        runChild(QStringLiteral("loop"), path, int(QRandomGenerator::global()->bounded(kMostKillDelayMs)));
        const QByteArray now = bytesOf(path);
        EXPECT_TRUE(now == bytesA || now == bytesB) << "kill " << k << ": " << now.size() << " bytes";
    }
    // Each kill left the temporary file of the save it stopped: the kills did land in the middle of saves.
    EXPECT_GE(QDir(dir.path()).entryList({QStringLiteral("*.saving")}, QDir::Files).size(), 1);
}

TEST(SafeSave, DeathAfterWritingKeepsOld) {
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("big.doodle"));
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(bigContent(kBigSeedA), path));
    const QByteArray before = bytesOf(path);
    EXPECT_EQ(runChild(QStringLiteral("die"), path), 0);
    EXPECT_EQ(bytesOf(path), before);
    // The killed save's temporary file is left beside it (nothing could remove it), as QSaveFile's would be.
    EXPECT_EQ(filesIn(dir.path()).size(), 2);
}

TEST(SafeSave, FullDiskKeepsTheOldFile) {
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("big.doodle"));
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(richContent(), path));
    const QByteArray before = bytesOf(path);
    EXPECT_EQ(runChild(QStringLiteral("full"), path), 0) << "the save fails";
    EXPECT_EQ(bytesOf(path), before);
    EXPECT_EQ(filesIn(dir.path()), QStringList{QStringLiteral("big.doodle")});
}
#endif
