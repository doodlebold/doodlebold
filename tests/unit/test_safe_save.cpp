#include "IoTestSupport.h"
#include "ShortName.h"

#include "core/animation/FrameLayers.h"
#include "core/animation/FrameStore.h"
#include "core/document/Document.h"
#include "core/io/ByteIO.h"
#include "core/io/DoodleFormat.h"
#include "core/io/FileIo.h"
#include "core/util/StrokesPainting.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QtEndian>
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
#include <functional>
#include <optional>
#include <thread>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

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

// One fault each, the others none.
DoodleFormat::SaveFaults onWritten(std::function<void(const QString&)> fault) {
    DoodleFormat::SaveFaults faults;
    faults.written = std::move(fault);
    return faults;
}
DoodleFormat::SaveFaults onReadBack(std::function<void(DocumentContent&)> fault) {
    DoodleFormat::SaveFaults faults;
    faults.readBack = std::move(fault);
    return faults;
}
DoodleFormat::SaveFaults onLayer(std::function<void(LayerNode&)> fault) {
    DoodleFormat::SaveFaults faults;
    faults.readLayer = std::move(fault);
    return faults;
}
DoodleFormat::SaveFaults onSelection(std::function<void(SelectionMask&)> fault) {
    DoodleFormat::SaveFaults faults;
    faults.readSelection = std::move(fault);
    return faults;
}

DoodleFormat::SaveFaults onReplacing(std::function<bool(const QString&)> fault) {
    DoodleFormat::SaveFaults faults;
    faults.replacing = std::move(fault);
    return faults;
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

// The tiles of a .doodle file's layer chunks that point at another (Codec::SameAs, a blob's first byte 3).
int sameAsTiles(const QByteArray& file) {
    constexpr qsizetype kHeaderBytes = 12, kChunkHeadBytes = 12, kCrcBytes = 4, kLayerHeadBytes = 8, kEntryBytes = 12;
    constexpr char kSameAs = 3;
    int count = 0;
    for (qsizetype at = kHeaderBytes; at + kChunkHeadBytes <= file.size();) {
        const auto length = qsizetype(qFromLittleEndian<quint64>(file.constData() + at + 4));
        if (file.mid(at, 4) == QByteArrayLiteral("LAYR")) {
            const qsizetype payload = at + kChunkHeadBytes;
            const quint32 tiles = qFromLittleEndian<quint32>(file.constData() + payload + 4);
            qsizetype entry = payload + kLayerHeadBytes;
            for (quint32 i = 0; i < tiles; ++i) {
                const auto blob = qsizetype(qFromLittleEndian<quint32>(file.constData() + entry + 8));
                count += file.at(entry + kEntryBytes) == kSameAs ? 1 : 0;
                entry += kEntryBytes + blob;
            }
        }
        at += kChunkHeadBytes + length + kCrcBytes;
    }
    return count;
}

// A canvas with what richContent lacks for the faults below: a layer mask, and a frame away from the playhead.
DocumentContent maskedAnimation() {
    Document doc(QSize(120, 80), Qt::white);
    EXPECT_TRUE(doc.fillLayer(doc.currentLayerId(), Qt::black));
    EXPECT_TRUE(doc.addLayerMask(doc.currentLayerId()));
    EXPECT_TRUE(doc.newFrame());
    EXPECT_TRUE(doc.fillLayer(doc.currentLayerId(), Qt::red));
    EXPECT_TRUE(doc.goToFrame(0));
    return doc.content();
}

// Saving `content` over a saved canvas with `faults` set is refused, saying `what` differs; the old file stays byte for byte, with
// nothing left beside it.
void expectRefused(const DocumentContent& content, DoodleFormat::SaveFaults faults, const QString& what) {
    Saved saved;
    const Faults set(std::move(faults));
    const auto done = DoodleFormat::saveKeepingFrames(content, saved.path);
    ASSERT_FALSE(done);
    EXPECT_TRUE(done.error().describe().contains(what)) << qPrintable(done.error().describe());
    EXPECT_EQ(bytesOf(saved.path), saved.before);
    EXPECT_EQ(filesIn(saved.dir.path()), QStringList{QStringLiteral("canvas.doodle")});
}

}  // namespace

// ---- Faults ----

TEST(SafeSave, DamagedBytesKeepTheOldFile) {
    Saved saved;
    const Faults faults(onWritten([](const QString& temporary) {
        QFile f(temporary);
        ASSERT_TRUE(f.open(QIODevice::ReadWrite));
        f.seek(f.size() / 2);
        const char byte = f.peek(1).at(0);
        f.write(QByteArray(1, char(byte ^ 0x40)));
    }));
    const auto done = DoodleFormat::saveKeepingFrames(otherContent(), saved.path);
    ASSERT_FALSE(done);
    EXPECT_EQ(done.error().kind, FileError::Kind::CannotWrite);
    EXPECT_TRUE(done.error().describe().contains(QStringLiteral("didn't read back")));
    EXPECT_EQ(bytesOf(saved.path), saved.before);
    EXPECT_EQ(filesIn(saved.dir.path()), QStringList{QStringLiteral("canvas.doodle")});
}

TEST(SafeSave, CutShortBytesKeepTheOldFile) {
    Saved saved;
    const Faults faults(onWritten([](const QString& temporary) { QFile::resize(temporary, QFileInfo(temporary).size() / 3); }));
    ASSERT_FALSE(DoodleFormat::saveKeepingFrames(otherContent(), saved.path));
    EXPECT_EQ(bytesOf(saved.path), saved.before);
    EXPECT_EQ(filesIn(saved.dir.path()), QStringList{QStringLiteral("canvas.doodle")});
}

// A file whose checksums are all right but whose pixels aren't what was saved: the comparison, not the reader, catches it. Each
// kind of difference below is put into what is read back, where the comparison meets it: a layer and its mask, and the selection,
// as they are read; the layer list, settings and frames once the file is read.
TEST(SafeSave, WrongReadBackKeepsTheOldFile) {
    expectRefused(otherContent(), onLayer([](LayerNode& read) {
                      if (read.props.name == QLatin1String("Background"))
                          read.pixels.writableTile(0, 0)->px[0] ^= 1;
                  }),
                  QStringLiteral("the pixels of layer \"Background\""));
}

// The same made on the disk, so the reader itself must hand the comparison what it read: two tiles of the canvas's first layer
// trade places in the written file and its checksum is made right again, so the file reads without error but isn't the canvas.
TEST(SafeSave, SwappedTilesKeepTheOldFile) {
    expectRefused(otherContent(), onWritten([](const QString& temporary) {
                      constexpr qsizetype kHeaderBytes = 12;      // magic and version
                      constexpr qsizetype kChunkHeadBytes = 12;   // type, 64-bit length
                      constexpr qsizetype kCrcBytes = 4;
                      constexpr qsizetype kLayerHeadBytes = 8;    // the layer's id, its tile count
                      constexpr qsizetype kPlaceBytes = 8;        // a tile's column and row
                      constexpr qsizetype kLengthBytes = 4;       // its blob's length
                      QFile f(temporary);
                      ASSERT_TRUE(f.open(QIODevice::ReadWrite));
                      QByteArray bytes = f.readAll();
                      qsizetype at = kHeaderBytes;
                      while (bytes.mid(at, 4) != QByteArrayLiteral("LAYR"))
                          at += kChunkHeadBytes + qsizetype(qFromLittleEndian<quint64>(bytes.constData() + at + 4)) + kCrcBytes;
                      const qsizetype payload = at + kChunkHeadBytes;
                      const auto length = qsizetype(qFromLittleEndian<quint64>(bytes.constData() + at + 4));
                      ASSERT_GE(qFromLittleEndian<quint32>(bytes.constData() + payload + 4), 2u);
                      const qsizetype first = payload + kLayerHeadBytes;
                      const qsizetype second = first + kPlaceBytes + kLengthBytes +
                                               qsizetype(qFromLittleEndian<quint32>(bytes.constData() + first + kPlaceBytes));
                      const QByteArray place = bytes.mid(first, kPlaceBytes);
                      bytes.replace(first, kPlaceBytes, bytes.mid(second, kPlaceBytes));
                      bytes.replace(second, kPlaceBytes, place);
                      std::uint32_t crc = io::crc32(0, reinterpret_cast<const std::uint8_t*>(bytes.constData() + at), 4);
                      crc = io::crc32(crc, reinterpret_cast<const std::uint8_t*>(bytes.constData() + payload), std::size_t(length));
                      qToLittleEndian(crc, bytes.data() + payload + length);
                      ASSERT_TRUE(f.seek(0));
                      ASSERT_EQ(f.write(bytes), bytes.size());
                  }),
                  QStringLiteral("the pixels of layer \"Background\""));
}

// An animation's tiles point at equal ones written before (SameAs), here a duplicated layer's at its original's, in the stack:
// read back, the original has been compared and let go by then, so the pointing tiles are read from the file again. With frames
// read whole (no frame store) and on demand (a store).
TEST(SafeSave, PointingTilesReadBack) {
    constexpr unsigned kNoiseSeed = 5;  // any noise: a fill packs too small to be pointed at, and is written whole
    Document doc(QSize(120, 80), Qt::white);
    ASSERT_TRUE(doc.addLayer());
    const LayerId painted = doc.currentLayerId();
    scribble(*doc.paintTarget(painted).value(), QRect(QPoint(0, 0), doc.size()), kNoiseSeed);
    doc.notifyPixelsChanged(painted, QRect(QPoint(0, 0), doc.size()));
    ASSERT_TRUE(doc.duplicateLayer(painted));
    ASSERT_TRUE(doc.newFrame());
    ASSERT_TRUE(doc.goToFrame(0));
    const DocumentContent content = doc.content();
    expectSavesSafely(content);
    QTemporaryDir root;
    const auto store = std::make_shared<FrameStore>(root.path());
    ASSERT_TRUE(store->isOpen());
    FrameStore::setShared(store);
    expectSavesSafely(content);
    const QString path = root.filePath(QStringLiteral("pointing.doodle"));
    const bool saved = DoodleFormat::saveKeepingFrames(content, path).ok();
    FrameStore::setShared(nullptr);
    ASSERT_TRUE(saved);
    EXPECT_GT(sameAsTiles(bytesOf(path)), 0);
}

TEST(SafeSave, WrongMaskKeepsTheOldFile) {
    expectRefused(maskedAnimation(), onLayer([](LayerNode& read) {
                      if (read.mask) {
                          const std::uint16_t half = SelectionMask::kOne / 2;
                          read.mask->writeRow(0, 0, 1, &half);
                      }
                  }),
                  QStringLiteral("the mask of layer"));
}

TEST(SafeSave, WrongSelectionKeepsTheOldFile) {
    expectRefused(otherContent(), onSelection([](SelectionMask& read) {
                      const std::uint16_t one = 1;
                      read.writeRow(0, 0, 1, &one);
                  }),
                  QStringLiteral("the selection"));
}

TEST(SafeSave, MissingLayerKeepsTheOldFile) {
    expectRefused(otherContent(), onReadBack([](DocumentContent& back) { back.state.layers.root().children.pop_back(); }),
                  QStringLiteral("didn't read back"));
}

// A layer the file gives whose id wasn't written: compared by id as it is read, it matches none.
TEST(SafeSave, ExtraLayerKeepsTheOldFile) {
    constexpr std::uint32_t kUnwrittenId = 999999;
    expectRefused(otherContent(), onLayer([](LayerNode& read) {
                      if (read.props.name == QLatin1String("Hidden"))
                          read.props.id = LayerId(kUnwrittenId);
                  }),
                  QStringLiteral("the layers of the canvas"));
}

TEST(SafeSave, LayerSettingsKeepTheOldFile) {
    expectRefused(otherContent(), onReadBack([](DocumentContent& back) { back.state.layers.root().children[0].props.opacity = 1; }),
                  QStringLiteral("didn't read back"));
}

TEST(SafeSave, WrongFrameKeepsTheOldFile) {
    expectRefused(maskedAnimation(), onReadBack([](DocumentContent& back) {
                      for (AnimationTrack& t : back.state.animation.tracks)
                          for (AnimationFrame& f : t.frames)
                              if (f.layers) {
                                  FrameNodes nodes = *f.layers->read();
                                  nodes.front().pixels.writableTile(0, 0)->px[0] ^= 1;
                                  f.layers = FrameLayers::make(std::move(nodes));
                                  return;
                              }
                  }),
                  QStringLiteral("frame 2 of track"));
}

TEST(SafeSave, WrongSettingsKeepTheOldFile) {
    Saved saved;
    const Faults faults(onReadBack([](DocumentContent& back) { back.resolution += 1; }));
    ASSERT_FALSE(DoodleFormat::saveKeepingFrames(otherContent(), saved.path));
    EXPECT_EQ(bytesOf(saved.path), saved.before);
}

TEST(SafeSave, RecoveryCopyFaultKeepsOld) {
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("recovery.doodle"));
    ASSERT_TRUE(DoodleFormat::writeRecoveryCopy(richContent(), path));
    const QByteArray before = bytesOf(path);
    {
        const Faults faults(onReadBack([](DocumentContent& back) { back.state.selection.reset(); }));
        ASSERT_FALSE(DoodleFormat::writeRecoveryCopy(otherContent(), path));
    }
    EXPECT_EQ(bytesOf(path), before);
    EXPECT_EQ(filesIn(dir.path()), QStringList{QStringLiteral("recovery.doodle")});
    ASSERT_TRUE(DoodleFormat::writeRecoveryCopy(otherContent(), path));  // and with no fault, it is written
    const auto back = DoodleFormat::loadRecoveryCopy(path);
    ASSERT_TRUE(back);
    expectSameContent(otherContent(), back.value().content);
}

// A recovery copy made while a stroke paints, on a thread of its own as the program makes them: its writing and its read-back give
// way to the stroke (parallelForGivingWay: on the copy's thread alone until the stroke ends), and it is written whole.
TEST(SafeSave, CopyDuringStrokeIsWhole) {
    constexpr unsigned kNoiseSeed = 3;  // any noise, big enough to be decoded on several threads
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("recovery.doodle"));
    const DocumentContent content = bigContent(kNoiseSeed);
    bool written = false;
    strokes_painting::began();
    std::thread copy([&] { written = DoodleFormat::writeRecoveryCopy(content, path).ok(); });
    copy.join();
    strokes_painting::ended();
    ASSERT_TRUE(written);
    const auto back = DoodleFormat::loadRecoveryCopy(path);
    ASSERT_TRUE(back);
    expectSameContent(content, back.value().content);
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

// A path past 260 characters, which Windows takes only in a form of its own: opened there, so it must save there too.
TEST(SafeSave, LongPathIsSaved) {
    constexpr int kFolderNameLength = 100;  // three of them pass the 260
    QTemporaryDir dir;
    QString folder = dir.path();
    for (const QChar letter : {QLatin1Char('a'), QLatin1Char('b'), QLatin1Char('c')})
        folder += QLatin1Char('/') + QString(kFolderNameLength, letter);
    ASSERT_TRUE(QDir().mkpath(folder));
    const QString path = folder + QStringLiteral("/canvas.doodle");
    for (const DocumentContent& content : {richContent(), otherContent()}) {  // a new file, then over it
        const auto done = DoodleFormat::saveKeepingFrames(content, path);
        ASSERT_TRUE(done) << qPrintable(done.error().describe());
        const auto back = io::loadFile(path);
        ASSERT_TRUE(back);
        expectSameContent(content, back.value().content);
    }
    EXPECT_EQ(filesIn(folder), QStringList{QStringLiteral("canvas.doodle")});
}

// ---- Leftovers of killed saves, removed by the next save of the same file ----

namespace {

// Far past the age a leftover must have before a save removes it (ReplacingFile.cpp's kLeftoverMinutes): an hour, in seconds.
constexpr qint64 kLongAgoSeconds = 3600;

// A file of a few bytes at `path`, last changed `secondsAgo` seconds ago.
void leaveFile(const QString& path, qint64 secondsAgo) {
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write("left");
    ASSERT_TRUE(f.flush());  // written now, not at closing, which would make it new again
    ASSERT_TRUE(f.setFileTime(QDateTime::currentDateTimeUtc().addSecs(-secondsAgo), QFileDevice::FileModificationTime));
}

}  // namespace

// Saves and recovery copies remove what earlier ones of the same file left when killed, a name with "%2" in it too.
TEST(SafeSave, OldLeftoverIsRemoved) {
    QTemporaryDir dir;
    for (const QString& name : {QStringLiteral("canvas.doodle"), QStringLiteral("50%2 done.doodle")}) {
        leaveFile(dir.filePath(name + QStringLiteral(".0123abcd.saving")), kLongAgoSeconds);
        ASSERT_TRUE(DoodleFormat::saveKeepingFrames(richContent(), dir.filePath(name)));
        EXPECT_FALSE(QFile::exists(dir.filePath(name + QStringLiteral(".0123abcd.saving")))) << qPrintable(name);
    }
    leaveFile(dir.filePath(QStringLiteral("recovery.doodle.89abcdef.saving")), kLongAgoSeconds);
    ASSERT_TRUE(DoodleFormat::writeRecoveryCopy(richContent(), dir.filePath(QStringLiteral("recovery.doodle"))));
    EXPECT_EQ(filesIn(dir.path()),
              (QStringList{QStringLiteral("50%2 done.doodle"), QStringLiteral("canvas.doodle"), QStringLiteral("recovery.doodle")}));
}

// Only old files named exactly as a save of the same file names its temporary file are removed: one still fresh (a save at work in
// another window), and every other name, stay.
TEST(SafeSave, OtherLeftoversAreKept) {
    QTemporaryDir dir;
    // Other digits than the near misses': where names ignore letter case (Windows), the one in capitals would be this file.
    leaveFile(dir.filePath(QStringLiteral("canvas.doodle.89abcdef.saving")), 0);
    const QStringList nearMisses = {
        QStringLiteral("other.doodle.0123abcd.saving"),   QStringLiteral("xcanvas.doodle.0123abcd.saving"),
        QStringLiteral("canvas.doodle.0123abc.saving"),   QStringLiteral("canvas.doodle.0123abcde.saving"),
        QStringLiteral("canvas.doodle.0123ABCD.saving"),  QStringLiteral("canvas.doodle.0123abcg.saving"),
        QStringLiteral("canvas.doodle.0123abcd.saving~"), QStringLiteral("canvas.doodle.0123abcd.savings"),
        QStringLiteral("canvasXdoodle.0123abcd.saving"),  QStringLiteral("canvas.doodle.0123abcdXsaving"),
    };
    for (const QString& name : nearMisses)
        leaveFile(dir.filePath(name), kLongAgoSeconds);
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(richContent(), dir.filePath(QStringLiteral("canvas.doodle"))));
    QStringList expected = nearMisses;
    expected << QStringLiteral("canvas.doodle") << QStringLiteral("canvas.doodle.89abcdef.saving");
    expected.sort();
    QStringList left = filesIn(dir.path());
    left.sort();
    EXPECT_EQ(left, expected);
}

#ifdef Q_OS_UNIX
// A symbolic link with a leftover's name is left, and so is the old file it points to.
TEST(SafeSave, LeftoverLinkIsKept) {
    QTemporaryDir dir;
    ASSERT_TRUE(QDir(dir.path()).mkdir(QStringLiteral("elsewhere")));
    const QString pointedAt = dir.filePath(QStringLiteral("elsewhere/kept.doodle"));
    leaveFile(pointedAt, kLongAgoSeconds);
    const QString link = dir.filePath(QStringLiteral("canvas.doodle.0123abcd.saving"));
    ASSERT_TRUE(QFile::link(pointedAt, link));
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(richContent(), dir.filePath(QStringLiteral("canvas.doodle"))));
    EXPECT_TRUE(QFileInfo(link).isSymLink());
    EXPECT_TRUE(QFile::exists(pointedAt));
}
#endif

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
        // Its canvases made, it is saving (and saves till killed): its own line, not the test runner's first lines, which come
        // before (a slow build, under a sanitizer, would otherwise be killed before its first save began).
        QByteArray said;
        while (!said.contains("saving\n") && child.waitForReadyRead(kChildMs))
            said += child.readAllStandardOutput();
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
        DoodleFormat::setSaveFaultsForTests(onWritten([](const QString&) { std::_Exit(0); }));
        (void)DoodleFormat::saveKeepingFrames(bigContent(kBigSeedB), path);
        std::_Exit(1);
    }
    if (mode == QLatin1String("die replacing")) {  // the same with the file about to be replaced, and its readers kept out
        DoodleFormat::setSaveFaultsForTests(onReplacing([](const QString&) -> bool { std::_Exit(0); }));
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
    for (const char* mode : {"die", "die replacing"}) {
        SCOPED_TRACE(mode);
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("big.doodle"));
        ASSERT_TRUE(DoodleFormat::saveKeepingFrames(bigContent(kBigSeedA), path));
        const QByteArray before = bytesOf(path);
        EXPECT_EQ(runChild(QString::fromLatin1(mode), path), 0);
        EXPECT_EQ(bytesOf(path), before);
        // The killed save's temporary file is left beside it (nothing could remove it), as QSaveFile's would be.
        EXPECT_EQ(filesIn(dir.path()).size(), 2);
        const auto back = io::loadFile(path);
        ASSERT_TRUE(back);
        expectSameContent(bigContent(kBigSeedA), back.value().content);
    }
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

// ---- A file that can't be replaced ----

// The system refuses to replace the file, as Windows does while another program holds it: the old file stays byte for byte and opens as
// before, nothing is left beside it, and the next save, of the same canvas, works.
TEST(SafeSave, FailedReplaceKeepsTheOldFile) {
    Saved saved;
    {
        QString asked;
        const Faults faults(onReplacing([&asked](const QString& target) {
            asked = QFileInfo(target).fileName();
            return false;
        }));
        const auto done = DoodleFormat::saveKeepingFrames(otherContent(), saved.path);
        ASSERT_FALSE(done);
        EXPECT_EQ(done.error().kind, FileError::Kind::CannotWrite);
        EXPECT_EQ(asked, QFileInfo(saved.path).fileName());
    }
    EXPECT_EQ(bytesOf(saved.path), saved.before);
    EXPECT_EQ(filesIn(saved.dir.path()), QStringList{QStringLiteral("canvas.doodle")});
    const auto kept = io::loadFile(saved.path);
    ASSERT_TRUE(kept);
    expectSameContent(richContent(), kept.value().content);
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(otherContent(), saved.path));
    const auto back = io::loadFile(saved.path);
    ASSERT_TRUE(back);
    expectSameContent(otherContent(), back.value().content);
}

// A read-only file (on Windows, its read-only attribute set) isn't saved over: the save fails saying so, the old file stays byte for
// byte, and nothing is made beside it.
TEST(SafeSave, ReadOnlyFileKeepsTheOldFile) {
#ifdef Q_OS_UNIX
    if (::geteuid() == 0)
        GTEST_SKIP() << "root writes a read-only file";
#endif
    Saved saved;
    const QFile::Permissions was = QFile::permissions(saved.path);
    ASSERT_TRUE(QFile::setPermissions(saved.path, QFile::ReadOwner | QFile::ReadUser | QFile::ReadGroup | QFile::ReadOther));
    const auto done = DoodleFormat::saveKeepingFrames(otherContent(), saved.path);
    const QStringList left = filesIn(saved.dir.path());
    for (const QString& name : left)  // writable again, so the folder can be removed
        QFile::setPermissions(saved.dir.filePath(name), was);
    ASSERT_FALSE(done);
    EXPECT_EQ(done.error().kind, FileError::Kind::CannotWrite);
    EXPECT_TRUE(done.error().describe().contains(QStringLiteral("read-only"))) << qPrintable(done.error().describe());
    EXPECT_EQ(bytesOf(saved.path), saved.before);
    EXPECT_EQ(left, QStringList{QStringLiteral("canvas.doodle")});
}

#ifdef Q_OS_WIN
namespace {

// The saved file held open by another program, as PowerShell's [IO.File]::Open(path, 'Open', 'Read', share) holds it.
class HeldOpen {
public:
    HeldOpen(const QString& path, DWORD share)
        : m_handle(::CreateFileW(QDir::toNativeSeparators(path).toStdWString().c_str(), GENERIC_READ, share, nullptr, OPEN_EXISTING,
                                 FILE_ATTRIBUTE_NORMAL, nullptr)) {}
    ~HeldOpen() { close(); }
    HeldOpen(const HeldOpen&) = delete;
    HeldOpen& operator=(const HeldOpen&) = delete;
    bool isOpen() const { return m_handle != INVALID_HANDLE_VALUE; }
    void close() {
        if (isOpen())
            ::CloseHandle(m_handle);
        m_handle = INVALID_HANDLE_VALUE;
    }

private:
    HANDLE m_handle;
};

// The least time a save refused by a held file spends trying again before it gives up (ReplacingFile.cpp: 10 tries 50 ms apart),
// less a try's wait, in ms.
constexpr qint64 kLeastRetryMs = 400;

}  // namespace

// Held open sharing reading only, the file can't be replaced: the save fails after its tries, the old file stays byte for byte and
// the temporary file goes; once the other program lets go, the save works.
TEST(SafeSave, HeldFileKeepsTheOldFile) {
    Saved saved;
    HeldOpen held(saved.path, FILE_SHARE_READ);
    ASSERT_TRUE(held.isOpen());
    QElapsedTimer timer;
    timer.start();
    const auto done = DoodleFormat::saveKeepingFrames(otherContent(), saved.path);
    const qint64 tried = timer.elapsed();
    ASSERT_FALSE(done);
    EXPECT_EQ(done.error().kind, FileError::Kind::CannotWrite);
    EXPECT_GE(tried, kLeastRetryMs);
    EXPECT_EQ(filesIn(saved.dir.path()), QStringList{QStringLiteral("canvas.doodle")});
    held.close();
    EXPECT_EQ(bytesOf(saved.path), saved.before);
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(otherContent(), saved.path));
    const auto back = io::loadFile(saved.path);
    ASSERT_TRUE(back);
    expectSameContent(otherContent(), back.value().content);
}

// Saved over by its short name, a file keeps its long one: a canvas's Save, and an export.
TEST(SafeSave, ShortNameKeepsTheLongName) {
    const QString name = QStringLiteral("Walk animation.doodle");
    QTemporaryDir dir;
    const QString path = dir.filePath(name);
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(richContent(), path));
    const QString shortPath = doodlebold::test::shortNameOf(path);
    if (shortPath.isEmpty())
        GTEST_SKIP() << "this drive gives files no short names";
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(otherContent(), shortPath));
    EXPECT_EQ(filesIn(dir.path()), QStringList{name});
    auto back = io::loadFile(path);
    ASSERT_TRUE(back);
    expectSameContent(otherContent(), back.value().content);
    ASSERT_TRUE(io::saveFile(richContent(), doodlebold::test::shortNameOf(path), DoodleFormat()));
    EXPECT_EQ(filesIn(dir.path()), QStringList{name});
    back = io::loadFile(path);
    ASSERT_TRUE(back);
    expectSameContent(richContent(), back.value().content);
}

// Held open sharing reading, writing and deleting, the file is either replaced or kept as it was (Windows 11 refuses the rename),
// and nothing is left beside it.
TEST(SafeSave, HeldDeletableFileIsWhole) {
    Saved saved;
    HeldOpen held(saved.path, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE);
    ASSERT_TRUE(held.isOpen());
    const auto done = DoodleFormat::saveKeepingFrames(otherContent(), saved.path);
    EXPECT_EQ(filesIn(saved.dir.path()), QStringList{QStringLiteral("canvas.doodle")});
    held.close();
    const auto back = io::loadFile(saved.path);
    ASSERT_TRUE(back);
    expectSameContent(done ? otherContent() : richContent(), back.value().content);
}
#endif
