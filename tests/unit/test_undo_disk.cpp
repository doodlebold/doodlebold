#include "core/document/Document.h"
#include "core/document/UndoDisk.h"
#include "core/io/RunFolder.h"
#include "core/paint/StrokeController.h"
#include "core/paint/StrokeMemory.h"

#include <QDir>
#include <QFile>
#include <QLockFile>
#include <QStandardPaths>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include <algorithm>
#include <limits>
#include <memory>
#include <random>

using namespace doodlebold;

namespace {

constexpr std::int64_t kNoLimit = std::numeric_limits<std::int64_t>::max();
// Tiles of noise the writer is kept busy with, about 62 MB: long enough (about a second) for steps sent after it to be still
// waiting when the test looks.
constexpr int kBusyTiles = 2000;

InputSample at(double x, double y) {
    InputSample s;
    s.pos = QPointF(x, y);
    return s;
}

// The nth of a set of overlapping strokes, each in its own colour, so each step paints over the last.
void paint(Document& doc, int n) {
    StrokeController stroke(&doc);
    BrushSettings st = defaultSettings(ToolType::Pencil);
    st.size = 600;
    ASSERT_TRUE(stroke.begin(at(10, 30 + 5 * n), QColor::fromHsv((n * 50) % 360, 255, 200), st));
    stroke.add(at(110, 40 + 3 * n));
    stroke.finish();
}

TileMap layerTiles(const Document& doc) {
    return doc.currentLayer()->pixels.tiles();
}

::testing::AssertionResult samePixels(const TileMap& a, const TileMap& b) {
    if (a.size() != b.size())
        return ::testing::AssertionFailure() << a.size() << " tiles against " << b.size();
    for (const auto& [coord, tile] : a) {
        const auto other = b.find(coord);
        if (other == b.end())
            return ::testing::AssertionFailure() << "no tile at " << coord.x << "," << coord.y;
        if (!tile != !other->second || (tile && tile->px != other->second->px))
            return ::testing::AssertionFailure() << "the tile at " << coord.x << "," << coord.y << " differs";
    }
    return ::testing::AssertionSuccess();
}

TilePtr noiseTile(std::mt19937& random) {
    auto tile = std::make_shared<Tile>();
    for (Channel& c : tile->px)
        c = Channel(random());
    return tile;
}

TilePtr flatTile(Channel value) {
    auto tile = std::make_shared<Tile>();
    tile->px.fill(value);
    return tile;
}

int stepFiles(const UndoDisk& disk) {
    return int(QDir(disk.runFolder()).entryList({QStringLiteral("step-*.undo")}, QDir::Files).size());
}

struct Recorder final : UndoDisk::Step {
    int written = 0;
    int failed = 0;
    int letGo = 0;
    void writeDone(bool ok) override { ++(ok ? written : failed); }
    void mustLetGo() override { ++letGo; }
};

// The store the canvases use and where they keep their steps, for one test; then as the core starts again.
struct UndoDiskSet {
    explicit UndoDiskSet(AppOptions::UndoPlace place) {
        Document::setUndoPlace(place);
        Document::setUndoDisk(disk);
    }
    ~UndoDiskSet() {
        Document::setUndoDisk(nullptr);
        Document::setUndoPlace(AppOptions::UndoPlace::RamOnly);
    }
    UndoDiskSet(const UndoDiskSet&) = delete;
    UndoDiskSet& operator=(const UndoDiskSet&) = delete;

    // Keeps the writer busy with a large step of its own, which the test forgets when it's done.
    UndoDisk::StepId occupyWriter() {
        std::mt19937 random(1);
        TileMap busy;
        for (int i = 0; i < kBusyTiles; ++i)
            busy[TileCoord{i, 0}] = noiseTile(random);
        return disk->write(&busyStep, busy, {}, 0);
    }

    QTemporaryDir root;
    std::shared_ptr<UndoDisk> disk = std::make_shared<UndoDisk>(root.path());
    Recorder busyStep;
};

struct MemorySetTo {
    explicit MemorySetTo(std::int64_t bytes) { stroke_memory::setPolicy({bytes, false}); }
    ~MemorySetTo() { stroke_memory::setPolicy({}); }
    MemorySetTo(const MemorySetTo&) = delete;
    MemorySetTo& operator=(const MemorySetTo&) = delete;
};

// Paints `count` steps, waiting for the disk after each, and gives the layer's tiles before them and after each.
std::vector<TileMap> paintSteps(Document& doc, UndoDisk& disk, int count) {
    std::vector<TileMap> states{layerTiles(doc)};
    for (int i = 0; i < count; ++i) {
        paint(doc, i);
        disk.waitForWrites();
        states.push_back(layerTiles(doc));
    }
    return states;
}

// Undoes every step and redoes them, checking the layer against each state on the way.
void undoAndRedoAll(Document& doc, const std::vector<TileMap>& states) {
    for (int i = int(states.size()) - 2; i >= 0; --i) {
        ASSERT_TRUE(doc.undo()) << "undo to state " << i;
        EXPECT_TRUE(samePixels(layerTiles(doc), states[std::size_t(i)])) << "after undoing to state " << i;
    }
    for (std::size_t i = 1; i < states.size(); ++i) {
        ASSERT_TRUE(doc.redo()) << "redo to state " << i;
        EXPECT_TRUE(samePixels(layerTiles(doc), states[i])) << "after redoing to state " << i;
    }
}

}

TEST(UndoDisk, PackedTilesRoundTrip) {
    QTemporaryDir root;
    UndoDisk store(root.path());
    ASSERT_TRUE(store.isOpen());
    std::mt19937 random(7);
    const TilePtr shared = flatTile(Channel(12345));
    TileMap before{{{0, 0}, noiseTile(random)}, {{1, 0}, nullptr}, {{2, 0}, shared}, {{3, 0}, shared}, {{-4, 9}, flatTile(0)}};
    TileMap after{{{0, 0}, shared}, {{1, 0}, noiseTile(random)}, {{2, 0}, nullptr}, {{3, 0}, flatTile(kChannelOne)}};
    Recorder step;
    const UndoDisk::StepId id = store.write(&step, before, after, 0);
    store.waitForWrites();
    ASSERT_EQ(step.written, 1);
    const std::optional<TileMap> beforeBack = store.read(id, true);
    const std::optional<TileMap> afterBack = store.read(id, false);
    ASSERT_TRUE(beforeBack && afterBack);
    EXPECT_TRUE(samePixels(*beforeBack, before));
    EXPECT_TRUE(samePixels(*afterBack, after));
    ASSERT_TRUE(beforeBack->contains(TileCoord{1, 0}));
    EXPECT_EQ(beforeBack->at(TileCoord{1, 0}), nullptr);
    EXPECT_EQ(beforeBack->at(TileCoord{2, 0}), beforeBack->at(TileCoord{3, 0})) << "a tile at two places comes back as one";
    EXPECT_GT(store.bytesOnDisk(), 0);
    EXPECT_LT(store.bytesOnDisk(), std::int64_t(5 * sizeof(Tile))) << "flat tiles pack small and a shared one is written once";
}

TEST(UndoDisk, RamOnlyWritesNothing) {
    const UndoDiskSet set(AppOptions::UndoPlace::RamOnly);
    const MemorySetTo oneByte(1);
    Document doc(QSize(120, 80), Qt::white);
    for (int i = 0; i < 3; ++i)
        paint(doc, i);
    set.disk->waitForWrites();
    EXPECT_EQ(stepFiles(*set.disk), 0);
    EXPECT_TRUE(doc.undo());
    const auto refused = doc.undo();
    ASSERT_FALSE(refused);
    EXPECT_EQ(refused.error(), EditError::UndoLetGo);
}

TEST(UndoDisk, NoStoreActsRamOnly) {
    Document::setUndoPlace(AppOptions::UndoPlace::DiskOnly);
    const MemorySetTo oneByte(1);
    Document doc(QSize(120, 80), Qt::white);
    for (int i = 0; i < 3; ++i)
        paint(doc, i);
    EXPECT_TRUE(doc.undo());
    EXPECT_FALSE(doc.undo());
    Document::setUndoPlace(AppOptions::UndoPlace::RamOnly);
}

TEST(UndoDisk, DiskOnlyWritesAllButNewest) {
    UndoDiskSet set(AppOptions::UndoPlace::DiskOnly);
    Document doc(QSize(120, 80), Qt::white);
    const std::vector<TileMap> states = paintSteps(doc, *set.disk, 5);
    EXPECT_EQ(stepFiles(*set.disk), 4);
    undoAndRedoAll(doc, states);
    // Undone twice over, from the files still there.
    undoAndRedoAll(doc, states);
}

TEST(UndoDisk, AutomaticWritesPastBudget) {
    UndoDiskSet set(AppOptions::UndoPlace::Automatic);
    {
        Document doc(QSize(120, 80), Qt::white);
        paintSteps(doc, *set.disk, 3);
        EXPECT_EQ(stepFiles(*set.disk), 0) << "within the budget every step stays in RAM";
    }
    const MemorySetTo oneByte(1);  // no step fits: all but the newest go to disk, as RAM only would let them go
    Document doc(QSize(120, 80), Qt::white);
    const std::vector<TileMap> states = paintSteps(doc, *set.disk, 4);
    EXPECT_EQ(stepFiles(*set.disk), 3);
    undoAndRedoAll(doc, states);
}

TEST(UndoDisk, AStepWrittenFreesTheTilesItHeld) {
    UndoDiskSet set(AppOptions::UndoPlace::DiskOnly);
    Document doc(QSize(120, 80), Qt::white);
    paint(doc, 0);
    // The tiles step 2 paints over: its before, and step 1's after.
    std::vector<std::weak_ptr<const Tile>> painted;
    for (const auto& [coord, tile] : layerTiles(doc))
        painted.push_back(tile);
    ASSERT_FALSE(painted.empty());
    paint(doc, 1);
    paint(doc, 2);  // step 2 is no longer the newest: it goes to disk
    const auto held = [&painted] { return std::count_if(painted.begin(), painted.end(), [](const auto& t) { return !t.expired(); }); };
    EXPECT_EQ(held(), std::ptrdiff_t(painted.size())) << "until they are written, the steps keep them";
    set.disk->waitForWrites();
    EXPECT_EQ(held(), 0);
    EXPECT_EQ(set.disk->bytesWaiting(), 0);
}

TEST(UndoDisk, WaitingStepUsesRam) {
    UndoDiskSet set(AppOptions::UndoPlace::DiskOnly);
    const UndoDisk::StepId busy = set.occupyWriter();
    Document doc(QSize(120, 80), Qt::white);
    std::vector<TileMap> states{layerTiles(doc)};
    for (int i = 0; i < 3; ++i) {
        paint(doc, i);
        states.push_back(layerTiles(doc));
    }
    ASSERT_GT(set.disk->bytesWaiting(), 0);
    undoAndRedoAll(doc, states);
    EXPECT_GT(set.disk->bytesWaiting(), 0) << "the steps were undone and redone while their writes waited";
    set.disk->waitForWrites();
    EXPECT_EQ(stepFiles(*set.disk), 3);  // two steps and the busy one
    undoAndRedoAll(doc, states);
    set.disk->forget(busy);
}

TEST(UndoDisk, ClosingLeavesNoFiles) {
    UndoDiskSet set(AppOptions::UndoPlace::DiskOnly);
    const UndoDisk::StepId busy = set.occupyWriter();
    auto doc = std::make_unique<Document>(QSize(120, 80), Qt::white);
    for (int i = 0; i < 4; ++i)
        paint(*doc, i);
    doc.reset();
    set.disk->forget(busy);
    set.disk->waitForWrites();
    EXPECT_EQ(stepFiles(*set.disk), 0);
    EXPECT_EQ(set.disk->bytesOnDisk(), 0);
    EXPECT_EQ(set.disk->bytesWaiting(), 0);
}

TEST(UndoDisk, CloseDeletesItsFiles) {
    QTemporaryDir root;
    auto disk = std::make_shared<UndoDisk>(root.path());
    const QString run = disk->runFolder();
    Document::setUndoPlace(AppOptions::UndoPlace::DiskOnly);
    Document::setUndoDisk(disk);
    auto doc = std::make_unique<Document>(QSize(120, 80), Qt::white);
    paintSteps(*doc, *disk, 3);
    EXPECT_EQ(stepFiles(*disk), 2);
    doc.reset();
    disk->waitForWrites();
    EXPECT_EQ(stepFiles(*disk), 0);
    Document::setUndoDisk(nullptr);
    Document::setUndoPlace(AppOptions::UndoPlace::RamOnly);
    disk.reset();
    EXPECT_FALSE(QDir(run).exists());
}

TEST(UndoDisk, StartDeletesCrashedRuns) {
    QTemporaryDir root;
    UndoDisk live(root.path());
    QString crashed;
    {
        // As a crash leaves it: the files, and a lock whose process is gone.
        run_folder::Opened run = run_folder::open(root.path());
        crashed = run.path;
        QFile step(crashed + QStringLiteral("/step-1.undo"));
        ASSERT_TRUE(step.open(QIODevice::WriteOnly));
    }
    ASSERT_TRUE(QDir(crashed).exists());
    UndoDisk::removeLeftovers(root.path());
    EXPECT_FALSE(QDir(crashed).exists());
    EXPECT_TRUE(QDir(live.runFolder()).exists());
}

TEST(UndoDisk, DiskLimitDropsOldest) {
    UndoDiskSet set(AppOptions::UndoPlace::DiskOnly);
    Document doc(QSize(120, 80), Qt::white);
    paintSteps(doc, *set.disk, 3);
    // Room for what the first two steps' files took: fewer than four of the larger ones that follow.
    const std::int64_t limit = set.disk->bytesOnDisk();
    set.disk->setLimits(limit, kNoLimit);
    for (int i = 3; i < 6; ++i) {
        paint(doc, i);
        set.disk->waitForWrites();
    }
    const int kept = stepFiles(*set.disk);
    EXPECT_GE(kept, 1);
    EXPECT_LT(kept, 4);
    EXPECT_LE(set.disk->bytesOnDisk(), limit);
    for (int i = 0; i <= kept; ++i)
        EXPECT_TRUE(doc.undo()) << "the newest in RAM and the newest on disk";
    const auto refused = doc.undo();
    ASSERT_FALSE(refused);
    EXPECT_EQ(refused.error(), EditError::UndoLetGo);
    for (int i = 0; i <= kept; ++i)
        EXPECT_TRUE(doc.redo());
}

TEST(UndoDisk, RedoRefusedAfterDrop) {
    UndoDiskSet set(AppOptions::UndoPlace::DiskOnly);
    Document doc(QSize(120, 80), Qt::white);
    const std::vector<TileMap> states = paintSteps(doc, *set.disk, 4);
    for (int i = 0; i < 3; ++i)
        ASSERT_TRUE(doc.undo());
    set.disk->setLimits(0, kNoLimit);  // lowered: kept to at the next look
    set.disk->waitForWrites();
    EXPECT_EQ(stepFiles(*set.disk), 0);
    const auto redone = doc.redo();
    ASSERT_FALSE(redone);
    EXPECT_EQ(redone.error(), EditError::UndoLetGo);
    EXPECT_FALSE(doc.undo());
    EXPECT_TRUE(samePixels(layerTiles(doc), states[1])) << "the canvas stays as it was";
}

TEST(UndoDisk, ZeroLimitDropsAll) {
    UndoDiskSet set(AppOptions::UndoPlace::DiskOnly);
    set.disk->setLimits(0, kNoLimit);
    Document doc(QSize(120, 80), Qt::white);
    const std::vector<TileMap> states = paintSteps(doc, *set.disk, 3);
    EXPECT_EQ(stepFiles(*set.disk), 0);
    EXPECT_TRUE(doc.undo());
    EXPECT_FALSE(doc.undo());
    EXPECT_TRUE(samePixels(layerTiles(doc), states[2]));
}

TEST(UndoDisk, FailedWriteDropsStep) {
    UndoDiskSet set(AppOptions::UndoPlace::DiskOnly);
    const QString run = set.disk->runFolder();
    const QFile::Permissions was = QFile::permissions(run);
    ASSERT_TRUE(QFile::setPermissions(run, QFile::ReadOwner | QFile::ExeOwner));
    if (QFile probe(run + QStringLiteral("/probe")); probe.open(QIODevice::WriteOnly)) {
        probe.remove();
        QFile::setPermissions(run, was);
        GTEST_SKIP() << "the folder can still be written (run as an administrator)";
    }
    Document doc(QSize(120, 80), Qt::white);
    const std::vector<TileMap> states = paintSteps(doc, *set.disk, 3);
    QFile::setPermissions(run, was);
    EXPECT_EQ(stepFiles(*set.disk), 0);
    EXPECT_TRUE(samePixels(layerTiles(doc), states[3]));
    EXPECT_TRUE(doc.undo());
    const auto refused = doc.undo();
    ASSERT_FALSE(refused);
    EXPECT_EQ(refused.error(), EditError::UndoLetGo);
    EXPECT_TRUE(samePixels(layerTiles(doc), states[2]));
}

TEST(UndoDisk, DeletedStepsTakeFiles) {
    UndoDiskSet set(AppOptions::UndoPlace::DiskOnly);
    const int steps = Document::undoSteps();
    Document::setUndoSteps(2);
    Document limited(QSize(120, 80), Qt::white);
    Document::setUndoSteps(steps);
    paintSteps(limited, *set.disk, 5);
    EXPECT_EQ(stepFiles(*set.disk), 1) << "of two steps kept, the newest is in RAM";

    Document branched(QSize(120, 80), Qt::white);
    paintSteps(branched, *set.disk, 4);
    EXPECT_EQ(stepFiles(*set.disk), 4);
    ASSERT_TRUE(branched.undo());
    ASSERT_TRUE(branched.undo());
    paint(branched, 7);  // the two undone steps go, one of them on disk
    set.disk->waitForWrites();
    EXPECT_EQ(stepFiles(*set.disk), 3);
}

TEST(UndoDisk, QueueDropsOldestFirst) {
    UndoDiskSet set(AppOptions::UndoPlace::DiskOnly);
    std::int64_t stepBytes = 0;
    {
        Document probe(QSize(120, 80), Qt::white);
        paint(probe, 0);
        stepBytes = std::int64_t(probe.currentLayer()->pixels.tileCount() * sizeof(Tile));
    }
    // Room for one painted-over step's tiles waiting, not two.
    set.disk->setLimits(kNoLimit, stepBytes * 3 / 2);
    const UndoDisk::StepId busy = set.occupyWriter();
    Document doc(QSize(120, 80), Qt::white);
    for (int i = 0; i < 4; ++i)
        paint(doc, i);  // each over the same tiles, the first over none
    EXPECT_LE(set.disk->bytesWaiting(), stepBytes * 3 / 2);
    EXPECT_TRUE(doc.undo()) << "the newest, in RAM";
    EXPECT_TRUE(doc.undo()) << "the newest waiting";
    EXPECT_FALSE(doc.undo());
    set.disk->forget(busy);
    set.disk->waitForWrites();
}

// As the program ends: the window lets go of the store first, and it goes with the last canvas's steps.
TEST(UndoDisk, StoreGoesWithLastStep) {
    QTemporaryDir root;
    auto disk = std::make_shared<UndoDisk>(root.path());
    const QString run = disk->runFolder();
    Document::setUndoPlace(AppOptions::UndoPlace::DiskOnly);
    Document::setUndoDisk(disk);
    auto doc = std::make_unique<Document>(QSize(120, 80), Qt::white);
    for (int i = 0; i < 4; ++i)
        paint(*doc, i);
    Document::setUndoDisk(nullptr);
    Document::setUndoPlace(AppOptions::UndoPlace::RamOnly);
    const std::weak_ptr<UndoDisk> held = disk;
    disk.reset();
    EXPECT_FALSE(held.expired()) << "the steps sent to disk hold it";
    doc.reset();
    EXPECT_TRUE(held.expired());
    EXPECT_FALSE(QDir(run).exists());
}

// The decision: a new place applies from the next step; steps already on disk stay readable, and with RAM only the first
// step let go takes the older ones on disk with it.
TEST(UndoDisk, RamOnlySwitchKeepsDisk) {
    UndoDiskSet set(AppOptions::UndoPlace::DiskOnly);
    Document doc(QSize(120, 80), Qt::white);
    std::vector<TileMap> states = paintSteps(doc, *set.disk, 4);
    EXPECT_EQ(stepFiles(*set.disk), 3);
    Document::setUndoPlace(AppOptions::UndoPlace::RamOnly);
    for (int i = 4; i < 6; ++i) {
        paint(doc, i);
        set.disk->waitForWrites();
        states.push_back(layerTiles(doc));
    }
    EXPECT_EQ(stepFiles(*set.disk), 3) << "RAM only writes nothing more";
    undoAndRedoAll(doc, states);

    const MemorySetTo oneByte(1);  // the steps in RAM no longer fit: they are let go, and the older ones on disk with them
    paint(doc, 6);
    set.disk->waitForWrites();
    EXPECT_EQ(stepFiles(*set.disk), 0);
    EXPECT_TRUE(doc.undo());
    const auto refused = doc.undo();
    ASSERT_FALSE(refused);
    EXPECT_EQ(refused.error(), EditError::UndoLetGo);
}

namespace {

QString recoveryFolderClamped(const QString& folder) {
    AppOptions::Values v;
    v.recoveryFolder = folder;
    return AppOptions::clamped(v).recoveryFolder;
}

}

TEST(RecoveryFolder, UndoFolderGivesDefault) {
    QStandardPaths::setTestModeEnabled(true);
    const QString undo = AppOptions::undoFolder();
    const QString fallback = AppOptions::defaultRecoveryFolder();
    EXPECT_EQ(recoveryFolderClamped(undo), fallback);
    EXPECT_EQ(recoveryFolderClamped(undo + QStringLiteral("/copies")), fallback);
    EXPECT_EQ(recoveryFolderClamped(undo + QStringLiteral("/")), fallback);
    EXPECT_EQ(recoveryFolderClamped(undo + QStringLiteral("/copies/")), fallback);
    EXPECT_EQ(recoveryFolderClamped(undo + QStringLiteral("/../undo/copies")), fallback);
    EXPECT_EQ(recoveryFolderClamped(QDir::toNativeSeparators(undo)), fallback);
}

TEST(RecoveryFolder, NearbyFolderIsKept) {
    QStandardPaths::setTestModeEnabled(true);
    const QString undo = AppOptions::undoFolder();
    EXPECT_EQ(recoveryFolderClamped(undo + QStringLiteral("2")), undo + QStringLiteral("2"));
    const QString data = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    EXPECT_EQ(recoveryFolderClamped(data), data) << "it looks only at its own run-* folders, not at undo/run-*";
    EXPECT_EQ(recoveryFolderClamped(undo + QStringLiteral("/..")), undo + QStringLiteral("/..")) << "the data folder, by another name";
}

#ifndef Q_OS_WIN
namespace {

// What only others than the owner may do with a file or folder: none of it may be allowed.
constexpr QFile::Permissions kGroupOrOthers =
    QFile::ReadGroup | QFile::WriteGroup | QFile::ExeGroup | QFile::ReadOther | QFile::WriteOther | QFile::ExeOther;
constexpr QFile::Permissions kOwnerAll = QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner;

bool ownerOnly(const QString& path) {
    const QFile::Permissions p = QFile::permissions(path);
    return (p & kGroupOrOthers) == QFile::Permissions() && (p & kOwnerAll) == kOwnerAll;
}

}

// A run's folder holds the user's paintings (undo steps, recovery copies, frames): only its owner may read it.
TEST(RunFolder, RunsAreOwnerOnly) {
    QTemporaryDir parent;
    const QString root = parent.filePath(QStringLiteral("made-here"));
    const run_folder::Opened run = run_folder::open(root);
    ASSERT_FALSE(run.path.isEmpty());
    EXPECT_TRUE(ownerOnly(run.path));
    EXPECT_TRUE(ownerOnly(root)) << "a root the program makes";
}

// A folder that was already there, such as one chosen in Options, keeps its permissions; the runs inside are owner-only.
TEST(RunFolder, ChosenRootKeepsItsPermissions) {
    QTemporaryDir root;
    const QFile::Permissions shared = kOwnerAll | QFile::ReadGroup | QFile::ExeGroup | QFile::ReadOther | QFile::ExeOther;
    ASSERT_TRUE(QFile::setPermissions(root.path(), shared));
    const run_folder::Opened run = run_folder::open(root.path());
    ASSERT_FALSE(run.path.isEmpty());
    EXPECT_TRUE(ownerOnly(run.path));
    EXPECT_EQ(QFile::permissions(root.path()) & (kOwnerAll | kGroupOrOthers), shared);
}
#endif
