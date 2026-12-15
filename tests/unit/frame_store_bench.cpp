// Memory and speed of a long 1080p animation with and without the frame store (FrameStore): what the process holds once the
// frames are made, the store's tiers, and how long a step to each frame takes, played through once from the first.
//
//   doodlebold_frame_store_bench <drawn|video> <frames> [<budget MB>] [--strokes]
//   doodlebold_frame_store_bench edit <canvas side> [<budget MB>]
//   doodlebold_frame_store_bench video <file> <budget MB>   (a real video, with the FFmpeg on the PATH)
//   doodlebold_frame_store_bench limit <budget MB>
//   doodlebold_frame_store_bench readback <file>   (a real video, with the FFmpeg on the PATH)
//   doodlebold_frame_store_bench storage <file|drawn|redrawn> [--old] [--scale <percent>] [--step <n>]
//   doodlebold_frame_store_bench formats <file|drawn|redrawn>
//   doodlebold_frame_store_bench estimate <file> <canvas width> <canvas height>
//   doodlebold_frame_store_bench resave <file>   (a real video, with the FFmpeg on the PATH)
//
// Without a budget, no store: every frame stays in memory, as before the store. Drawn frames are line art on a quarter of the
// tiles (painted values, never 8-bit); video frames are pictures over every tile (8-bit values), as Add Video makes them.
// --strokes: each frame also gets a stroke over a few tiles, an undo step of its own, at the default undo depth.
// --flip: then Flip Horizontal over every frame, timed, with the most the store kept whole while it ran.
// --pen-down: then how long a pen-down's look at what can give way to a brush takes (FrameStore::reclaimableBytes, and the
// size limit that asks it), with every frame kept whole: give a budget the frames fill.
// edit: how long one edit of the whole state takes (a hold changed) on three frames of a square canvas painted all over.
// video: Add Video end to end with a real file: its pictures read with FFmpeg, made a track's frames, the canvas saved (and saved
// again without the codec for 8-bit tiles, to a device that can't go back, for its saving), opened from the file, played through
// and the import undone; each timed.
// limit: a canvas at the file's layer limit (file_limits::kMaxLayers), a picture track filling it, each picture a small square:
// saved, then opened and timed, with what the process holds once open (away frames kept as their outlines) and how many frames
// are in memory then.
// readback: how long a frame takes to come back into memory, from the store (packed, on its disk) and from the saved file (decoded
// from its chunks): a real video's pictures made a track, saved, each frame let go of and read back from the store, then the file
// read whole without a store, its frames decoded one after another.
// storage: what the frame store keeps on disk, and the saved file, through Save, a play-through, a recovery copy, Flip on every
// frame (its undo step holding the frames before), a recovery copy again, Save again over the same file, and five rounds of one
// frame edited and saved: a real video's pictures (--scale and --step as Add Video's smaller size and lower rate, with its estimate
// of the store and the file printed first), or 240 drawn frames. --old saves as an
// export does (io::saveFile), as every save did before frames stayed references into their saved file, to compare with. Files the
// process holds open though deleted (an older save, kept readable for the frames only an undo step holds) are counted too.
// formats: what storage items 3 to 5 would save in a canvas's file, estimated by packing its frames' tiles as the file does (8-bit
// tiles with the frame codec at the file's level, others zlib'd): tiles stored once (by content), one-colour tiles as their colour,
// and each 8-bit tile as its difference from the previous frame's tile there, or from the last keyframe's, one every
// kKeyframeEvery frames. No file format is changed.
// estimate: how long Add Video's estimate keeps its dialog waiting (estimateFrameCosts at each of the dialog's sizes, as
// AnimationController::askAddVideo asks), on a canvas of the size given.
// resave: what a save over its own file costs: a real video's pictures made a track (as Add Video makes them, at its own size and
// rate), saved, the canvas opened from the file (its frames waiting there, as after opening it), then saved over itself unchanged,
// and again after a stroke on each of kEditedFrames frames; each save timed, with the file's size.
// The store's folder is made in the folder the bench runs in, not the system's temporary folder, which may be in RAM (tmpfs).

#include "core/animation/FrameStore.h"
#include "core/animation/FrameTileCodec.h"
#include "core/brush/BrushSettings.h"
#include "core/document/Document.h"
#include "core/animation/AnimationVideo.h"
#include "core/io/DoodleFormat.h"
#include "core/io/FileIo.h"
#include "core/io/FileLimits.h"
#include "core/document/EditError.h"
#include "core/paint/StrokeMemory.h"

#include <QBuffer>
#include <QFileInfo>
#include <QPainter>

#include <QCoreApplication>
#include <QDir>
#include <QTemporaryDir>

#include <chrono>
#include <filesystem>
#include <cstdio>
#include <map>
#include <unordered_map>
#include <optional>
#include <tuple>
#include <random>

using namespace doodlebold;

namespace {

constexpr QSize kCanvas(1920, 1080);
constexpr int kDrawnTileStep = 4;  // a drawn frame covers one tile in this many, as line art does
constexpr double kBytesPerMB = 1024.0 * 1024.0;

// Each frame's own tiles: a picture from noise, or painted values on a quarter of the tiles.
TiledImage frameImage(bool video, unsigned seed) {
    TiledImage out(kCanvas);
    std::mt19937 random(seed);
    if (video) {
        QImage image(kCanvas, QImage::Format_RGBA8888_Premultiplied);
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x)
                image.setPixelColor(x, y, QColor((x + int(random() % 24)) % 256, (y + int(seed)) % 256, int(random() % 64)));
        out.writeImage(image, QPoint(0, 0));
        return out;
    }
    for (int ty = 0; ty < out.tilesY(); ++ty)
        for (int tx = (ty + int(seed)) % kDrawnTileStep; tx < out.tilesX(); tx += kDrawnTileStep)
            for (Channel& v : out.writableTile(tx, ty)->px)
                v = Channel(random() & 0xffffU);
    return out;
}

// A stroke over a few tiles near the top left, recorded as one undo step as a brush stroke is.
void stroke(Document& doc, const QColor& color) {
    constexpr QRect kArea(10, 10, 150, 90);  // px: over six tiles
    const LayerId id = doc.currentLayerId();
    TiledImage* image = doc.paintTarget(id).value();
    TileMap before;
    const QRect tiles = image->tileRange(kArea);
    for (int ty = tiles.top(); ty <= tiles.bottom(); ++ty)
        for (int tx = tiles.left(); tx <= tiles.right(); ++tx)
            before[TileCoord{tx, ty}] = image->tileShared(tx, ty);
    image->fill(kArea, color);
    doc.commitPixelEdit(id, before, QStringLiteral("Stroke"));
}

// One edit of the whole state on three frames of a canvas painted all over, timed (Document::apply: normalize, sealStack, the
// undo step's stashed states).
double heldMB() {
    stroke_memory::giveBackFreed();
    return double(stroke_memory::heldBytes()) / kBytesPerMB;
}

// A device that can't go back, as a pipe is: DoodleFormat writes no 8-bit codec to it (it can't mark the version after).
class SequentialBuffer : public QIODevice {
public:
    SequentialBuffer() { open(QIODevice::WriteOnly); }
    bool isSequential() const override { return true; }
    qint64 size() const override { return m_bytes; }

protected:
    qint64 readData(char*, qint64) override { return -1; }
    qint64 writeData(const char*, qint64 n) override {
        m_bytes += n;
        return n;
    }

private:
    qint64 m_bytes = 0;
};

// The square each picture of the limit bench shows, px: one tile, so a frame has pixels to leave in the file but the file stays
// small at the limit's 30 000 frames.
constexpr int kLimitSquare = Tile::kSize;

int openAtTheLimit(int budgetMB) {
    using Clock = std::chrono::steady_clock;
    const auto ms = [](Clock::time_point since) { return std::chrono::duration<double, std::milli>(Clock::now() - since).count(); };
    QTemporaryDir folder(QDir::currentPath() + QStringLiteral("/frame-store-XXXXXX"));
    auto store = std::make_shared<FrameStore>(folder.filePath(QStringLiteral("store")));
    store->setBudget(std::int64_t(budgetMB) << 20);
    FrameStore::setShared(store);
    const QString path = folder.filePath(QStringLiteral("limit.doodle"));
    {
        Document doc(kCanvas, Qt::white);
        animation_ops::PictureTrack spec;
        spec.name = QStringLiteral("limit");
        spec.pictureName = QStringLiteral("limit.mp4");
        // A layer a picture, and the canvas's own drawing track's layer: the limit exactly.
        spec.pictures = file_limits::kMaxLayers - animation_ops::layersAndFolders(doc.state());
        auto start = Clock::now();
        const auto added = doc.addPictureTrack(spec, [](int i) {
            QImage picture(kCanvas, QImage::Format_RGBA8888_Premultiplied);
            picture.fill(Qt::transparent);
            QPainter(&picture).fillRect(QRect(0, 0, kLimitSquare, kLimitSquare), QColor::fromHsv(i % 360, 255, 255));
            return picture;
        });
        if (!added) {
            std::fprintf(stderr, "Add Video refused: %s\n", qPrintable(describe(added.error())));
            return 1;
        }
        store->waitForWork();
        std::printf("%d frames, %d layers and folders (the limit %d); made in %.0f ms\n", spec.pictures,
                    animation_ops::layersAndFolders(doc.state()), file_limits::kMaxLayers, ms(start));
        start = Clock::now();
        if (!io::saveFile(doc.content(), path, DoodleFormat())) {
            std::fprintf(stderr, "can't save\n");
            return 1;
        }
        std::printf("  saved in %.0f ms: %.1f MB\n", ms(start), double(QFileInfo(path).size()) / kBytesPerMB);
    }
    store->waitForWork();
    const double atStart = heldMB();
    const auto start = Clock::now();
    auto loaded = io::loadFile(path);
    if (!loaded) {
        std::fprintf(stderr, "can't open what was saved: %s\n", qPrintable(loaded.error().describe()));
        return 1;
    }
    const double readMs = ms(start);
    const double readMB = heldMB() - atStart;
    Document back(std::move(loaded.value().content));
    const double openMs = ms(start);
    int inMemory = 0;
    for (const AnimationFrame& f : back.animation().tracks.front().frames)
        inMemory += f.layers && f.layers->inMemory() ? 1 : 0;
    std::printf("  opened: read in %.0f ms (the process holds %.1f MB more), the canvas made in %.0f ms in all (%.1f MB more, %.0f "
                "bytes a frame); %d of %d frames in memory\n",
                readMs, readMB, openMs, heldMB() - atStart, (heldMB() - atStart) * kBytesPerMB / back.animation().tracks.front().frameCount(),
                inMemory, back.animation().tracks.front().frameCount());
    FrameStore::setShared(nullptr);
    return 0;
}

int timeReadBack(const QString& file) {
    using Clock = std::chrono::steady_clock;
    const auto ms = [](Clock::time_point since) { return std::chrono::duration<double, std::milli>(Clock::now() - since).count(); };
    const auto tools = FfmpegLocator::locate({}, {}, FfmpegLocator::onPath());
    if (!tools) {
        std::fprintf(stderr, "no FFmpeg\n");
        return 1;
    }
    const auto info = probeVideo(tools.value(), file);
    if (!info) {
        std::fprintf(stderr, "can't read %s\n", qPrintable(file));
        return 1;
    }
    QTemporaryDir folder(QDir::currentPath() + QStringLiteral("/frame-store-XXXXXX"));
    auto store = std::make_shared<FrameStore>(folder.filePath(QStringLiteral("store")));
    constexpr int kReadBackBudgetMB = 512;
    store->setBudget(std::int64_t(kReadBackBudgetMB) << 20);
    FrameStore::setShared(store);
    const QString path = folder.filePath(QStringLiteral("video.doodle"));
    int count = 0;
    {
        VideoReference v;
        v.path = QFileInfo(file).absoluteFilePath();
        v.sourceSize = info.value().size;
        v.sourceFps = info.value().fps;
        v.seconds = info.value().seconds;
        v.fps = info.value().fps;
        VideoFrames pictures(v, info.value().size, folder.filePath(QStringLiteral("cache")));
        (void)pictures.extract(tools.value(), {});
        count = v.pictureCount();
        Document doc(info.value().size, Qt::white);
        animation_ops::PictureTrack spec;
        spec.name = spec.pictureName = QFileInfo(file).fileName();
        spec.pictures = count;
        (void)doc.addPictureTrack(spec, [&pictures](int i) { return pictures.picture(i); });
        store->waitForWork();
        (void)io::saveFile(doc.content(), path, DoodleFormat());
        const std::vector<AnimationFrame>& frames = doc.animation().tracks.front().frames;
        double total = 0.0, worst = 0.0;
        for (const AnimationFrame& f : frames) {
            if (!f.layers)
                continue;  // the frame at the playhead: in the stack
            store->letGo(f.layers);
            const auto start = Clock::now();
            (void)f.layers->read();
            const double took = ms(start);
            total += took;
            worst = std::max(worst, took);
            store->letGo(f.layers);
        }
        std::printf("%s: %d frames of %d x %d\n  from the store (packed, on its disk): %.2f ms a frame, %.2f at worst\n",
                    qPrintable(QFileInfo(file).fileName()), count, info.value().size.width(), info.value().size.height(),
                    total / double(frames.size() - 1), worst);
    }
    store->waitForWork();
    FrameStore::setShared(nullptr);  // the file read whole: every frame decoded from its chunks, one after another
    const auto start = Clock::now();
    const auto loaded = io::loadFile(path);
    std::printf("  from the file (decoded from its chunks): %.2f ms a frame%s\n", ms(start) / count, loaded ? "" : " (FAILED)");
    return 0;
}

// Bytes of the files this process holds open that are deleted (/proc/self/fd): an older save kept alive by frames reading from it.
double heldDeletedMB() {
    double bytes = 0.0;
    std::error_code error;
    for (const auto& fd : std::filesystem::directory_iterator("/proc/self/fd", error)) {
        const std::string target = std::filesystem::read_symlink(fd.path(), error).string();
        constexpr std::string_view kDeleted = " (deleted)";
        if (!error && target.ends_with(kDeleted))
            bytes += double(std::filesystem::file_size(fd.path(), error));
    }
    return bytes / kBytesPerMB;
}

void setPixels(Document& doc, TiledImage pixels);

// As hand-drawn work often goes: 48 frames, each its previous one duplicated (Duplicate Frame) with a 256 px square redrawn, over a
// background layer of one colour.
void redrawnFrames(Document& doc) {
    constexpr int kDrawnFrames = 48;
    constexpr int kRedrawnSide = 256;  // px redrawn a frame, a square moving across
    TiledImage background(kCanvas);
    background.fill(QRect(QPoint(0, 0), kCanvas), QColor(210, 190, 160));
    setPixels(doc, background);
    (void)doc.addLayer();
    setPixels(doc, frameImage(false, 1));
    for (int f = 1; f < kDrawnFrames; ++f) {
        (void)doc.duplicateFrames({doc.currentFrame()});
        const QRect part(f * kRedrawnSide % (kCanvas.width() - kRedrawnSide), (f * 3 * kRedrawnSide / 2) % (kCanvas.height() - kRedrawnSide),
                         kRedrawnSide, kRedrawnSide);
        TiledImage redrawn = *doc.paintTarget(doc.currentLayerId()).value();  // tiles shared until replaced
        const TiledImage fresh = frameImage(false, unsigned(f + 100));
        for (int ty = part.top() / Tile::kSize; ty <= part.bottom() / Tile::kSize; ++ty)
            for (int tx = part.left() / Tile::kSize; tx <= part.right() / Tile::kSize; ++tx)
                redrawn.setTile(tx, ty, fresh.tileShared(tx, ty));
        setPixels(doc, redrawn);
    }
}

int measureStorage(const QString& what, bool old, int scale, int pictureStep) {
    using Clock = std::chrono::steady_clock;
    const auto ms = [](Clock::time_point since) { return std::chrono::duration<double, std::milli>(Clock::now() - since).count(); };
    constexpr int kDrawnFrames = 240;  // ten seconds at 24 drawings a second
    constexpr int kStorageBudgetMB = 512;
    QTemporaryDir folder(QDir::currentPath() + QStringLiteral("/frame-store-XXXXXX"));
    auto store = std::make_shared<FrameStore>(folder.filePath(QStringLiteral("store")));
    store->setBudget(std::int64_t(kStorageBudgetMB) << 20);
    FrameStore::setShared(store);
    const auto save = [old](const Document& doc, const QString& path) {
        return old ? io::saveFile(doc.content(), path, DoodleFormat()) : DoodleFormat::saveKeepingFrames(doc.content(), path);
    };
    const auto copy = [old, &folder, &ms](const Document& doc, const char* when) {
        const QString path = folder.filePath(QStringLiteral("recovery.doodle"));
        const auto start = Clock::now();
        (void)(old ? io::saveFile(doc.content(), path, DoodleFormat()) : DoodleFormat::writeRecoveryCopy(doc.content(), path));
        std::printf("  a recovery copy %s: %.1f MB in %.0f ms\n", when, double(QFileInfo(path).size()) / kBytesPerMB, ms(start));
    };
    const auto disk = [&store] {
        store->waitForWork();
        return double(store->diskBytes()) / kBytesPerMB;
    };
    {
        std::unique_ptr<Document> doc;
        if (what == QStringLiteral("redrawn")) {
            doc = std::make_unique<Document>(kCanvas, Qt::white);
            redrawnFrames(*doc);
            (void)doc->goToFrame(0);
        } else if (what == QStringLiteral("drawn")) {
            doc = std::make_unique<Document>(kCanvas, Qt::white);
            for (int f = 0; f < kDrawnFrames; ++f) {
                if (f > 0)
                    (void)doc->newFrame();
                setPixels(*doc, frameImage(false, unsigned(f)));
            }
            (void)doc->goToFrame(0);
        } else {
            const auto tools = FfmpegLocator::locate({}, {}, FfmpegLocator::onPath());
            if (!tools) {
                std::fprintf(stderr, "no FFmpeg\n");
                return 1;
            }
            const auto info = probeVideo(tools.value(), what);
            if (!info) {
                std::fprintf(stderr, "can't read %s\n", qPrintable(what));
                return 1;
            }
            VideoReference v;
            v.path = QFileInfo(what).absoluteFilePath();
            v.sourceSize = info.value().size;
            v.sourceFps = info.value().fps;
            v.seconds = info.value().seconds;
            v.fps = info.value().fps;
            v.scale = scale;
            v.step = pictureStep;
            // Add Video's estimate, to set against what the store and the file come to below.
            if (const auto costs = estimateFrameCosts(tools.value(), v, info.value().size, {scale}))
                std::printf("  estimated at %d %%, every %d: the store %.1f MB, the file %.1f MB at most\n", scale, pictureStep,
                            costs.value().jpeg.front().storeBytes * v.pictureCount() / kBytesPerMB,
                            costs.value().jpeg.front().fileBytes * v.pictureCount() / kBytesPerMB);
            VideoFrames pictures(v, info.value().size, folder.filePath(QStringLiteral("cache")));
            (void)pictures.extract(tools.value(), {});
            doc = std::make_unique<Document>(info.value().size, Qt::white);
            animation_ops::PictureTrack spec;
            spec.name = spec.pictureName = QFileInfo(what).fileName();
            spec.pictures = v.pictureCount();
            spec.step = v.step;
            spec.beats = v.beatCount();
            (void)doc->addPictureTrack(spec, [&pictures](int i) { return pictures.picture(i); });
        }
        const int beats = doc->animation().totalBeats();
        std::printf("%s, %d frames%s\n  made: the store %.1f MB on disk\n", qPrintable(QFileInfo(what).fileName()), beats,
                    old ? ", saved as before (an export's save)" : "", disk());
        const QString path = folder.filePath(QStringLiteral("canvas.doodle"));
        auto start = Clock::now();
        (void)save(*doc, path);
        std::printf("  saved in %.0f ms: the file %.1f MB, the store %.1f MB on disk\n", ms(start),
                    double(QFileInfo(path).size()) / kBytesPerMB, disk());
        start = Clock::now();
        double worst = 0.0;
        for (int b = 1; b < beats; ++b) {
            const auto step = Clock::now();
            (void)doc->goToBeat(b);
            worst = std::max(worst, ms(step));
        }
        std::printf("  played through: %.2f ms a step, %.2f at worst; the store %.1f MB on disk\n", ms(start) / (beats - 1), worst,
                    disk());
        {  // opened from the file and played through: every frame read on demand, shared tiles fetched from where they are
            auto opened = io::loadFile(path);
            if (opened) {
                Document back(std::move(opened.value().content));
                const auto from = Clock::now();
                double slowest = 0.0;
                for (int b = 1; b < beats; ++b) {
                    const auto step = Clock::now();
                    (void)back.goToBeat(b);
                    slowest = std::max(slowest, ms(step));
                }
                std::printf("  opened from the file and played through: %.2f ms a step, %.2f at worst\n", ms(from) / (beats - 1), slowest);
            }
        }
        (void)doc->goToBeat(0);
        copy(*doc, "after the save");
        start = Clock::now();
        (void)doc->reverseCanvas(true);
        std::printf("  Flip on every frame in %.0f ms, its undo step holding the frames before: the store %.1f MB on disk\n",
                    ms(start), disk());
        copy(*doc, "after Flip on every frame");
        (void)save(*doc, path);
        int notInFile = 0;
        for (const AnimationTrack& t : doc->animation().tracks)
            for (const AnimationFrame& f : t.frames)
                notInFile += f.layers && !f.layers->inFile() ? 1 : 0;
        std::printf("  saved again over the file: the store %.1f MB on disk, %.1f MB held open though deleted; %d frames not in the "
                    "file\n",
                    disk(), heldDeletedMB(), notInFile);
        // An edit of one frame and a save, a few times over: the frame before each edit is an undo step's only, and points into
        // the file the next save replaces.
        constexpr int kEditRounds = 5;
        constexpr QRect kEdit(0, 0, 64, 64);
        for (int round = 1; round <= kEditRounds; ++round) {
            (void)doc->goToCell(0, round * kEditRounds % doc->animation().tracks.front().frameCount());
            TiledImage* target = doc->paintTarget(doc->currentLayerId()).value();
            TileMap before = target->tiles();
            target->fill(kEdit, QColor::fromHsv(round * 60, 255, 255));
            doc->commitPixelEdit(doc->currentLayerId(), before, QStringLiteral("Edit"));
            (void)doc->goToCell(0, 0);
            (void)save(*doc, path);
            std::printf("  one frame edited and saved, round %d: the store %.1f MB on disk, %.1f MB held open though deleted\n", round,
                        disk(), heldDeletedMB());
        }
        doc->undoStack()->clear();
        std::printf("  the undo history cleared: the store %.1f MB on disk, %.1f MB held open though deleted\n", disk(), heldDeletedMB());
    }
    FrameStore::setShared(nullptr);
    return 0;
}

std::uint64_t tileHash(const Tile& t) {
    constexpr std::uint64_t kFnvOffset = 0xcbf29ce484222325ULL;
    constexpr std::uint64_t kFnvPrime = 0x100000001b3ULL;
    std::uint64_t h = kFnvOffset;
    for (const Channel v : t.px)
        h = (h ^ v) * kFnvPrime;
    return h;
}

bool oneColour(const Tile& t) {
    constexpr int kChannels = 4;
    for (std::size_t i = kChannels; i < t.px.size(); ++i)
        if (t.px[i] != t.px[i % kChannels])
            return false;
    return true;
}

// The 8-bit tile whose high bytes are `cur`'s less `base`'s, each mod 256: what a difference from another frame's tile packs.
Tile differenceOf(const Tile& cur, const Tile& base) {
    constexpr unsigned kByteBits = 8;
    constexpr unsigned kByte = 0xffU;
    Tile out(Tile::Unset{});
    for (std::size_t i = 0; i < cur.px.size(); ++i) {
        const unsigned d = ((unsigned(cur.px[i]) >> kByteBits) - (unsigned(base.px[i]) >> kByteBits)) & kByte;
        out.px[i] = Channel(d << kByteBits | d);
    }
    return out;
}

int estimateFormats(const QString& what) {
    constexpr int kKeyframeEvery = 12;  // half a second at 24 fps: a frame read on demand decodes its keyframe's tiles too
    constexpr int kFileLevel = 6;       // the file's level for 8-bit tiles (DoodleFormat kEightBitLevel)
    constexpr std::int64_t kRefBytes = 12;   // a reference to a tile written before: its place in the file and its size
    constexpr std::int64_t kColourBytes = 8;  // one colour: four 16-bit values
    QTemporaryDir folder(QDir::currentPath() + QStringLiteral("/frame-store-XXXXXX"));
    auto store = std::make_shared<FrameStore>(folder.filePath(QStringLiteral("store")));
    constexpr int kFormatsBudgetMB = 512;
    store->setBudget(std::int64_t(kFormatsBudgetMB) << 20);
    FrameStore::setShared(store);
    std::unique_ptr<Document> doc;
    if (what == QStringLiteral("drawn")) {
        constexpr int kDrawnFrames = 48;
        doc = std::make_unique<Document>(kCanvas, Qt::white);
        for (int f = 0; f < kDrawnFrames; ++f) {
            if (f > 0)
                (void)doc->newFrame();
            setPixels(*doc, frameImage(false, unsigned(f)));
        }
        (void)doc->goToFrame(0);
    } else if (what == QStringLiteral("redrawn")) {
        doc = std::make_unique<Document>(kCanvas, Qt::white);
        redrawnFrames(*doc);
        (void)doc->goToFrame(0);
    } else {
        const auto tools = FfmpegLocator::locate({}, {}, FfmpegLocator::onPath());
        if (!tools)
            return 1;
        const auto info = probeVideo(tools.value(), what);
        if (!info)
            return 1;
        VideoReference v;
        v.path = QFileInfo(what).absoluteFilePath();
        v.sourceSize = info.value().size;
        v.sourceFps = info.value().fps;
        v.seconds = info.value().seconds;
        v.fps = info.value().fps;
        VideoFrames pictures(v, info.value().size, folder.filePath(QStringLiteral("cache")));
        (void)pictures.extract(tools.value(), {});
        doc = std::make_unique<Document>(info.value().size, Qt::white);
        animation_ops::PictureTrack spec;
        spec.name = spec.pictureName = QFileInfo(what).fileName();
        spec.pictures = v.pictureCount();
        (void)doc->addPictureTrack(spec, [&pictures](int i) { return pictures.picture(i); });
        (void)doc->goToCell(0, 0);
        (void)doc->goToCell(1, 0);  // the pictures' first frame into its handle too
    }
    frame_codec::EightBitPacker packer(kFileLevel);
    const auto packed = [&packer](const Tile& t) -> std::int64_t {
        if (frame_codec::isEightBit(t))
            return std::int64_t(packer.pack(t).size());
        return std::int64_t(qCompress(reinterpret_cast<const uchar*>(t.px.data()), int(t.px.size() * sizeof(Channel))).size());
    };
    std::int64_t total = 0, shared = 0, flat = 0, flatAlone = 0, fromPrevious = 0, fromKeyframe = 0, tiles = 0;
    std::unordered_map<std::uint64_t, int> seen;
    double deltaMs = 0.0;
    using Clock = std::chrono::steady_clock;
    const std::vector<AnimationFrame>& frames = doc->animation().tracks.front().frames;
    using Place = std::tuple<int, int, int>;  // layer index, tile column, tile row
    std::map<Place, TilePtr> previous, keyframe;
    for (std::size_t f = 0; f < frames.size(); ++f) {
        if (!frames[f].layers)
            continue;
        const FrameLease nodes = frames[f].layers->read();
        const bool key = f % kKeyframeEvery == 0;
        std::map<Place, TilePtr> now;
        for (std::size_t l = 0; l < nodes->size(); ++l)
            for (const auto& [coord, tile] : (*nodes)[l].pixels.tiles()) {
                if (!tile)
                    continue;
                ++tiles;
                const std::int64_t size = packed(*tile);
                total += size;
                const bool one = oneColour(*tile);
                if (one)
                    flatAlone += size - kColourBytes;  // item 4 without item 3
                if (!seen.emplace(tileHash(*tile), 1).second)
                    shared += size - kRefBytes;
                else if (one)
                    flat += size - kColourBytes;  // and with it: the first of each colour only
                const Place place{int(l), coord.x, coord.y};
                now[place] = tile;
                if (!frame_codec::isEightBit(*tile))
                    continue;
                const auto start = Clock::now();
                if (const auto p = previous.find(place); p != previous.end() && frame_codec::isEightBit(*p->second))
                    fromPrevious += std::max<std::int64_t>(0, size - std::int64_t(packer.pack(differenceOf(*tile, *p->second)).size()));
                deltaMs += std::chrono::duration<double, std::milli>(Clock::now() - start).count();
                if (const auto k = keyframe.find(place); !key && k != keyframe.end() && frame_codec::isEightBit(*k->second))
                    fromKeyframe += std::max<std::int64_t>(0, size - std::int64_t(packer.pack(differenceOf(*tile, *k->second)).size()));
            }
        previous = now;
        if (key)
            keyframe = std::move(now);
    }
    QBuffer file;
    file.open(QIODevice::WriteOnly);
    (void)DoodleFormat().write(doc->content(), file, {});
    std::printf("  saved now (tiles stored once where they repeat): %.1f MB, version %u\n", double(file.size()) / kBytesPerMB,
                unsigned(std::uint8_t(file.data().at(8))));
    const auto share = [total](std::int64_t saved) { return 100.0 * double(saved) / double(std::max<std::int64_t>(1, total)); };
    std::printf("%s: %zu frames, %lld tiles, %.1f MB of tiles as written now\n", qPrintable(QFileInfo(what).fileName()), frames.size(),
                (long long)tiles, double(total) / kBytesPerMB);
    std::printf("  item 3, tiles stored once: saves %.1f MB (%.1f %%)\n", double(shared) / kBytesPerMB, share(shared));
    std::printf("  item 4, one-colour tiles as their colour: saves %.2f MB (%.2f %%) alone, %.2f MB (%.2f %%) with item 3\n",
                double(flatAlone) / kBytesPerMB, share(flatAlone), double(flat) / kBytesPerMB, share(flat));
    std::printf("  item 5, from the previous frame: saves %.1f MB (%.1f %%); from a keyframe every %d: %.1f MB (%.1f %%); packing a "
                "difference %.2f ms a tile\n",
                double(fromPrevious) / kBytesPerMB, share(fromPrevious), kKeyframeEvery, double(fromKeyframe) / kBytesPerMB,
                share(fromKeyframe), deltaMs / double(std::max<std::int64_t>(1, tiles)));
    doc.reset();
    FrameStore::setShared(nullptr);
    return 0;
}

int importVideo(const QString& file, int budgetMB) {
    using Clock = std::chrono::steady_clock;
    const auto ms = [](Clock::time_point since) { return std::chrono::duration<double, std::milli>(Clock::now() - since).count(); };
    const auto tools = FfmpegLocator::locate({}, {}, FfmpegLocator::onPath());
    if (!tools) {
        std::fprintf(stderr, "no FFmpeg\n");
        return 1;
    }
    const auto info = probeVideo(tools.value(), file);
    if (!info) {
        std::fprintf(stderr, "can't read %s\n", qPrintable(file));
        return 1;
    }
    QTemporaryDir folder(QDir::currentPath() + QStringLiteral("/frame-store-XXXXXX"));
    auto store = std::make_shared<FrameStore>(folder.filePath(QStringLiteral("store")));
    store->setBudget(std::int64_t(budgetMB) << 20);
    FrameStore::setShared(store);
    {
        VideoReference v;
        v.path = QFileInfo(file).absoluteFilePath();
        v.sourceSize = info.value().size;
        v.sourceFps = info.value().fps;
        v.seconds = info.value().seconds;
        v.fps = info.value().fps;
        VideoFrames pictures(v, info.value().size, folder.filePath(QStringLiteral("cache")));
        auto start = Clock::now();
        (void)pictures.extract(tools.value(), {});
        const int count = v.pictureCount();
        std::printf("%s: %d pictures of %d x %d; read by FFmpeg in %.0f ms (%.1f ms a picture)\n", qPrintable(QFileInfo(file).fileName()),
                    count, info.value().size.width(), info.value().size.height(), ms(start), ms(start) / count);
        Document doc(info.value().size, Qt::white);
        animation_ops::PictureTrack spec;
        spec.name = QFileInfo(file).completeBaseName();
        spec.pictureName = QFileInfo(file).fileName();
        spec.pictures = count;
        start = Clock::now();
        const double atStart = heldMB();
        (void)doc.addPictureTrack(spec, [&pictures](int i) { return pictures.picture(i); });
        store->waitForWork();
        std::printf("  Add Video: %.1f ms a frame, packed and previewed; store %.0f MB whole, %.0f MB on disk; the process holds %.0f MB "
                    "more\n",
                    ms(start) / count, double(store->wholeBytes()) / kBytesPerMB, double(store->diskBytes()) / kBytesPerMB,
                    heldMB() - atStart);
        const QString path = folder.filePath(QStringLiteral("video.doodle"));
        start = Clock::now();
        (void)io::saveFile(doc.content(), path, DoodleFormat());
        const double saveMs = ms(start);
        QFile written(path);
        written.open(QIODevice::ReadOnly);
        const std::uint32_t version = std::uint8_t(written.read(9).at(8));
        const double fileMB = double(QFileInfo(path).size()) / kBytesPerMB;
        std::printf("  saved (version %u) in %.1f ms a frame: %.2f MB a frame; the process holds %.0f MB more\n", version, saveMs / count,
                    fileMB / count, heldMB() - atStart);
        constexpr int kComparedFrames = 200;  // the file again without the 8-bit codec, for a short video only: its time again
        if (count <= kComparedFrames) {
            SequentialBuffer plain;
            (void)DoodleFormat().write(doc.content(), plain, {});
            const double tiles =
                double(count) * double(info.value().size.width() / Tile::kSize + 1) * double(info.value().size.height() / Tile::kSize + 1);
            std::printf("  without the 8-bit codec %.2f MB a frame (%.0f %% smaller with it, %.0f bytes a tile)\n",
                        double(plain.size()) / kBytesPerMB / count, 100.0 * (1.0 - fileMB * kBytesPerMB / double(plain.size())),
                        (double(plain.size()) - fileMB * kBytesPerMB) / tiles);
        }
        start = Clock::now();
        auto loaded = io::loadFile(path);
        if (!loaded) {
            std::fprintf(stderr, "can't open what was saved\n");
            return 1;
        }
        Document back(std::move(loaded.value().content));
        std::printf("  opened from the file in %.0f ms; the process holds %.0f MB more\n", ms(start), heldMB() - atStart);
        start = Clock::now();
        double worst = 0.0;
        const int track = 0;
        for (int f = 1; f < count; ++f) {
            const auto step = Clock::now();
            (void)back.goToCell(track, f);
            worst = std::max(worst, ms(step));
        }
        const QImage last = back.displayImage();
        const double playMs = ms(start);
        const double wholeAfterPlay = double(store->wholeBytes()) / kBytesPerMB;
        store->waitForWork();
        std::printf("  played through from the file: %.2f ms a step, %.2f at worst; the last picture %s; store %.0f MB whole then "
                    "(%.0f once packed), the process holds %.0f MB more\n",
                    playMs / (count - 1), worst,
                    last.pixelColor(100, 100) == pictures.picture(count - 1).pixelColor(100, 100) ? "as read" : "DIFFERS", wholeAfterPlay,
                    double(store->wholeBytes()) / kBytesPerMB, heldMB() - atStart);
        start = Clock::now();
        (void)doc.undo();
        std::printf("  Add Video undone in %.1f ms; %zu tracks left\n", ms(start), doc.animation().tracks.size());
    }
    FrameStore::setShared(nullptr);
    return 0;
}

int timeEdit(int side, std::optional<int> budgetMB) {
    QTemporaryDir folder(QDir::currentPath() + QStringLiteral("/frame-store-XXXXXX"));
    std::shared_ptr<FrameStore> store;
    if (budgetMB) {
        store = std::make_shared<FrameStore>(folder.path());
        store->setBudget(std::int64_t(*budgetMB) << 20);
        FrameStore::setShared(store);
    }
    {
        Document doc(QSize(side, side), Qt::white);
        for (int f = 0; f < 3; ++f) {
            if (f > 0)
                (void)doc.newFrame();
            (void)doc.fillLayer(doc.currentLayerId(), QColor::fromHsv(f * 90, 200, 200));
        }
        (void)doc.goToFrame(1);
        if (store)
            store->waitForWork();
        constexpr int kEdits = 10;
        using Clock = std::chrono::steady_clock;
        const auto start = Clock::now();
        for (int i = 0; i < kEdits; ++i)
            (void)doc.setFrameHold(1, 2 + i % 2);
        const double ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count() / kEdits;
        std::printf("edit on %d x %d, %s: %.2f ms an edit\n", side, side, store ? "store" : "no store", ms);
        if (store)
            store->waitForWork();
    }
    FrameStore::setShared(nullptr);
    return 0;
}

void setPixels(Document& doc, TiledImage pixels) {
    TiledImage* target = doc.paintTarget(doc.currentLayerId()).value();
    TileMap before = target->tiles();
    *target = std::move(pixels);
    doc.commitPixelEdit(doc.currentLayerId(), before, QStringLiteral("Frame"));
}

}

int timeEstimate(const QString& file, QSize canvas) {
    const auto tools = FfmpegLocator::locate({}, {}, FfmpegLocator::onPath());
    if (!tools)
        return 1;
    const auto info = probeVideo(tools.value(), file);
    if (!info)
        return 1;
    VideoReference v;
    v.path = QFileInfo(file).absoluteFilePath();
    v.sourceSize = info.value().size;
    v.seconds = info.value().seconds;
    const std::vector<int> scales = {VideoReference::kFullScale, 75, 50};  // AddVideoDialog::kScales, which is UI code
    using Clock = std::chrono::steady_clock;
    const auto start = Clock::now();
    const auto costs = estimateFrameCosts(tools.value(), v, canvas, scales);
    const double ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    std::printf("%s on %d x %d: %.0f ms\n", qPrintable(QFileInfo(file).fileName()), canvas.width(), canvas.height(), ms);
    if (!costs)
        return 1;
    for (const bool lossless : {false, true}) {
        std::printf("  %s", lossless ? "lossless" : "JPEG");
        for (std::size_t s = 0; s < scales.size(); ++s) {
            const FrameCost& c = (lossless ? costs.value().lossless : costs.value().jpeg)[s];
            std::printf("; %d %%: store %.2f, file %.2f MB a frame", scales[s], c.storeBytes / kBytesPerMB, c.fileBytes / kBytesPerMB);
        }
        std::printf("\n");
    }
    return 0;
}

int timeResave(const QString& what) {
    using Clock = std::chrono::steady_clock;
    const auto seconds = [](Clock::time_point since) { return std::chrono::duration<double>(Clock::now() - since).count(); };
    constexpr int kResaveBudgetMB = 512;  // the store's budget, as the storage mode's
    // Frames drawn on before the last save: a few, as a save after a little drawing has, spread over the video.
    constexpr int kEditedFrames = 3;
    const auto tools = FfmpegLocator::locate({}, {}, FfmpegLocator::onPath());
    const auto info = tools ? probeVideo(tools.value(), what) : Result<VideoInfo, QString>::failure({});
    if (!info) {
        std::fprintf(stderr, "can't read %s\n", qPrintable(what));
        return 1;
    }
    QTemporaryDir folder(QDir::currentPath() + QStringLiteral("/frame-store-XXXXXX"));
    auto store = std::make_shared<FrameStore>(folder.filePath(QStringLiteral("store")));
    store->setBudget(std::int64_t(kResaveBudgetMB) << 20);
    FrameStore::setShared(store);
    VideoReference v;
    v.path = QFileInfo(what).absoluteFilePath();
    v.sourceSize = info.value().size;
    v.sourceFps = info.value().fps;
    v.seconds = info.value().seconds;
    v.fps = info.value().fps;
    const QString path = folder.filePath(QStringLiteral("canvas.doodle"));
    const auto mb = [&path] { return double(QFileInfo(path).size()) / kBytesPerMB; };
    {
        VideoFrames pictures(v, info.value().size, folder.filePath(QStringLiteral("cache")));
        (void)pictures.extract(tools.value(), {});
        Document doc(info.value().size, Qt::white);
        animation_ops::PictureTrack spec;
        spec.name = spec.pictureName = QFileInfo(what).fileName();
        spec.pictures = v.pictureCount();
        (void)doc.addPictureTrack(spec, [&pictures](int i) { return pictures.picture(i); });
        store->waitForWork();
        const auto start = Clock::now();
        (void)DoodleFormat::saveKeepingFrames(doc.content(), path);
        std::printf("%s, %d frames: first save %.1f s, %.1f MB\n", qPrintable(QFileInfo(what).fileName()), v.pictureCount(),
                    seconds(start), mb());
    }
    store->waitForWork();
    auto opened = io::loadFile(path);
    if (!opened)
        return 1;
    Document doc(std::move(opened.value().content));
    auto start = Clock::now();
    const bool unchanged = bool(DoodleFormat::saveKeepingFrames(doc.content(), path));
    std::printf("  opened, saved over itself unchanged: %.1f s%s, %.1f MB\n", seconds(start), unchanged ? "" : " (FAILED)", mb());
    const int frames = doc.frameCount();
    for (int i = 1; i <= kEditedFrames; ++i) {
        (void)doc.goToFrame(frames * i / (kEditedFrames + 1));
        stroke(doc, QColor::fromHsv(i * 90, 255, 255));
    }
    (void)doc.goToFrame(0);
    start = Clock::now();
    const bool edited = bool(DoodleFormat::saveKeepingFrames(doc.content(), path));
    std::printf("  %d frames drawn on, saved over itself: %.1f s%s, %.1f MB\n", kEditedFrames, seconds(start),
                edited ? "" : " (FAILED)", mb());
    return 0;
}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    if (argc < 3) {
        std::fprintf(stderr, "usage: %s <drawn|video> <frames> [<budget MB>]\n", argv[0]);
        return 2;
    }
    const bool strokes = QString::fromLocal8Bit(argv[argc - 1]) == QStringLiteral("--strokes");
    const bool flip = QString::fromLocal8Bit(argv[argc - 1]) == QStringLiteral("--flip");
    const bool penDown = QString::fromLocal8Bit(argv[argc - 1]) == QStringLiteral("--pen-down");
    const int counted = strokes || flip || penDown ? argc - 1 : argc;
    std::optional<int> budgetMB;
    if (counted > 3)
        budgetMB = QString::fromLocal8Bit(argv[3]).toInt();
    if (QString::fromLocal8Bit(argv[1]) == QStringLiteral("resave"))
        return timeResave(QString::fromLocal8Bit(argv[2]));
    if (QString::fromLocal8Bit(argv[1]) == QStringLiteral("estimate") && argc > 4)
        return timeEstimate(QString::fromLocal8Bit(argv[2]), QSize(QString::fromLocal8Bit(argv[3]).toInt(), QString::fromLocal8Bit(argv[4]).toInt()));
    if (QString::fromLocal8Bit(argv[1]) == QStringLiteral("formats"))
        return estimateFormats(QString::fromLocal8Bit(argv[2]));
    if (QString::fromLocal8Bit(argv[1]) == QStringLiteral("storage")) {
        const QStringList args = QCoreApplication::arguments();
        const auto valueAfter = [&args](const char* flag, int otherwise) {
            const qsizetype at = args.indexOf(QString::fromLatin1(flag));
            return at >= 0 && at + 1 < args.size() ? args[at + 1].toInt() : otherwise;
        };
        return measureStorage(QString::fromLocal8Bit(argv[2]), args.contains(QStringLiteral("--old")),
                              valueAfter("--scale", VideoReference::kFullScale), valueAfter("--step", 1));
    }
    if (QString::fromLocal8Bit(argv[1]) == QStringLiteral("readback"))
        return timeReadBack(QString::fromLocal8Bit(argv[2]));
    if (QString::fromLocal8Bit(argv[1]) == QStringLiteral("limit"))
        return openAtTheLimit(QString::fromLocal8Bit(argv[2]).toInt());
    if (QString::fromLocal8Bit(argv[1]) == QStringLiteral("edit"))
        return timeEdit(QString::fromLocal8Bit(argv[2]).toInt(), budgetMB);
    if (QString::fromLocal8Bit(argv[1]) == QStringLiteral("video") && argc > 3 && QFileInfo::exists(QString::fromLocal8Bit(argv[2])))
        return importVideo(QString::fromLocal8Bit(argv[2]), QString::fromLocal8Bit(argv[3]).toInt());
    const bool video = QString::fromLocal8Bit(argv[1]) == QStringLiteral("video");
    const int frames = QString::fromLocal8Bit(argv[2]).toInt();
    QTemporaryDir folder(QDir::currentPath() + QStringLiteral("/frame-store-XXXXXX"));
    std::shared_ptr<FrameStore> store;
    if (budgetMB) {
        store = std::make_shared<FrameStore>(folder.path());
        store->setBudget(std::int64_t(*budgetMB) << 20);
        FrameStore::setShared(store);
    }
    if (!strokes)
        Document::setUndoSteps(1);  // the undo history out of the way: what is measured is the frames
    const double atStart = heldMB();
    using Clock = std::chrono::steady_clock;
    const auto made = Clock::now();
    {
        Document doc(kCanvas, Qt::white);
        for (int f = 0; f < frames; ++f) {
            if (f > 0)
                (void)doc.newFrame();
            setPixels(doc, frameImage(video, unsigned(f)));
            if (strokes)
                stroke(doc, QColor::fromHsv(f % 360, 255, 255));
        }
        (void)doc.goToFrame(0);
        if (store) {
            // How much of what is kept whole could give way to a brush at once, before and after the store catches up: a frame
            // not packed yet can't go.
            std::printf("  could give way to a brush: %.0f MB of %.0f MB kept whole, as the last frame is made\n",
                        double(store->reclaimableBytes()) / kBytesPerMB, double(store->wholeBytes()) / kBytesPerMB);
            store->waitForWork();
            std::printf("  could give way to a brush: %.0f MB of %.0f MB kept whole, once all are packed\n",
                        double(store->reclaimableBytes()) / kBytesPerMB, double(store->wholeBytes()) / kBytesPerMB);
        }
        const double makeS = std::chrono::duration<double>(Clock::now() - made).count();
        const double held = heldMB() - atStart;
        std::printf("%s%s, %d frames of 1920 x 1080, %s: made in %.1f s; the process holds %.0f MB more (%.2f MB a frame)\n",
                    video ? "video" : "drawn", strokes ? " with a stroke each (25 undo steps)" : "", frames, budgetMB ? qPrintable(QStringLiteral("store, budget %1 MB").arg(*budgetMB))
                                                                : "no store",
                    makeS, held, held / frames);
        int inMemory = 0;
        for (const AnimationFrame& f : doc.animation().track()->frames)
            inMemory += f.layers && f.layers->inMemory();
        std::printf("  frames whose layers are in memory: %d of %d\n", inMemory, frames);
        if (store)
            std::printf("  store: %.0f MB whole, %.0f MB packed in RAM, %.0f MB on disk, %.0f MB of previews in RAM\n",
                        double(store->wholeBytes()) / kBytesPerMB, double(store->packedBytes()) / kBytesPerMB,
                        double(store->diskBytes()) / kBytesPerMB, double(store->previewBytes()) / kBytesPerMB);
        double worstMs = 0.0;
        const auto played = Clock::now();
        for (int f = 1; f < frames; ++f) {
            const auto step = Clock::now();
            (void)doc.goToFrame(f);
            worstMs = std::max(worstMs, std::chrono::duration<double, std::milli>(Clock::now() - step).count());
        }
        const double playedMs = std::chrono::duration<double, std::milli>(Clock::now() - played).count();
        std::printf("  played through: %.2f ms a step, %.2f ms at worst; then the process holds %.0f MB more\n",
                    playedMs / std::max(1, frames - 1), worstMs, heldMB() - atStart);
        if (penDown && store) {
            constexpr int kLooks = 20;
            BrushSettings brush = defaultSettings(ToolType::Brush);
            brush.size = BrushSettings::kMaxSize;
            std::int64_t bytes = 0;
            const auto looked = Clock::now();
            for (int i = 0; i < kLooks; ++i)
                bytes = store->reclaimableBytes();
            const double lookMs = std::chrono::duration<double, std::milli>(Clock::now() - looked).count() / kLooks;
            const auto limited = Clock::now();
            for (int i = 0; i < kLooks; ++i)
                (void)stroke_memory::sizeLimit(brush, QSize(16000, 16000));
            const double limitMs = std::chrono::duration<double, std::milli>(Clock::now() - limited).count() / kLooks;
            std::printf("  pen-down with %.0f MB kept whole (%.0f MB could give way): reclaimableBytes %.2f ms, sizeLimit %.2f ms\n",
                        double(store->wholeBytes()) / kBytesPerMB, double(bytes) / kBytesPerMB, lookMs, limitMs);
        }
        if (flip) {
            std::int64_t mostWhole = 0;
            const auto flipped = Clock::now();
            (void)doc.reverseCanvas(true, [&](int, int) {
                if (store)
                    mostWhole = std::max(mostWhole, store->wholeBytes());
                return true;
            });
            if (store)
                store->waitForWork();
            const double flipMs = std::chrono::duration<double, std::milli>(Clock::now() - flipped).count();
            std::printf("  Flip Horizontal on every frame: %.1f s, %.1f ms a frame; at most %.0f MB kept whole meanwhile; then the "
                        "process holds %.0f MB more\n",
                        flipMs / 1000.0, flipMs / frames, double(mostWhole) / kBytesPerMB, heldMB() - atStart);
        }
    }
    FrameStore::setShared(nullptr);
    return 0;
}
