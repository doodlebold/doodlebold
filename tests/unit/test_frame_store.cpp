#include "IoTestSupport.h"
#include "ShortName.h"

#include "core/animation/FrameReadAhead.h"
#include "core/animation/FrameStore.h"
#include "core/animation/FrameTileCodec.h"
#include "core/document/Document.h"
#include "core/io/ByteIO.h"
#include "core/io/DoodleFormat.h"
#include "core/io/FileIo.h"
#include "core/io/FileLimits.h"
#include "core/paint/StrokeMemory.h"
#include "core/text/TextContent.h"
#include "core/util/CanvasIdle.h"
#include "core/util/StrokesPainting.h"

#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtEndian>

#include <atomic>
#include <chrono>
#include <cstring>
#include <functional>
#include <future>
#include <random>
#include <thread>

#include <gtest/gtest.h>

using namespace doodlebold;
using doodlebold::testing::expectCanvasPartOf;

namespace {

constexpr QSize kCanvas(256, 256);  // 4 × 4 tiles

// A layer painted in a different colour on each tile, with grain, as painting leaves it: no tile is an 8-bit one.
LayerNode paintedLayer(LayerStack& stack, unsigned seed) {
    LayerNode n = stack.makeRaster(QStringLiteral("painted"));
    n.pixels = TiledImage(kCanvas);
    std::mt19937 random(seed);
    for (int ty = 0; ty < n.pixels.tilesY(); ++ty)
        for (int tx = 0; tx < n.pixels.tilesX(); ++tx) {
            Tile* t = n.pixels.writableTile(tx, ty);
            for (Channel& v : t->px)
                v = Channel(random() & 0xffffU);
        }
    return n;
}

// A layer as a video's picture comes in: every value an 8-bit one (v × 257).
LayerNode pictureLayer(LayerStack& stack, unsigned seed) {
    LayerNode n = stack.makeRaster(QStringLiteral("picture"));
    QImage picture(kCanvas, QImage::Format_RGBA8888_Premultiplied);
    std::mt19937 random(seed);
    for (int y = 0; y < picture.height(); ++y)
        for (int x = 0; x < picture.width(); ++x)
            picture.setPixelColor(x, y, QColor(int(random() % 256), x % 256, y % 256));
    n.pixels = TiledImage(kCanvas);
    n.pixels.writeImage(picture, QPoint(0, 0));
    return n;
}

bool sameTiles(const TiledImage& a, const TiledImage& b) {
    if (a.tileCount() != b.tileCount())
        return false;
    for (const auto& [coord, tile] : a.tiles()) {
        const Tile* other = b.tile(coord.x, coord.y);
        if (!other || other->px != tile->px)
            return false;
    }
    return true;
}

class FrameStoreTest : public ::testing::Test {
protected:
    void SetUp() override {
        ASSERT_TRUE(m_root.isValid());
        m_store = std::make_shared<FrameStore>(m_root.path());
        ASSERT_TRUE(m_store->isOpen());
        FrameStore::setShared(m_store);
    }
    void TearDown() override { FrameStore::setShared(nullptr); }

    FrameHandle handleOf(std::vector<LayerNode> nodes) { return FrameLayers::make(std::move(nodes)); }

    QTemporaryDir m_root;
    std::shared_ptr<FrameStore> m_store;
    LayerStack m_stack{kCanvas};
};

// Paints `color` over `area` of the current layer and records it as one undo step, as a brush stroke would.
void paint(Document& doc, const QRect& area, const QColor& color) {
    const LayerId id = doc.currentLayerId();
    auto target = doc.paintTarget(id);
    ASSERT_TRUE(target);
    TiledImage* image = target.value();
    TileMap before;
    const QRect tiles = image->tileRange(area);
    for (int ty = tiles.top(); ty <= tiles.bottom(); ++ty)
        for (int tx = tiles.left(); tx <= tiles.right(); ++tx)
            before[TileCoord{tx, ty}] = image->tileShared(tx, ty);
    image->fill(area, color);
    doc.notifyPixelsChanged(id, area);
    doc.commitPixelEdit(id, before, QStringLiteral("Paint"));
}

constexpr int kFrames = 8;  // far enough that the last is out of the document's reach of frames it keeps near the playhead

// A drawn animation of kFrames frames, each its own colour at the top left; the playhead on the first.
void animation(Document& doc) {
    for (int f = 0; f < kFrames; ++f) {
        if (f > 0) {
            ASSERT_TRUE(doc.newFrame());
        }
        paint(doc, QRect(0, 0, 10, 10), QColor::fromHsv(f * 40, 255, 255));
    }
    ASSERT_TRUE(doc.goToFrame(0));
}

const FrameHandle& frameHandle(const Document& doc, int frame) {
    return doc.animation().track()->frames[static_cast<std::size_t>(frame)].layers;
}

}

// Either way of predicting a byte (a file's, from the left; the store's, from above) brings a tile back to the bit.
TEST(FrameTileCodec, AnEightBitTileComesBackToTheBit) {
    LayerStack stack(kCanvas);
    const LayerNode n = pictureLayer(stack, 1);
    for (const frame_codec::Prediction prediction : {frame_codec::Prediction::Left, frame_codec::Prediction::Above}) {
        frame_codec::EightBitPacker packer(1, prediction);
        for (const auto& [coord, tile] : n.pixels.tiles()) {
            ASSERT_TRUE(frame_codec::isEightBit(*tile));
            const std::vector<std::uint8_t>& packed = packer.pack(*tile);
            ASSERT_FALSE(packed.empty());
            Tile back(Tile::Unset{});
            ASSERT_TRUE(frame_codec::unpackEightBit(packed.data(), packed.size(), back, prediction));
            EXPECT_EQ(back.px, tile->px);
        }
    }
}

TEST(FrameTileCodec, APaintedTileIsNotAnEightBitOne) {
    LayerStack stack(kCanvas);
    const LayerNode n = paintedLayer(stack, 2);
    EXPECT_FALSE(frame_codec::isEightBit(*n.pixels.tile(0, 0)));
}

TEST_F(FrameStoreTest, AFrameLetGoComesBackTheSame) {
    std::vector<LayerNode> nodes;
    nodes.push_back(paintedLayer(m_stack, 3));
    const TiledImage original = nodes.front().pixels;
    const FrameHandle handle = handleOf(std::move(nodes));
    m_store->letGo(handle);
    EXPECT_FALSE(handle->inMemory());
    const FrameLease back = handle->read();
    EXPECT_TRUE(handle->inMemory());
    EXPECT_TRUE(sameTiles(back->front().pixels, original));
    EXPECT_EQ(back->front().props, handle->read()->front().props);
}

// A store let go of while its thread packs a frame nobody else holds. The crash this guards ("Resource deadlock avoided", after a
// test that passed) needs the store's last other owner to let go just while the frame, forgetting itself on the store's thread,
// holds the store: the store then ended there and its thread joined itself. No test can force that moment; this one runs the
// let-go-while-packing path many times, and the sanitizers watch it.
// A frame is packed and previewed once the canvas is idle (canvas_idle): while a value bar is dragged, say, a frame sealed at every
// step would be packed and previewed each time. Whoever waits for the store's work (loading, Add Video, the tests) has it done at
// once, busy or not.
TEST_F(FrameStoreTest, PackedWhenIdleOrWaited) {
    constexpr auto kLongerThanQuiet = canvas_idle::kQuietTime * 2;
    constexpr auto kPackedWithin = std::chrono::seconds(10);
    auto busy = std::make_unique<canvas_idle::Hold>();
    const FrameHandle waitedFor = handleOf({paintedLayer(m_stack, 1)});
    std::this_thread::sleep_for(kLongerThanQuiet);
    EXPECT_TRUE(waitedFor->previewImage().isNull());
    m_store->waitForWork();
    EXPECT_FALSE(waitedFor->previewImage().isNull());

    const FrameHandle later = handleOf({paintedLayer(m_stack, 2)});
    std::this_thread::sleep_for(kLongerThanQuiet);
    EXPECT_TRUE(later->previewImage().isNull());
    busy.reset();
    const auto since = std::chrono::steady_clock::now();
    while (later->previewImage().isNull() && std::chrono::steady_clock::now() - since < kPackedWithin)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    EXPECT_FALSE(later->previewImage().isNull());
    EXPECT_GE(std::chrono::steady_clock::now() - since, canvas_idle::kQuietTime);  // after the drag's end and the quiet time
}

// A canvas busy for long (a value held on a key, edits coming faster than the quiet time) can't keep its frames whole past the
// budget: once the frames waiting to be packed take more than kWaitingShare of it, the store packs them though the canvas is busy,
// until what waits is back under the limit.
TEST_F(FrameStoreTest, OverShareIsPackedWhenBusy) {
    constexpr auto kLongerThanQuiet = canvas_idle::kQuietTime * 2;
    constexpr auto kPackedWithin = std::chrono::seconds(10);
    const std::int64_t frameBytes =
        std::int64_t(kCanvas.width() / Tile::kSize) * (kCanvas.height() / Tile::kSize) * std::int64_t(sizeof(Tile));
    m_store->setBudget(std::int64_t(double(frameBytes) / FrameStore::kWaitingShare));  // one frame may wait, not two
    const auto previewedSoon = [&](const FrameHandle& frame) {
        const auto since = std::chrono::steady_clock::now();
        while (frame->previewImage().isNull() && std::chrono::steady_clock::now() - since < kPackedWithin)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return !frame->previewImage().isNull();
    };
    auto busy = std::make_unique<canvas_idle::Hold>();
    const FrameHandle first = handleOf({paintedLayer(m_stack, 1)});
    std::this_thread::sleep_for(kLongerThanQuiet);
    EXPECT_TRUE(first->previewImage().isNull());  // under the limit: it waits
    EXPECT_EQ(m_store->waitingBytes(), frameBytes);

    const FrameHandle second = handleOf({paintedLayer(m_stack, 2)});
    EXPECT_TRUE(previewedSoon(first));  // past it: the first is packed, busy or not
    std::this_thread::sleep_for(kLongerThanQuiet);
    EXPECT_TRUE(second->previewImage().isNull());  // and then what waits is under the limit again
    EXPECT_EQ(m_store->waitingBytes(), frameBytes);

    busy.reset();
    EXPECT_TRUE(previewedSoon(second));
    EXPECT_EQ(m_store->waitingBytes(), 0);
}

TEST_F(FrameStoreTest, AStoreLetGoWhileItPacksEnds) {
    constexpr int kRounds = 30;
    for (int round = 0; round < kRounds; ++round) {
        auto store = std::make_shared<FrameStore>(m_root.filePath(QStringLiteral("round-%1").arg(round)));
        FrameStore::setShared(store);
        std::vector<LayerNode> nodes;
        nodes.push_back(paintedLayer(m_stack, 500 + unsigned(round)));
        FrameHandle handle = FrameLayers::make(std::move(nodes));
        FrameStore::setShared(m_store);
        store->waitForJobsAtMost(0);  // its packing taken by the store's thread
        handle.reset();
        store.reset();
    }
    m_store->waitForWork();
}

TEST_F(FrameStoreTest, HeldFrameStaysInMemory) {
    std::vector<LayerNode> nodes;
    nodes.push_back(paintedLayer(m_stack, 4));
    const FrameHandle handle = handleOf(std::move(nodes));
    const FrameLease held = handle->read();
    m_store->letGo(handle);
    EXPECT_TRUE(handle->inMemory());
    EXPECT_EQ(handle->read(), held);  // the same layers, never a second copy
}

TEST_F(FrameStoreTest, ATileSharedByFramesIsPackedOnce) {
    std::vector<LayerNode> one;
    one.push_back(paintedLayer(m_stack, 5));
    LayerNode copy = one.front();  // a duplicated frame: the same tiles
    copy.props.id = m_stack.allocateId();
    const FrameHandle first = handleOf(std::move(one));
    m_store->waitForWork();
    const std::int64_t packedOnce = m_store->packedBytes() + m_store->diskBytes();
    std::vector<LayerNode> two;
    two.push_back(std::move(copy));
    const FrameHandle second = handleOf(std::move(two));
    m_store->waitForWork();
    EXPECT_EQ(m_store->packedBytes() + m_store->diskBytes(), packedOnce);
    // Read back, both share their tiles again.
    m_store->letGo(first);
    m_store->letGo(second);
    const FrameLease a = first->read();
    const FrameLease b = second->read();
    EXPECT_EQ(a->front().pixels.tileShared(1, 1), b->front().pixels.tileShared(1, 1));
}

// Repeat …'s copies share the tiles of the frames they copy: whole or packed, a repeat takes no more pixels than the frames it
// repeats. (Each copy has its own preview.)
TEST_F(FrameStoreTest, RepeatsShareTheirTiles) {
    constexpr int kTimes = 10;
    Document doc(kCanvas, Qt::white);
    animation(doc);
    m_store->waitForWork();
    const std::int64_t whole = m_store->wholeBytes();
    const std::int64_t packed = m_store->packedBytes() + m_store->diskBytes();
    ASSERT_TRUE(doc.repeatFrames({{0, 1}, {0, 2}, {0, 3}}, kTimes));
    m_store->waitForWork();
    EXPECT_EQ(doc.frameCount(), kFrames + 3 * (kTimes - 1));
    EXPECT_EQ(m_store->wholeBytes(), whole);
    EXPECT_EQ(m_store->packedBytes() + m_store->diskBytes(), packed);
}

TEST_F(FrameStoreTest, LeastRecentGoFirst) {
    constexpr int kHandles = 6;
    constexpr int kKept = 2;  // the budget holds two frames' tiles
    m_store->setBudget(static_cast<std::int64_t>(kKept) * 16 * static_cast<std::int64_t>(sizeof(Tile)));
    std::vector<FrameHandle> handles;
    for (int i = 0; i < kHandles; ++i) {
        std::vector<LayerNode> nodes;
        nodes.push_back(paintedLayer(m_stack, 10 + unsigned(i)));
        handles.push_back(handleOf(std::move(nodes)));
    }
    m_store->waitForWork();
    EXPECT_LE(m_store->wholeBytes(), m_store->budget());
    EXPECT_FALSE(handles.front()->inMemory());
    EXPECT_TRUE(handles.back()->inMemory());
}

TEST_F(FrameStoreTest, OverflowGoesToDisk) {
    m_store->setBudget(1);  // nothing kept whole, and no room for packed tiles in RAM
    std::vector<LayerNode> nodes;
    nodes.push_back(paintedLayer(m_stack, 20));
    const TiledImage original = nodes.front().pixels;
    const FrameHandle handle = handleOf(std::move(nodes));
    m_store->waitForWork();
    EXPECT_GT(m_store->diskBytes(), 0);
    EXPECT_EQ(m_store->packedBytes(), 0);
    EXPECT_FALSE(handle->inMemory());
    EXPECT_TRUE(sameTiles(handle->read()->front().pixels, original));
}

TEST_F(FrameStoreTest, PicturesGoToDiskAtOnce) {
    std::vector<LayerNode> nodes;
    nodes.push_back(pictureLayer(m_stack, 21));
    const TiledImage original = nodes.front().pixels;
    const FrameHandle handle = handleOf(std::move(nodes));
    m_store->waitForWork();
    EXPECT_GT(m_store->diskBytes(), 0);
    EXPECT_EQ(m_store->packedBytes(), 0);
    m_store->letGo(handle);
    EXPECT_TRUE(sameTiles(handle->read()->front().pixels, original));
}

TEST_F(FrameStoreTest, AFrameGoneTakesItsFilesWithIt) {
    std::vector<LayerNode> nodes;
    nodes.push_back(pictureLayer(m_stack, 22));
    FrameHandle handle = handleOf(std::move(nodes));
    m_store->waitForWork();
    ASSERT_GT(m_store->diskBytes(), 0);
    handle.reset();
    EXPECT_EQ(m_store->diskBytes(), 0);
    EXPECT_TRUE(QDir(m_store->runFolder()).entryList(QDir::Files).filter(QStringLiteral(".pack")).isEmpty());
}

TEST_F(FrameStoreTest, FullDiskKeepsInMemory) {
    // The store's first files' names taken by folders, so writing them fails as on a full disk. Not by deleting the run folder:
    // Windows deletes none while the run's lock file in it is open. The two frames' tiles take two files; more are taken in case
    // they are batched otherwise.
    constexpr int kBlockedFiles = 16;
    std::atomic<int> told{0};
    QObject::connect(m_store.get(), &FrameStore::diskFull, [&told] { ++told; });
    const QDir run(m_store->runFolder());
    for (int i = 1; i <= kBlockedFiles; ++i)
        ASSERT_TRUE(run.mkdir(QStringLiteral("frames-%1.pack").arg(i)));
    std::vector<FrameHandle> handles;
    for (unsigned i = 0; i < 2; ++i) {
        std::vector<LayerNode> nodes;
        nodes.push_back(pictureLayer(m_stack, 30 + i));
        handles.push_back(handleOf(std::move(nodes)));
    }
    m_store->waitForWork();
    EXPECT_EQ(m_store->diskBytes(), 0);
    EXPECT_GT(m_store->packedBytes(), 0);
    EXPECT_EQ(told, 1);
    m_store->letGo(handles.front());
    EXPECT_FALSE(handles.front()->inMemory());
    EXPECT_TRUE(handles.front()->read());
}

TEST_F(FrameStoreTest, ReadBackKeepsHandle) {
    Document doc(kCanvas, Qt::white);
    animation(doc);
    const FrameHandle last = frameHandle(doc, kFrames - 1);
    m_store->letGo(last);
    ASSERT_FALSE(last->inMemory());
    ASSERT_TRUE(doc.goToFrame(kFrames - 1));
    paint(doc, QRect(0, 0, 10, 10), Qt::black);
    ASSERT_TRUE(doc.goToFrame(0));
    ASSERT_TRUE(frameHandle(doc, kFrames - 1));
    EXPECT_NE(frameHandle(doc, kFrames - 1), last);
    const std::array<Channel, 4> was = last->read()->front().pixels.pixel(5, 5);
    EXPECT_NE(was[0], 0);  // still its own colour, not the black painted over a copy
    ASSERT_TRUE(doc.goToFrame(kFrames - 1));
    EXPECT_EQ(doc.projection().pixel(5, 5), QColor(Qt::black).rgba());
}

TEST_F(FrameStoreTest, UndoReachesAFrameTheStoreLetGo) {
    Document doc(kCanvas, Qt::white);
    animation(doc);
    ASSERT_TRUE(doc.goToFrame(kFrames - 1));
    const QRgb before = doc.projection().pixel(5, 5);
    paint(doc, QRect(0, 0, 10, 10), Qt::black);
    ASSERT_TRUE(doc.goToFrame(0));
    m_store->letGo(frameHandle(doc, kFrames - 1));
    ASSERT_FALSE(frameHandle(doc, kFrames - 1)->inMemory());
    ASSERT_TRUE(doc.undo());
    EXPECT_EQ(doc.currentFrame(), kFrames - 1);
    EXPECT_EQ(doc.projection().pixel(5, 5), before);
}

TEST_F(FrameStoreTest, NearFramesStayInMemory) {
    Document doc(kCanvas, Qt::white);
    animation(doc);
    m_store->setBudget(1);
    m_store->waitForWork();
    doc.waitForReadAhead();
    EXPECT_TRUE(frameHandle(doc, 1)->inMemory());
    EXPECT_TRUE(frameHandle(doc, FrameStore::kNearFrames)->inMemory());
    EXPECT_FALSE(frameHandle(doc, kFrames - 1)->inMemory());
}

TEST_F(FrameStoreTest, AFrameReadBackOnAnotherThreadIsSafe) {
    std::vector<FrameHandle> handles;
    for (unsigned i = 0; i < 4; ++i) {
        std::vector<LayerNode> nodes;
        nodes.push_back(paintedLayer(m_stack, 40 + i));
        handles.push_back(handleOf(std::move(nodes)));
    }
    m_store->setBudget(1);
    m_store->waitForWork();
    std::atomic<int> read{0};
    std::vector<std::thread> threads;
    for (const FrameHandle& h : handles)
        threads.emplace_back([&read, h] {
            for (int i = 0; i < 4; ++i)
                read += h->read()->front().pixels.tileCount() > 0;
        });
    for (std::thread& t : threads)
        t.join();
    EXPECT_EQ(read, 16);
}

TEST_F(FrameStoreTest, DamagedFrameToldOnce) {
    std::atomic<int> told{0};
    QObject::connect(m_store.get(), &FrameStore::readFailed, [&told] { ++told; });
    Document doc(kCanvas, Qt::white);
    animation(doc);
    m_store->setBudget(1);  // every packed tile to disk
    m_store->waitForWork();
    const FrameHandle last = frameHandle(doc, kFrames - 1);
    ASSERT_FALSE(last->inMemory());
    for (const QString& name : QDir(m_store->runFolder()).entryList({QStringLiteral("*.pack")}, QDir::Files)) {
        QFile file(QDir(m_store->runFolder()).filePath(name));
        ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));  // as a damaged disk would leave it
    }
    EXPECT_TRUE(last->read());
    EXPECT_TRUE(last->damaged());
    EXPECT_EQ(told, 1);
    QBuffer buffer;
    buffer.open(QIODevice::WriteOnly);
    const FileResult<> saved = DoodleFormat().write(doc.content(), buffer, {});
    ASSERT_FALSE(saved);
    EXPECT_TRUE(saved.error().detail.contains(QStringLiteral("of track \"%1\"").arg(doc.animation().track()->name)));
    EXPECT_TRUE(saved.error().detail.contains(QStringLiteral("frame ")));
    EXPECT_EQ(told, 1);  // once a run
}

namespace {

constexpr int kVideoFrames = 32;  // 1080p pictures, 16 MB each kept whole: 512 MB in all
constexpr QSize kVideoCanvas(1920, 1080);
const QSize kBrushCanvas(16000, 16000);  // a canvas a big brush's estimate reaches hundreds of MB on

// kVideoFrames frames of pictures, each tile its own, as a video's are; the playhead on the first, every frame packed.
void videoAnimation(Document& doc, FrameStore& store) {
    for (int f = 0; f < kVideoFrames; ++f) {
        if (f > 0) {
            ASSERT_TRUE(doc.newFrame());
        }
        QImage picture(kVideoCanvas, QImage::Format_RGBA8888_Premultiplied);
        picture.fill(QColor::fromHsv(f * 10, 200, 200));
        picture.setPixelColor(f, f, Qt::black);
        TiledImage* target = doc.paintTarget(doc.currentLayerId()).value();
        target->writeImage(picture, QPoint(0, 0));
        for (const auto& [coord, tile] : target->tiles())
            target->setTile(coord.x, coord.y, std::make_shared<Tile>(*tile));
    }
    ASSERT_TRUE(doc.goToFrame(0));
    store.waitForWork();
    doc.waitForReadAhead();
}

BrushSettings bigBrush() {
    BrushSettings brush = defaultSettings(ToolType::Brush);
    brush.size = BrushSettings::kMaxSize;
    return brush;
}

std::int64_t estimateAt(int size) {
    BrushSettings brush = bigBrush();
    brush.size = size;
    return stroke_memory::estimateBytes(brush, kBrushCanvas);
}

}

// Frames give way to brushes (decided 2026-12-13): the frames kept whole that could go count as room for a brush, so a big brush
// gets the size it would with no animation open. Checked on the store's own count rather than on what the process holds, which a
// sanitizer's allocator inflates and never gives back (frame_store_bench shows the memory itself going).
TEST_F(FrameStoreTest, WholeFramesMakeRoom) {
    m_store->setBudget(std::int64_t(4) << 30);  // room to keep them all whole
    Document doc(kVideoCanvas, Qt::white);
    videoAnimation(doc, *m_store);
    const std::int64_t frameBytes = 510 * std::int64_t(sizeof(Tile));  // a 1080p frame's tiles
    // All but the frame in the stack and those the document keeps near the playhead.
    EXPECT_GE(stroke_memory::givesWayBytes(), (kVideoFrames - 1 - FrameStore::kNearFrames) * frameBytes);
    constexpr std::int64_t kRoom = std::int64_t(512) << 20;  // bytes free for the brush, the frames that can go aside
    constexpr std::int64_t kSlack = std::int64_t(32) << 20;  // what the process holds wavers between two looks
    stroke_memory::usableOverride() = stroke_memory::heldBytes() - stroke_memory::givesWayBytes() + kRoom;
    const int withFrames = stroke_memory::sizeLimit(bigBrush(), kBrushCanvas).value_or(bigBrush().size);
    const int alone = stroke_memory::largestSizeWithin(bigBrush(), kBrushCanvas, kRoom);  // as with nothing held
    EXPECT_GE(estimateAt(withFrames), estimateAt(alone) - kSlack);
    stroke_memory::usableOverride() = 0;
}

// A stroke that needs the room has the frames that can go let go of before it starts; those near the playhead stay, and the
// others come back when next used.
TEST_F(FrameStoreTest, BigBrushEvictsFarFrames) {
    m_store->setBudget(std::int64_t(4) << 30);
    Document doc(kVideoCanvas, Qt::white);
    videoAnimation(doc, *m_store);
    stroke_memory::usableOverride() = stroke_memory::heldBytes();  // no room: the big brush needs the frames' memory
    stroke_memory::makeRoomFor(bigBrush(), kBrushCanvas);  // as a stroke starts
    EXPECT_FALSE(frameHandle(doc, kVideoFrames - 1)->inMemory());
    EXPECT_TRUE(frameHandle(doc, 1)->inMemory());  // near the playhead
    EXPECT_EQ(stroke_memory::givesWayBytes(), 0);
    ASSERT_TRUE(doc.goToFrame(kVideoFrames - 1));  // comes back
    EXPECT_EQ(doc.projection().pixel(100, 100), QColor::fromHsv((kVideoFrames - 1) * 10, 200, 200).rgba());
    stroke_memory::usableOverride() = 0;
}

namespace {

bool closeTo(QColor a, QColor b) {
    constexpr int kTolerance = 16;  // 8-bit steps: a preview is scaled down and drawn back up
    return std::abs(a.red() - b.red()) <= kTolerance && std::abs(a.green() - b.green()) <= kTolerance &&
           std::abs(a.blue() - b.blue()) <= kTolerance && std::abs(a.alpha() - b.alpha()) <= kTolerance;
}

QColor frameColour(int frame) {
    return QColor::fromHsv(frame * 40, 255, 255);  // as animation() paints them
}

}

TEST_F(FrameStoreTest, PreviewIsHalfAndCapped) {
    std::vector<LayerNode> nodes;
    nodes.push_back(paintedLayer(m_stack, 50));
    const FrameHandle smallLayer = handleOf(std::move(nodes));
    LayerStack wide(QSize(4000, 2000));
    LayerNode n = wide.makeRaster(QStringLiteral("wide"));
    n.pixels = TiledImage(QSize(4000, 2000));
    n.pixels.fill(QRect(0, 0, 100, 100), Qt::red);
    std::vector<LayerNode> wideNodes;
    wideNodes.push_back(std::move(n));
    const FrameHandle large = handleOf(std::move(wideNodes));
    m_store->waitForWork();
    EXPECT_EQ(smallLayer->previewImage().size(), QSize(128, 128));
    EXPECT_EQ(large->previewImage().size(), QSize(FrameStore::kPreviewLongSide, FrameStore::kPreviewLongSide / 2));
    EXPECT_GT(m_store->previewBytes(), 0);
}

TEST_F(FrameStoreTest, PreviewKeepsColours) {
    Document doc(kCanvas, Qt::white);
    animation(doc);
    m_store->waitForWork();
    const QImage preview = frameHandle(doc, kFrames - 1)->previewImage();
    ASSERT_FALSE(preview.isNull());
    EXPECT_TRUE(closeTo(preview.pixelColor(2, 2), frameColour(kFrames - 1)));
    EXPECT_EQ(preview.pixelColor(100, 100).alpha(), 0);  // its track alone: transparent where nothing is drawn
}

TEST_F(FrameStoreTest, CellUsesThePreview) {
    Document doc(kCanvas, Qt::white);
    animation(doc);
    const FrameHandle last = frameHandle(doc, kFrames - 1);
    m_store->letGo(last);
    constexpr int kCellHeight = 64;
    const QImage cell = doc.cellThumbnail(0, kFrames - 1, kCellHeight);
    EXPECT_FALSE(last->inMemory());  // not read back to make it
    EXPECT_TRUE(closeTo(cell.pixelColor(1, 1), frameColour(kFrames - 1)));
    EXPECT_TRUE(closeTo(cell.pixelColor(cell.width() - 2, cell.height() - 2), Qt::white));
}

TEST_F(FrameStoreTest, ScrubShowsPreviews) {
    Document doc(kCanvas, Qt::white);
    animation(doc);
    const FrameHandle last = frameHandle(doc, kFrames - 1);
    m_store->letGo(last);
    ASSERT_TRUE(doc.scrubTo(kFrames - 1));
    EXPECT_EQ(doc.beat(), 0);  // the frames stay as they were
    EXPECT_EQ(doc.shownBeat(), kFrames - 1);
    EXPECT_TRUE(closeTo(doc.displayImage().pixelColor(4, 4), frameColour(kFrames - 1)));
    doc.endScrub();
    EXPECT_EQ(doc.beat(), kFrames - 1);
    EXPECT_EQ(doc.shownBeat(), kFrames - 1);
    EXPECT_EQ(doc.displayImage().pixelColor(4, 4).rgba(), frameColour(kFrames - 1).rgba());
}

// A scrub's picture draws a faded track at its opacity over the tracks below, whether the track's frame is in memory (the upper
// track's, at the playhead) or comes from its preview (the lower track's last frame, let go).
TEST_F(FrameStoreTest, ScrubDrawsFadedTrack) {
    Document doc(kCanvas, Qt::white);
    animation(doc);
    ASSERT_TRUE(doc.addTrack());  // over the first, one frame at beat 0
    paint(doc, QRect(0, 0, 4, 4), Qt::black);
    ASSERT_TRUE(doc.setFrameHold(0, kFrames));  // held to the first track's end, where the scrub goes
    constexpr int kHalf = 50;  // percent
    ASSERT_TRUE(doc.setTrackOpacity(0, kHalf));
    ASSERT_TRUE(doc.setTrackOpacity(1, kHalf));
    const FrameHandle last = doc.animation().tracks[0].frames[kFrames - 1].layers;
    m_store->letGo(last);
    ASSERT_TRUE(doc.scrubTo(kFrames - 1));
    EXPECT_EQ(doc.beat(), 0);  // shown from the previews: the frame was out of memory (the read-ahead reads it back now)
    const QImage picture = doc.displayImage();
    const QColor colour = frameColour(kFrames - 1);
    const auto halfOver = [](const QColor& top, const QColor& below) {
        return QColor((top.red() + below.red()) / 2, (top.green() + below.green()) / 2, (top.blue() + below.blue()) / 2);
    };
    const QColor lower = halfOver(colour, Qt::white);  // the lower track's preview, half over the paper
    EXPECT_TRUE(closeTo(picture.pixelColor(6, 6), lower));
    EXPECT_TRUE(closeTo(picture.pixelColor(2, 2), halfOver(Qt::black, lower)));
    EXPECT_TRUE(closeTo(picture.pixelColor(100, 100), Qt::white));
}

TEST_F(FrameStoreTest, ScrubInMemoryIsInstant) {
    Document doc(kCanvas, Qt::white);
    animation(doc);
    ASSERT_TRUE(doc.scrubTo(FrameStore::kNearFrames));
    EXPECT_EQ(doc.beat(), FrameStore::kNearFrames);
    EXPECT_EQ(doc.displayImage().pixelColor(4, 4).rgba(), frameColour(FrameStore::kNearFrames).rgba());
    doc.endScrub();
    EXPECT_EQ(doc.beat(), FrameStore::kNearFrames);
}

namespace {

// `frames` frames, each painted all over with grain of its own: distinct tiles, none shared.
void grainyAnimation(Document& doc, int frames) {
    for (int f = 0; f < frames; ++f) {
        if (f > 0) {
            ASSERT_TRUE(doc.newFrame());
        }
        TiledImage* target = doc.paintTarget(doc.currentLayerId()).value();
        std::mt19937 random(static_cast<unsigned>(f));
        for (int ty = 0; ty < target->tilesY(); ++ty)
            for (int tx = 0; tx < target->tilesX(); ++tx)
                for (Channel& v : target->writableTile(tx, ty)->px)
                    v = Channel(random() & 0xffffU);
    }
    ASSERT_TRUE(doc.goToFrame(0));
}

std::vector<FrameHandle> handlesOf(const Document& doc) {
    std::vector<FrameHandle> out;
    for (const AnimationFrame& f : doc.animation().track()->frames)
        out.push_back(f.layers);
    return out;
}

}

TEST_F(FrameStoreTest, EveryFrameEditProgress) {
    Document doc(kCanvas, Qt::white);
    animation(doc);
    std::vector<std::pair<int, int>> told;
    ASSERT_TRUE(doc.reverseCanvas(true, [&told](int done, int total) {
        told.emplace_back(done, total);
        return true;
    }));
    ASSERT_EQ(told.size(), std::size_t(kFrames - 1));  // the frames away from the playhead
    EXPECT_EQ(told.front(), std::pair(1, kFrames - 1));
    EXPECT_EQ(told.back(), std::pair(kFrames - 1, kFrames - 1));
    ASSERT_TRUE(doc.goToFrame(kFrames - 1));
    EXPECT_EQ(doc.projection().pixelColor(kCanvas.width() - 5, 5).rgba(), frameColour(kFrames - 1).rgba());  // flipped
}

TEST_F(FrameStoreTest, EveryFrameCancelReverts) {
    Document doc(kCanvas, Qt::white);
    animation(doc);
    const std::vector<FrameHandle> before = handlesOf(doc);
    const int steps = doc.undoStack()->count();
    constexpr int kStopAt = 3;
    const EditResult<> rotated = doc.rotateCanvas(true, [](int done, int) { return done < kStopAt; });
    ASSERT_FALSE(rotated);
    EXPECT_EQ(rotated.error(), EditError::Cancelled);
    EXPECT_EQ(handlesOf(doc), before);  // every frame as it was, the same handles
    EXPECT_EQ(doc.undoStack()->count(), steps);
    EXPECT_EQ(doc.projection().pixelColor(5, 5).rgba(), frameColour(0).rgba());
}

TEST_F(FrameStoreTest, EveryFrameStaysInBudget) {
    constexpr int kLongFrames = 40;
    const std::int64_t frameBytes = 16 * std::int64_t(sizeof(Tile));  // kCanvas: 4 × 4 tiles
    const std::int64_t budget = 4 * frameBytes;
    // Kept whole besides the budget: the frames waiting to be packed, those the document keeps near the playhead, and the one
    // being edited.
    const std::int64_t slack = (4 + 2 * FrameStore::kNearFrames + 2) * frameBytes;
    Document doc(kCanvas, Qt::white);
    grainyAnimation(doc, kLongFrames);
    m_store->setBudget(budget);
    m_store->waitForWork();
    std::int64_t most = 0;
    ASSERT_TRUE(doc.reverseCanvas(false, [&](int, int) {
        most = std::max(most, m_store->wholeBytes());
        return true;
    }));
    EXPECT_LE(most, budget + slack);
    m_store->waitForWork();
    EXPECT_LE(m_store->wholeBytes(), budget + slack);
}

TEST_F(FrameStoreTest, ReadAheadHoldsWanted) {
    std::vector<FrameHandle> handles;
    for (unsigned i = 0; i < 3; ++i) {
        std::vector<LayerNode> nodes;
        nodes.push_back(paintedLayer(m_stack, 60 + i));
        handles.push_back(handleOf(std::move(nodes)));
    }
    m_store->setBudget(1);
    for (const FrameHandle& h : handles)
        m_store->letGo(h);
    FrameReadAhead ahead;
    ahead.want({handles[0], handles[2]});
    ahead.waitUntilRead();
    EXPECT_TRUE(handles[0]->inMemory());
    EXPECT_FALSE(handles[1]->inMemory());
    EXPECT_TRUE(handles[2]->inMemory());
    ahead.want({handles[2]});
    EXPECT_FALSE(handles[0]->inMemory());  // let go of: the store keeps nothing past its budget
    EXPECT_TRUE(handles[2]->inMemory());
}

TEST_F(FrameStoreTest, PlayReadsAhead) {
    Document doc(kCanvas, Qt::white);
    animation(doc);
    m_store->setBudget(1);
    m_store->waitForWork();
    doc.waitForReadAhead();
    ASSERT_FALSE(frameHandle(doc, kFrames - 1)->inMemory());  // past the frames near the playhead
    doc.setPlaying(true);
    doc.waitForReadAhead();
    for (int f = 1; f < kFrames; ++f)
        EXPECT_TRUE(frameHandle(doc, f)->inMemory()) << f;  // all within FrameReadAhead::kPlayAhead beats
    doc.setPlaying(false);
    doc.waitForReadAhead();
    EXPECT_FALSE(frameHandle(doc, kFrames - 1)->inMemory());
    EXPECT_TRUE(frameHandle(doc, 1)->inMemory());
}

TEST_F(FrameStoreTest, PreviewBeatGetsFrames) {
    Document doc(kCanvas, Qt::white);
    animation(doc);
    m_store->setBudget(1);
    m_store->waitForWork();
    doc.waitForReadAhead();
    ASSERT_FALSE(frameHandle(doc, kFrames - 1)->inMemory());
    ASSERT_TRUE(doc.scrubTo(kFrames - 1));  // as playback does when a beat's frames aren't read yet
    EXPECT_EQ(doc.beat(), 0);
    doc.waitForReadAhead();  // the read-ahead reads the shown beat's frames first; they take the previews' place
    EXPECT_EQ(doc.beat(), kFrames - 1);
    EXPECT_EQ(doc.shownBeat(), kFrames - 1);
    EXPECT_EQ(doc.displayImage().pixelColor(4, 4).rgba(), frameColour(kFrames - 1).rgba());
}

namespace {

std::uint32_t versionOf(const QByteArray& file) {
    constexpr int kVersionAt = 8;  // after the magic
    std::uint32_t v = 0;
    std::memcpy(&v, file.constData() + kVersionAt, sizeof v);
    return qFromLittleEndian(v);
}

QByteArray savedBytes(const DocumentContent& content) {
    QBuffer buffer;
    buffer.open(QIODevice::WriteOnly);
    EXPECT_TRUE(DoodleFormat().write(content, buffer, {}));
    return buffer.data();
}

DocumentContent opened(const QByteArray& bytes) {
    QBuffer buffer;
    buffer.setData(bytes);
    buffer.open(QIODevice::ReadOnly);
    auto read = DoodleFormat().read(buffer);
    EXPECT_TRUE(read);
    return read ? read.value().content : DocumentContent{};
}

// An animation of `frames` frames whose layers are pictures, as from a video (8-bit tiles); the playhead on the first.
void pictureAnimation(Document& doc, int frames, LayerStack& stack) {
    for (int f = 0; f < frames; ++f) {
        if (f > 0) {
            ASSERT_TRUE(doc.newFrame());
        }
        TiledImage* target = doc.paintTarget(doc.currentLayerId()).value();
        *target = pictureLayer(stack, 70 + unsigned(f)).pixels;
    }
    ASSERT_TRUE(doc.goToFrame(0));
}

TiledImage framePixels(const DocumentContent& content, int frame) {
    return content.state.animation.tracks.front().frames[static_cast<std::size_t>(frame)].layers->read()->front().pixels;
}

}

TEST_F(FrameStoreTest, PicturesUseSmallCodec) {
    const doodlebold::testing::EarlierTileCodecs earlier;  // an earlier version's files
    Document doc(kCanvas, Qt::white);
    pictureAnimation(doc, 3, m_stack);
    const QByteArray file = savedBytes(doc.content());
    EXPECT_EQ(versionOf(file), DoodleFormat::kEightBitVersion);
    const DocumentContent back = opened(file);
    doodlebold::testing::expectSavesSafely(back);  // version 24
    for (int f = 1; f < 3; ++f)
        EXPECT_TRUE(sameTiles(framePixels(back, f), framePixels(doc.content(), f))) << f;
}

TEST_F(FrameStoreTest, OnlyPicturesTakeNewVersion) {
    const doodlebold::testing::EarlierTileCodecs earlier;  // an earlier version's files
    Document drawn(kCanvas, Qt::white);
    grainyAnimation(drawn, 3);
    EXPECT_EQ(versionOf(savedBytes(drawn.content())), DoodleFormat::kAnimationVersion);
    Document picture(kCanvas, Qt::white);  // an ordinary picture made of 8-bit tiles, as one opened from a PNG
    *picture.paintTarget(picture.currentLayerId()).value() = pictureLayer(m_stack, 80).pixels;
    EXPECT_EQ(versionOf(savedBytes(picture.content())), DoodleFormat::kVersion);
}

TEST_F(FrameStoreTest, AwayFramesReadOnDemand) {
    Document doc(kCanvas, Qt::white);
    pictureAnimation(doc, 4, m_stack);
    const QString path = m_root.filePath(QStringLiteral("a.doodle"));
    ASSERT_TRUE(io::saveFile(doc.content(), path, DoodleFormat()));
    const auto loaded = io::loadFile(path);
    ASSERT_TRUE(loaded);
    const DocumentContent& content = loaded.value().content;
    const FrameHandle& away = content.state.animation.tracks.front().frames[3].layers;
    ASSERT_TRUE(away);
    EXPECT_FALSE(away->inMemory());  // still in the file
    EXPECT_TRUE(away->hasDrawing());
    EXPECT_TRUE(sameTiles(away->read()->front().pixels, framePixels(doc.content(), 3)));
    EXPECT_FALSE(away->damaged());
}

TEST_F(FrameStoreTest, SaveOverKeepsUndoFrames) {
    Document original(kCanvas, Qt::white);
    pictureAnimation(original, 4, m_stack);
    const QString path = m_root.filePath(QStringLiteral("b.doodle"));
    ASSERT_TRUE(io::saveFile(original.content(), path, DoodleFormat()));
    auto loaded = io::loadFile(path);
    ASSERT_TRUE(loaded);
    Document doc(std::move(loaded.value().content));
    ASSERT_TRUE(doc.deleteFrames({3}));  // only the undo step holds it now, never read
    ASSERT_TRUE(io::saveFile(doc.content(), path, DoodleFormat()));  // over the file it waits in
    ASSERT_TRUE(doc.undo());
    const FrameHandle& back = doc.animation().track()->frames[3].layers;
    ASSERT_TRUE(back);
    EXPECT_TRUE(sameTiles(back->read()->front().pixels, framePixels(original.content(), 3)));
    EXPECT_FALSE(back->damaged());
}

// The same, with the file opened by a name in other letter case: on Windows that is the same file, so the save over it must still
// read in the frames only the undo steps hold before replacing it.
TEST_F(FrameStoreTest, SaveOverOtherCaseKeepsUndo) {
    Document original(kCanvas, Qt::white);
    pictureAnimation(original, 4, m_stack);
    const QString path = m_root.filePath(QStringLiteral("case.doodle"));
    const QString otherCase = m_root.filePath(QStringLiteral("CASE.DOODLE"));
    ASSERT_TRUE(io::saveFile(original.content(), path, DoodleFormat()));
    if (!QFileInfo::exists(otherCase))
        GTEST_SKIP() << "file names differ by letter case here";
    auto loaded = io::loadFile(otherCase);
    ASSERT_TRUE(loaded);
    Document doc(std::move(loaded.value().content));
    ASSERT_TRUE(doc.deleteFrames({3}));  // only the undo step holds it now, never read
    ASSERT_TRUE(io::saveFile(doc.content(), path, DoodleFormat()));  // over the file it waits in, by its other name
    ASSERT_TRUE(doc.undo());
    const FrameHandle& back = doc.animation().track()->frames[3].layers;
    ASSERT_TRUE(back);
    EXPECT_TRUE(sameTiles(back->read()->front().pixels, framePixels(original.content(), 3)));
    EXPECT_FALSE(back->damaged());
}

// A Save while a stroke paints reads the frames waiting in the file, on the thread that will end the stroke: it mustn't wait for
// the store's writer, which waits for that stroke's end.
TEST_F(FrameStoreTest, SaveNeverWaitsForStroke) {
    constexpr auto kHangsAfter = std::chrono::seconds(20);  // a save of these few small frames takes milliseconds
    Document original(kCanvas, Qt::white);
    pictureAnimation(original, kFrames, m_stack);  // more frames waiting than FrameStore::kJobsAhead
    const QString path = m_root.filePath(QStringLiteral("stroke.doodle"));
    ASSERT_TRUE(io::saveFile(original.content(), path, DoodleFormat()));
    auto loaded = io::loadFile(path);
    ASSERT_TRUE(loaded);
    const DocumentContent content = loaded.value().content;
    std::promise<bool> saved;
    std::future<bool> result = saved.get_future();
    std::atomic<bool> strokeEnded{false};  // by the painter, or by the test to free a save that waited
    std::thread painter([&] {
        strokes_painting::began();
        saved.set_value(bool(io::saveFile(content, path, DoodleFormat())));
        if (!strokeEnded.exchange(true))
            strokes_painting::ended();
    });
    const bool finished = result.wait_for(kHangsAfter) == std::future_status::ready;
    if (!finished && !strokeEnded.exchange(true))
        strokes_painting::ended();
    painter.join();
    ASSERT_TRUE(finished) << "the save waited for the stroke's end";
    EXPECT_TRUE(result.get());
}

TEST_F(FrameStoreTest, ChangedFileDamagesFrame) {
    Document doc(kCanvas, Qt::white);
    pictureAnimation(doc, 4, m_stack);
    const QString path = m_root.filePath(QStringLiteral("c.doodle"));
    ASSERT_TRUE(io::saveFile(doc.content(), path, DoodleFormat()));
    const auto loaded = io::loadFile(path);
    ASSERT_TRUE(loaded);
    QFile changed(path);
    ASSERT_TRUE(changed.open(QIODevice::WriteOnly | QIODevice::Truncate));  // another program writes over it
    changed.write("not the canvas any more");
    changed.close();
    const FrameHandle& away = loaded.value().content.state.animation.tracks.front().frames[3].layers;
    (void)away->read();
    EXPECT_TRUE(away->damaged());
}

namespace {

constexpr int kPictures = 6;

// A video's picture as the cache gives it: canvas-sized, a colour of its own.
QImage videoPicture(int index) {
    QImage picture(kCanvas, QImage::Format_RGBA8888_Premultiplied);
    picture.fill(QColor::fromHsv(index * 50, 220, 220));
    return picture;
}

animation_ops::PictureTrack pictureTrack() {
    animation_ops::PictureTrack spec;
    spec.name = QStringLiteral("walk");
    spec.pictureName = QStringLiteral("walk.mp4");
    spec.pictures = kPictures;
    spec.opacity = 40;
    return spec;
}

}

TEST_F(FrameStoreTest, AddVideoMakesRasterFrames) {
    Document doc(kCanvas, Qt::white);
    paint(doc, QRect(0, 0, 10, 10), Qt::red);
    const auto added = doc.addPictureTrack(pictureTrack(), videoPicture);
    ASSERT_TRUE(added);
    const Animation& a = doc.animation();
    ASSERT_EQ(a.trackCount(), 2);
    const AnimationTrack& video = a.tracks.front();  // under the drawings
    EXPECT_EQ(video.name, QStringLiteral("walk"));
    EXPECT_TRUE(video.isDrawn());
    ASSERT_EQ(video.frameCount(), kPictures);
    EXPECT_EQ(a.currentTrack, 1);  // the drawings stay current
    const FrameNodes& layers = *video.frames[3].layers->read();
    ASSERT_EQ(layers.size(), 1u);  // the picture alone: a layer to draw on is added where one is drawn
    EXPECT_EQ(layers[0].props.kind, LayerKind::Raster);
    EXPECT_EQ(layers[0].props.name, QStringLiteral("walk.mp4 · 4"));
    EXPECT_EQ(layers[0].props.opacity, 40);
    EXPECT_EQ(QColor::fromRgba64(layers[0].pixels.pixel(5, 5)[0], layers[0].pixels.pixel(5, 5)[1], layers[0].pixels.pixel(5, 5)[2]).rgb(),
              videoPicture(3).pixelColor(5, 5).rgb());
    EXPECT_EQ(video.frames[3].current, layers[0].props.id);
    m_store->waitForWork();
    EXPECT_TRUE(video.frames[kPictures - 1].layers->previewImage().width() > 0);  // in the store, packed and previewed
    ASSERT_TRUE(doc.undo());
    EXPECT_TRUE(doc.animation().tracks.empty());  // a picture again, as before
}

TEST_F(FrameStoreTest, AddVideoSoundAndCancel) {
    Document doc(kCanvas, Qt::white);
    animation_ops::PictureTrack spec = pictureTrack();
    SoundClip clip;
    clip.name = QStringLiteral("walk.wav");
    clip.data = std::make_shared<const QByteArray>(QByteArray(16, '\0'));
    clip.seconds = 1.0;
    spec.sound = clip;
    const int steps = doc.undoStack()->count();
    constexpr int kStopAt = 2;
    const auto stopped = doc.addPictureTrack(spec, videoPicture, [](int done, int) { return done < kStopAt; });
    ASSERT_FALSE(stopped);
    EXPECT_EQ(stopped.error(), EditError::Cancelled);
    EXPECT_TRUE(doc.animation().tracks.empty());  // as it was: a picture
    EXPECT_EQ(doc.undoStack()->count(), steps);
    ASSERT_TRUE(doc.addPictureTrack(spec, videoPicture));
    EXPECT_EQ(doc.undoStack()->count(), steps + 1);  // the track and its sound, one step
    ASSERT_EQ(doc.animation().sounds.size(), 1u);
    EXPECT_EQ(doc.animation().sounds.front().name, QStringLiteral("walk.wav"));
}

// A frame's file moved away while the frame waits in it, then deleted. Where the file is held open (DoodleFormat::kHoldsSavedFiles)
// the frame reads whole all the same. Where it isn't (Windows) the frame shows without its pixels meanwhile, and comes whole once
// the file is there again (the failed read isn't kept).
TEST_F(FrameStoreTest, MovedFileStillReads) {
    Document doc(kCanvas, Qt::white);
    pictureAnimation(doc, 4, m_stack);
    const QString path = m_root.filePath(QStringLiteral("d.doodle"));
    ASSERT_TRUE(io::saveFile(doc.content(), path, DoodleFormat()));
    const auto loaded = io::loadFile(path);
    ASSERT_TRUE(loaded);
    const FrameHandle& away = loaded.value().content.state.animation.tracks.front().frames[3].layers;
    const QString aside = path + QStringLiteral(".aside");
    ASSERT_TRUE(QFile::rename(path, aside));
    if constexpr (DoodleFormat::kHoldsSavedFiles) {
        EXPECT_TRUE(sameTiles(away->read()->front().pixels, framePixels(doc.content(), 3)));
        EXPECT_FALSE(away->damaged());
        ASSERT_TRUE(QFile::remove(aside));
        m_store->letGo(away);
        ASSERT_FALSE(away->inMemory());
        EXPECT_TRUE(sameTiles(away->read()->front().pixels, framePixels(doc.content(), 3)));  // from the held file, deleted
        EXPECT_FALSE(away->damaged());
    } else {
        EXPECT_TRUE(away->read()->front().pixels.isEmpty());
        EXPECT_TRUE(away->damaged());
        ASSERT_TRUE(QFile::rename(aside, path));
        EXPECT_TRUE(sameTiles(away->read()->front().pixels, framePixels(doc.content(), 3)));
        EXPECT_FALSE(away->damaged());
    }
}

namespace {

// Whether two frames' layers are the same, their pixels compared by value: settings, masks, text, tiles, at any depth.
bool sameFrame(const FrameNodes& a, const FrameNodes& b) {
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (!(a[i].props == b[i].props) || !sameTiles(a[i].pixels, b[i].pixels) || a[i].mask != b[i].mask || a[i].text != b[i].text ||
            !sameFrame(a[i].children, b[i].children))
            return false;
    return true;
}

// Every frame's layers as they are now, copies by value (FrameNodes share tiles, which no edit writes into).
std::vector<FrameNodes> framesOf(const Document& doc) {
    std::vector<FrameNodes> out;
    for (const AnimationFrame& f : doc.animation().track()->frames)
        out.push_back(f.layers ? *f.layers->read() : FrameNodes{});
    return out;
}

}

// Saving makes the file each frame's copy (storage item 1): let go of, a frame comes back from the file exactly as it was, with
// a layer mask, a masked folder, a text layer and an empty layer.
TEST_F(FrameStoreTest, SavedFrameReadsExactly) {
    Document doc(kCanvas, Qt::white);
    animation(doc);
    constexpr int kRich = kFrames - 1;  // past the frames the document keeps in memory near the playhead
    ASSERT_TRUE(doc.goToFrame(kRich));
    ASSERT_TRUE(doc.addLayerMask(doc.currentLayerId()));
    ASSERT_TRUE(doc.addLayer());  // empty
    const auto folder = doc.addFolder();
    ASSERT_TRUE(folder);
    ASSERT_TRUE(doc.addLayerMask(folder.value()));
    TextContent text;
    text.insert(0, QStringLiteral("Hi"), TextStyle{QStringLiteral("DejaVu Sans"), 20.0, false, false, Qt::black});
    ASSERT_TRUE(doc.addTextLayer(text));
    ASSERT_TRUE(doc.goToFrame(0));  // that frame into its handle
    const std::vector<FrameNodes> before = framesOf(doc);
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(doc.content(), m_root.filePath(QStringLiteral("saved.doodle"))));
    const std::vector<AnimationFrame>& frames = doc.animation().track()->frames;
    for (std::size_t f = 0; f < frames.size(); ++f) {
        const FrameHandle& h = frames[f].layers;
        if (!h)
            continue;  // the frame at the playhead: in the stack
        EXPECT_TRUE(h->inFile()) << f;
        m_store->letGo(h);
        if (f > std::size_t(FrameStore::kNearFrames))  // the near ones stay held by the document
            EXPECT_FALSE(h->inMemory()) << f;
        EXPECT_TRUE(sameFrame(*h->read(), before[f])) << f;
        EXPECT_FALSE(h->damaged()) << f;
    }
}

// After a save the store keeps none of the frames saved but the one at the playhead, written from the stack, whose handle keeps its
// packed copy until the playhead moves on and the canvas is saved again.
TEST_F(FrameStoreTest, SaveKeepsOnlyChanged) {
    Document doc(kCanvas, Qt::white);
    ASSERT_TRUE(doc.addPictureTrack(pictureTrack(), videoPicture));  // its frames made in one undo step
    m_store->waitForWork();
    const std::int64_t allFrames = m_store->diskBytes();
    ASSERT_GT(allFrames, 0);  // pictures go to disk as soon as they are packed
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(doc.content(), m_root.filePath(QStringLiteral("saved.doodle"))));
    m_store->waitForWork();
    // The playhead's frame at most: under two frames' share, as the pictures' flat colours pack to sizes a little apart (from
    // above, the frame at the playhead took 880 bytes where the six took 850 on average).
    EXPECT_LT(m_store->diskBytes(), 2 * allFrames / kPictures);
    for (const AnimationFrame& f : doc.animation().tracks.front().frames)
        if (f.layers)
            EXPECT_TRUE(f.layers->inFile());
    ASSERT_TRUE(doc.reverseCanvas(true));  // every frame changed since the save
    m_store->waitForWork();
    EXPECT_GT(m_store->diskBytes(), 0);
    EXPECT_FALSE(doc.animation().tracks.front().frames[kPictures - 1].layers->inFile());
}

// Saved twice over the same file, a frame only an undo step holds (deleted between the saves) still comes back whole.
TEST_F(FrameStoreTest, UndoOnlyFrameSurvives) {
    Document doc(kCanvas, Qt::white);
    pictureAnimation(doc, 4, m_stack);
    const TiledImage original = framePixels(doc.content(), 3);
    const QString path = m_root.filePath(QStringLiteral("twice.doodle"));
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(doc.content(), path));
    const FrameHandle deleted = frameHandle(doc, 3);
    ASSERT_TRUE(doc.deleteFrames({3}));
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(doc.content(), path));  // the frame isn't in it
    m_store->letGo(deleted);
    ASSERT_TRUE(doc.undo());
    const FrameHandle& back = frameHandle(doc, 3);
    ASSERT_TRUE(back);
    EXPECT_TRUE(sameTiles(back->read()->front().pixels, original));
    EXPECT_FALSE(back->damaged());
}

// After a save over its file, a frame only an undo step holds, one of a few, is read into the store, so the replaced file can go;
// most of a file's frames keep it (kCopyOutShare), as an edit of every frame's undo step does.
TEST_F(FrameStoreTest, FewUndoFramesFreeOldFile) {
    Document doc(kCanvas, Qt::white);
    pictureAnimation(doc, kFrames, m_stack);
    const int last = kFrames - 1;
    const TiledImage original = framePixels(doc.content(), last);
    const QString path = m_root.filePath(QStringLiteral("few.doodle"));
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(doc.content(), path));
    const FrameHandle deleted = frameHandle(doc, last);
    ASSERT_TRUE(doc.deleteFrames({last}));
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(doc.content(), path));
    EXPECT_FALSE(deleted->inFile());  // one of the file's frames: into the store
    m_store->letGo(deleted);
    EXPECT_TRUE(sameTiles(deleted->read()->front().pixels, original));
    ASSERT_TRUE(doc.reverseCanvas(true));  // every frame's undo step reads from the file
    ASSERT_TRUE(doc.undo());
    const FrameHandle flippedFrom = frameHandle(doc, 3);
    ASSERT_TRUE(doc.redo());
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(doc.content(), path));
    if constexpr (DoodleFormat::kHoldsSavedFiles)
        EXPECT_TRUE(flippedFrom->inFile());  // most of the file's frames: the file is kept (elsewhere all are read in first)
}

// A saved file changed in place by another program: its frames are damaged, and saving refuses them rather than write them blank.
TEST_F(FrameStoreTest, EditedFileRefusesSave) {
    Document doc(kCanvas, Qt::white);
    pictureAnimation(doc, 4, m_stack);
    const QString path = m_root.filePath(QStringLiteral("changed.doodle"));
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(doc.content(), path));
    const FrameHandle& h = frameHandle(doc, 3);  // past the frames kept near the playhead
    m_store->letGo(h);
    QStringList told;
    QObject::connect(m_store.get(), &FrameStore::savedFileUnreadable, [&told](const QString& file) { told << file; });
    QFile changed(path);
    ASSERT_TRUE(changed.open(QIODevice::WriteOnly | QIODevice::Truncate));
    changed.write("not the canvas any more");
    changed.close();
    (void)h->read();
    EXPECT_TRUE(h->damaged());
    (void)h->read();  // tried again: still unreadable, not told again
    EXPECT_EQ(told, QStringList{QFileInfo(path).absoluteFilePath()});  // once, naming the file
    EXPECT_FALSE(DoodleFormat::saveKeepingFrames(doc.content(), m_root.filePath(QStringLiteral("elsewhere.doodle"))));
}

// An export or a recovery copy (io::saveFile) isn't the canvas's file: its frames don't take it as their copy.
TEST_F(FrameStoreTest, OnlySavingSetsTheSource) {
    Document doc(kCanvas, Qt::white);
    pictureAnimation(doc, 4, m_stack);
    ASSERT_TRUE(io::saveFile(doc.content(), m_root.filePath(QStringLiteral("copy.doodle")), DoodleFormat()));
    EXPECT_FALSE(frameHandle(doc, 2)->inFile());
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(doc.content(), m_root.filePath(QStringLiteral("canvas.doodle"))));
    EXPECT_TRUE(frameHandle(doc, 2)->inFile());
}

namespace {

// A saved canvas of kFrames pictures with one frame changed since the save (frame 5, past the frames kept near the playhead), and
// a recovery copy of it.
struct SavedThenChanged {
    QString saved;
    QString copy;
    int changed = 5;
};

void saveThenChange(Document& doc, LayerStack& stack, const QTemporaryDir& root, SavedThenChanged& out) {
    pictureAnimation(doc, kFrames, stack);
    out.saved = root.filePath(QStringLiteral("saved.doodle"));
    out.copy = root.filePath(QStringLiteral("copy.doodle"));
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(doc.content(), out.saved));
    ASSERT_TRUE(doc.goToFrame(out.changed));
    paint(doc, QRect(0, 0, 30, 30), Qt::red);
    ASSERT_TRUE(doc.goToFrame(0));
    ASSERT_TRUE(DoodleFormat::writeRecoveryCopy(doc.content(), out.copy));
}

}

// The file a canvas was saved to, deleted (where saved files are held open, so the frames still read) or written over while the
// canvas is open: a recovery copy can't point into it, so it writes those frames whole, and its read-back, which opens the files a
// copy points into by their path, passes; the copy restores every frame.
TEST_F(FrameStoreTest, RecoveryAfterSavedFileGoes) {
    for (const bool deleted : {true, false}) {
        if (deleted && !DoodleFormat::kHoldsSavedFiles)
            continue;
        SCOPED_TRACE(deleted ? "deleted" : "written over");
        Document doc(kCanvas, Qt::white);
        pictureAnimation(doc, kFrames, m_stack);
        const QString saved = m_root.filePath(deleted ? QStringLiteral("gone.doodle") : QStringLiteral("over.doodle"));
        ASSERT_TRUE(DoodleFormat::saveKeepingFrames(doc.content(), saved));
        if (deleted) {
            ASSERT_TRUE(QFile::remove(saved));
        } else {
            const Document other(kCanvas, Qt::black);
            ASSERT_TRUE(io::saveFile(other.content(), saved, DoodleFormat()));
        }
        const std::vector<FrameNodes> before = framesOf(doc);
        const QString copy = m_root.filePath(deleted ? QStringLiteral("gone-copy.doodle") : QStringLiteral("over-copy.doodle"));
        const auto written = DoodleFormat::writeRecoveryCopy(doc.content(), copy);
        ASSERT_TRUE(written) << qPrintable(written.error().describe());
        const auto loaded = DoodleFormat::loadRecoveryCopy(copy);
        ASSERT_TRUE(loaded) << qPrintable(loaded.error().describe());
        EXPECT_TRUE(loaded.value().notes.isEmpty());
        const std::vector<AnimationFrame>& frames = loaded.value().content.state.animation.tracks.front().frames;
        for (std::size_t f = 1; f < frames.size(); ++f)
            EXPECT_TRUE(frames[f].layers && sameFrame(*frames[f].layers->read(), before[f])) << f;
    }
}

// A recovery copy holds only the frames changed since the save (storage item 2): the others are references into the saved file,
// and come back from it exactly.
TEST_F(FrameStoreTest, RecoveryPointsIntoSave) {
    Document doc(kCanvas, Qt::white);
    SavedThenChanged files;
    saveThenChange(doc, m_stack, m_root, files);
    EXPECT_LT(QFileInfo(files.copy).size(), QFileInfo(files.saved).size() / 2);  // the playhead's frame and the changed one
    const std::vector<FrameNodes> before = framesOf(doc);
    const auto loaded = DoodleFormat::loadRecoveryCopy(files.copy);
    ASSERT_TRUE(loaded) << qPrintable(loaded.error().describe());
    EXPECT_TRUE(loaded.value().notes.isEmpty());
    const std::vector<AnimationFrame>& frames = loaded.value().content.state.animation.tracks.front().frames;
    for (std::size_t f = 1; f < frames.size(); ++f) {
        ASSERT_TRUE(frames[f].layers) << f;
        EXPECT_TRUE(sameFrame(*frames[f].layers->read(), before[f])) << f;
        EXPECT_FALSE(frames[f].layers->damaged()) << f;
    }
    EXPECT_TRUE(frames[1].layers->fileRef());  // unchanged: from the saved file
}

// A recovery copy whose saved file is gone since: the frames it pointed at come back blank, the notes name the file and how many,
// and the restored canvas saves.
TEST_F(FrameStoreTest, RecoveryWithoutSaveIsBlank) {
    Document doc(kCanvas, Qt::white);
    SavedThenChanged files;
    saveThenChange(doc, m_stack, m_root, files);
    const std::vector<FrameNodes> before = framesOf(doc);
    ASSERT_TRUE(QFile::remove(files.saved));
    const auto loaded = DoodleFormat::loadRecoveryCopy(files.copy);
    ASSERT_TRUE(loaded) << qPrintable(loaded.error().describe());
    ASSERT_EQ(loaded.value().notes.size(), 1);
    EXPECT_TRUE(loaded.value().notes.front().contains(QDir::toNativeSeparators(QFileInfo(files.saved).absoluteFilePath())));
    EXPECT_TRUE(loaded.value().notes.front().contains(QString::number(kFrames - 2)));  // all but the playhead's and the changed
    const std::vector<AnimationFrame>& frames = loaded.value().content.state.animation.tracks.front().frames;
    EXPECT_TRUE(sameFrame(*frames[std::size_t(files.changed)].layers->read(), before[std::size_t(files.changed)]));
    EXPECT_FALSE(frames[1].layers->hasDrawing());
    Document restored(loaded.value().content);
    EXPECT_TRUE(DoodleFormat::saveKeepingFrames(restored.content(), m_root.filePath(QStringLiteral("restored.doodle"))));
}

// Only a recovery copy may point into other files: opened as an ordinary file, one with references is refused.
TEST_F(FrameStoreTest, OpenRefusesReferences) {
    Document doc(kCanvas, Qt::white);
    SavedThenChanged files;
    saveThenChange(doc, m_stack, m_root, files);
    const auto opened = io::loadFile(files.copy);
    ASSERT_FALSE(opened);
    EXPECT_EQ(opened.error().kind, FileError::Kind::Corrupt);
}

namespace {

// Writes a recovery copy after `change` and checks every frame comes back from it whole, without notes: frames whose saved file
// isn't at its path as it was are written whole, not pointed at.
void expectWholeCopy(Document& doc, const QString& copy) {
    ASSERT_TRUE(DoodleFormat::writeRecoveryCopy(doc.content(), copy));
    const std::vector<FrameNodes> before = framesOf(doc);
    const auto loaded = DoodleFormat::loadRecoveryCopy(copy);
    ASSERT_TRUE(loaded) << qPrintable(loaded.error().describe());
    EXPECT_TRUE(loaded.value().notes.isEmpty());
    const std::vector<AnimationFrame>& frames = loaded.value().content.state.animation.tracks.front().frames;
    const std::vector<AnimationFrame>& own = doc.animation().track()->frames;
    ASSERT_EQ(frames.size(), own.size());
    for (std::size_t f = 0; f < frames.size(); ++f)
        if (own[f].layers)  // not the frame at the playhead (an undo goes to the frame it changes), which is in the stack
            EXPECT_TRUE(frames[f].layers && sameFrame(*frames[f].layers->read(), before[f])) << f;
}

}

// The held file isn't the one at its path any more: saved over (an undone frame points into the old version), moved, or deleted.
// A recovery copy then writes those frames whole.
TEST_F(FrameStoreTest, RecoveryWritesMovedWhole) {
    const QString copy = m_root.filePath(QStringLiteral("whole.doodle"));
    {  // saved, a frame changed, saved over, the change undone: that frame points into the replaced file
        Document doc(kCanvas, Qt::white);
        SavedThenChanged files;
        saveThenChange(doc, m_stack, m_root, files);
        ASSERT_TRUE(DoodleFormat::saveKeepingFrames(doc.content(), files.saved));
        ASSERT_TRUE(doc.undo());
        (void)doc.goToFrame(0);  // the undone frame back into its handle, which points into the replaced file
        ASSERT_TRUE(frameHandle(doc, files.changed));
        expectWholeCopy(doc, copy);
    }
    {  // moved
        Document doc(kCanvas, Qt::white);
        SavedThenChanged files;
        saveThenChange(doc, m_stack, m_root, files);
        ASSERT_TRUE(QFile::rename(files.saved, files.saved + QStringLiteral(".moved")));
        if constexpr (DoodleFormat::kHoldsSavedFiles)
            expectWholeCopy(doc, copy);
    }
    {  // deleted
        Document doc(kCanvas, Qt::white);
        SavedThenChanged files;
        saveThenChange(doc, m_stack, m_root, files);
        ASSERT_TRUE(QFile::remove(files.saved));
        if constexpr (DoodleFormat::kHoldsSavedFiles)
            expectWholeCopy(doc, copy);
    }
}

namespace {

using io::ByteReader;
using io::ByteWriter;
using io::ByteOrder;

// An animation whose frames repeat each other's tiles, pictures that pack to a few KB a tile: kFrames frames, then the first
// three duplicated.
void repeatingAnimation(Document& doc, LayerStack& stack) {
    pictureAnimation(doc, kFrames, stack);
    ASSERT_TRUE(doc.duplicateFrames({0, 1, 2}));
    ASSERT_TRUE(doc.goToFrame(0));
}

FileResult<LoadedDocument> readBytes(const QByteArray& bytes) {
    QBuffer buffer;
    buffer.setData(bytes);
    buffer.open(QIODevice::ReadOnly);
    return DoodleFormat().read(buffer);
}

// The file with the `which`-th SameAs blob (from 0) changed by `change` (its 13 bytes, and where it is in the file), each chunk
// written again with its CRC made right: only the reference is wrong.
QByteArray withSameAs(const QByteArray& file, int which, const std::function<void(QByteArray& blob, qint64 at)>& change) {
    constexpr qsizetype kHead = 12;
    constexpr qsizetype kChunkHead = 12;
    constexpr qsizetype kSameAs = 13;
    QBuffer in;
    in.setData(file);
    in.open(QIODevice::ReadOnly);
    QBuffer out;
    out.open(QIODevice::WriteOnly);
    out.write(in.read(kHead));
    int seen = 0;
    for (auto chunk = doodle_file::readChunk(in); chunk; chunk = doodle_file::readChunk(in)) {
        QByteArray payload = chunk.value().payload;
        const qint64 payloadAt = out.pos() + kChunkHead;
        if (chunk.value().is("LAYR")) {
            ByteReader r(payload, ByteOrder::Little);
            r.u32();
            const std::uint32_t count = r.u32();
            for (std::uint32_t i = 0; i < count; ++i) {
                r.i32();
                r.i32();
                const std::uint32_t length = r.u32();
                const qsizetype blobAt = qsizetype(payload.size()) - qsizetype(r.remaining());
                r.span(length);
                if (length == std::uint32_t(kSameAs) && std::uint8_t(payload.at(blobAt)) == 3 && seen++ == which) {
                    QByteArray blob = payload.mid(blobAt, kSameAs);
                    change(blob, payloadAt + blobAt);
                    payload.replace(blobAt, kSameAs, blob);
                }
            }
        }
        EXPECT_TRUE(doodle_file::writeChunk(out, chunk.value().type.data(), payload));
        if (chunk.value().is("END "))
            break;
    }
    return out.data();
}

void pointAt(QByteArray& blob, qint64 at, std::uint32_t length) {
    ByteWriter w(ByteOrder::Little);
    w.u8(3);
    w.u64(std::uint64_t(at));
    w.u32(length);
    blob = w.take();
}

std::uint32_t lengthOf(const QByteArray& blob) {
    ByteReader r(blob, ByteOrder::Little);
    r.span(9);  // the codec byte and the place
    return r.u32();
}

qint64 targetOf(const QByteArray& blob) {
    return qint64(ByteReader(blob.mid(1), ByteOrder::Little).u64());
}

}

// Storage item 3: an animation's repeated tiles are written once (version 25), and read back the same whether the file is read
// whole or its frames on demand.
TEST_F(FrameStoreTest, RepeatedTilesStoredOnce) {
    const doodlebold::testing::EarlierTileCodecs earlier;  // an earlier version's files
    Document doc(kCanvas, Qt::white);
    repeatingAnimation(doc, m_stack);
    const std::vector<FrameNodes> before = framesOf(doc);
    const QByteArray bytes = savedBytes(doc.content());
    EXPECT_EQ(std::uint8_t(bytes[8]), DoodleFormat::kSharedTilesVersion);
    EXPECT_FALSE(withSameAs(bytes, 0, [](QByteArray&, qint64) {}).isEmpty());  // it has SameAs blobs
    const auto whole = readBytes(bytes);  // read whole: not a file on disk
    ASSERT_TRUE(whole) << qPrintable(whole.error().describe());
    const QString path = m_root.filePath(QStringLiteral("repeated.doodle"));
    ASSERT_TRUE(io::saveFile(doc.content(), path, DoodleFormat()));
    const auto onDemand = io::loadFile(path);
    ASSERT_TRUE(onDemand) << qPrintable(onDemand.error().describe());
    doodlebold::testing::expectSavesSafely(whole.value().content);  // version 25, read whole
    doodlebold::testing::expectSavesSafely(onDemand.value().content);  // and on demand
    const std::vector<AnimationFrame>& a = whole.value().content.state.animation.tracks.front().frames;
    const std::vector<AnimationFrame>& b = onDemand.value().content.state.animation.tracks.front().frames;
    ASSERT_EQ(a.size(), before.size());
    ASSERT_EQ(b.size(), before.size());
    for (std::size_t f = 1; f < before.size(); ++f) {
        ASSERT_TRUE(a[f].layers && b[f].layers) << f;
        EXPECT_FALSE(b[f].layers->inMemory() && f > std::size_t(FrameStore::kNearFrames)) << f;
        EXPECT_TRUE(sameFrame(*a[f].layers->read(), before[f])) << f;
        EXPECT_TRUE(sameFrame(*b[f].layers->read(), before[f])) << f;
    }
}

// A canvas without a repeated tile keeps the version it had: 0.1.4 opens it. So does one whose only repeats are flat fills (a
// background on every frame), which pack too small to be worth a SameAs (kLeastSharedSaving).
TEST_F(FrameStoreTest, NoRepeatsKeepsVersion) {
    const doodlebold::testing::EarlierTileCodecs earlier;  // an earlier version's files
    Document doc(kCanvas, Qt::white);
    animation(doc);
    EXPECT_EQ(std::uint8_t(savedBytes(doc.content())[8]), DoodleFormat::kAnimationVersion);
    Document filled(kCanvas, Qt::white);
    ASSERT_TRUE(filled.fillLayer(filled.currentLayerId(), QColor(210, 190, 160)));
    ASSERT_TRUE(filled.duplicateFrames({0}));
    ASSERT_TRUE(filled.duplicateFrames({0}));
    EXPECT_EQ(std::uint8_t(savedBytes(filled.content())[8]), DoodleFormat::kAnimationVersion);
}

// A SameAs is untrusted: out of the file, at itself, ahead of itself, at another SameAs, with a wrong length, or in a file whose
// version has none, the file is refused as damaged.
TEST_F(FrameStoreTest, AHostileSameAsRefusesTheFile) {
    Document doc(kCanvas, Qt::white);
    repeatingAnimation(doc, m_stack);
    const QByteArray bytes = savedBytes(doc.content());
    ASSERT_TRUE(readBytes(bytes));
    // Read whole, the file is refused. Opened from disk, its frames wait in it and are read on demand: the frame with the bad
    // SameAs (or the file, if the bad one is in what is read at once) is damaged when read.
    const auto refused = [this](const QByteArray& file, const char* what) {
        const auto read = readBytes(file);
        ASSERT_FALSE(read) << what;
        EXPECT_EQ(read.error().kind, FileError::Kind::Corrupt) << what;
        const QString path = m_root.filePath(QStringLiteral("hostile.doodle"));
        QFile out(path);
        ASSERT_TRUE(out.open(QIODevice::WriteOnly | QIODevice::Truncate));
        out.write(file);
        out.close();
        const auto opened = io::loadFile(path);
        if (!opened) {
            EXPECT_EQ(opened.error().kind, FileError::Kind::Corrupt) << what;
            return;
        }
        bool damaged = false;
        for (const AnimationTrack& t : opened.value().content.state.animation.tracks)
            for (const AnimationFrame& f : t.frames)
                if (f.layers) {
                    (void)f.layers->read();
                    damaged = damaged || f.layers->damaged();
                }
        EXPECT_TRUE(damaged) << what << " (read on demand)";
    };
    refused(withSameAs(bytes, 0, [&](QByteArray& b, qint64) { pointAt(b, qint64(bytes.size()) + 100, lengthOf(b)); }), "out of range");
    refused(withSameAs(bytes, 0, [](QByteArray& b, qint64 at) { pointAt(b, at, lengthOf(b)); }), "at itself");
    refused(withSameAs(bytes, 0, [&](QByteArray& b, qint64 at) { pointAt(b, at + 13, 13); }), "ahead of itself");
    qint64 firstAt = -1;
    (void)withSameAs(bytes, 0, [&](QByteArray&, qint64 at) { firstAt = at; });
    refused(withSameAs(bytes, 1, [&](QByteArray& b, qint64) { pointAt(b, firstAt, 13); }), "at another SameAs");
    refused(withSameAs(bytes, 0, [](QByteArray& b, qint64) { pointAt(b, targetOf(b), lengthOf(b) + 1); }), "a wrong length");
    QByteArray older = bytes;
    older[8] = char(DoodleFormat::kEightBitVersion);
    refused(older, "a version without SameAs");
}

namespace {

QByteArray fileBytes(const QString& path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

void writeFile(const QString& path, const QByteArray& bytes) {
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write(bytes);
}

// The file with a byte of its last layer chunk's payload changed (a frame's: the stack's are written first), its CRC left as it
// was: damaged.
QByteArray withLastLayerDamaged(const QByteArray& file) {
    constexpr qsizetype kHead = 12, kChunkHead = 12;
    QBuffer in;
    in.setData(file);
    in.open(QIODevice::ReadOnly);
    in.seek(kHead);
    qint64 lastPayload = -1;
    for (qint64 at = in.pos(); auto chunk = doodle_file::readChunk(in); at = in.pos()) {
        if (chunk.value().is("LAYR") && chunk.value().payload.size() > 0)
            lastPayload = at + kChunkHead;
        if (chunk.value().is("END "))
            break;
    }
    QByteArray damaged = file;
    if (lastPayload >= 0)
        damaged[lastPayload + qsizetype(sizeof(std::uint32_t))] = char(damaged[lastPayload + qsizetype(sizeof(std::uint32_t))] ^ 1);
    return damaged;
}

// The pixels of every frame of a document's first track, read whole from a saved file.
std::vector<FrameNodes> framesIn(const QByteArray& file) {
    const auto read = readBytes(file);
    EXPECT_TRUE(read) << (read ? "" : qPrintable(read.error().describe()));
    std::vector<FrameNodes> out;
    if (read)
        for (const AnimationFrame& f : read.value().content.state.animation.tracks.front().frames)
            out.push_back(f.layers ? *f.layers->read() : FrameNodes{});
    return out;
}

}

// Saving over its file copies the frames unchanged since (fast save): those waiting in the file aren't read, nor packed again, and
// the file reads back as a fresh save of the same canvas does, tile for tile, with frames changed, unchanged, held in memory and
// duplicated, and SameAs pointing into copied frames and into the stack's layers (the playhead's frame, packed afresh).
TEST_F(FrameStoreTest, FastSaveMatchesFresh) {
    Document made(kCanvas, Qt::white);
    repeatingAnimation(made, m_stack);  // pictures, the first three duplicated after them: their tiles point at the first three's
    ASSERT_TRUE(made.goToFrame(2));
    paint(made, QRect(0, 0, 30, 30), Qt::red);  // a painted tile among a picture's
    ASSERT_TRUE(made.goToFrame(0));
    const QString path = m_root.filePath(QStringLiteral("fast.doodle"));
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(made.content(), path));
    auto loaded = io::loadFile(path);
    ASSERT_TRUE(loaded) << qPrintable(loaded.error().describe());
    Document doc(std::move(loaded.value().content));
    ASSERT_TRUE(doc.goToFrame(4));
    paint(doc, QRect(10, 10, 40, 40), Qt::blue);  // changed: a new handle
    ASSERT_TRUE(doc.goToFrame(0));
    const std::vector<AnimationFrame>& frames = doc.animation().track()->frames;
    const FrameLease held = frames[5].layers->read();  // held in memory while it saves
    std::vector<char> waiting;
    for (const AnimationFrame& f : frames)
        waiting.push_back(f.layers && f.layers->inFile() && !f.layers->inMemory());
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(doc.content(), path));
    int copied = 0;
    for (std::size_t i = 0; i < frames.size(); ++i)
        if (waiting[i]) {
            EXPECT_FALSE(frames[i].layers->inMemory()) << "frame " << i << " was read to be packed";
            ++copied;
        }
    EXPECT_GE(copied, 4);
    const QString fresh = m_root.filePath(QStringLiteral("fresh.doodle"));
    ASSERT_TRUE(io::saveFile(doc.content(), fresh, DoodleFormat()));  // an export: every frame packed
    const QByteArray saved = fileBytes(path);
    EXPECT_EQ(versionOf(saved), versionOf(fileBytes(fresh)));
    const std::vector<FrameNodes> again = framesIn(saved);
    const std::vector<FrameNodes> packed = framesIn(fileBytes(fresh));
    const std::vector<FrameNodes> now = framesOf(doc);
    ASSERT_EQ(again.size(), now.size());
    ASSERT_EQ(packed.size(), now.size());
    for (std::size_t i = 0; i < now.size(); ++i) {
        EXPECT_TRUE(sameFrame(again[i], now[i])) << "frame " << i;
        EXPECT_TRUE(sameFrame(again[i], packed[i])) << "frame " << i;
    }
    EXPECT_FALSE(withSameAs(saved, 0, [](QByteArray&, qint64) {}).isEmpty());  // the duplicates still point, not copied whole
}

// A frame left in a file from before masks kept their part past the canvas, its mask read as showing its layer's paint past the
// canvas, holds something past the canvas: a save writes its canvas part alone, not copied but read and packed, and the file is
// not kOffCanvasMaskVersion. The canvas open keeps the frame whole, in the store, not in the new file.
TEST_F(FrameStoreTest, OlderMaskFrameSavedCropped) {
    Document made(kCanvas, Qt::white);
    animation(made);
    constexpr int kMasked = kFrames - 1;  // past the frames the document keeps near the playhead: waiting in the file
    ASSERT_TRUE(made.goToFrame(kMasked));
    const LayerId id = made.currentLayerId();
    const int pastLeft = -1;  // the tile column just past the canvas's left edge
    std::ranges::fill(made.paintTarget(id).value()->writableTile(pastLeft, 0)->px, kChannelOne);
    made.notifyPixelsChanged(id, TiledImage::tileRect(pastLeft, 0));
    ASSERT_TRUE(made.addLayerMask(id));
    ASSERT_TRUE(made.clearLayer(id));  // the mask holding nothing past the canvas, as an earlier build's
    ASSERT_TRUE(made.fillLayer(id, Qt::white));
    ASSERT_TRUE(made.goToFrame(0));
    QByteArray older;
    {
        const doodlebold::testing::EarlierTileCodecs earlier;  // as an earlier build wrote it
        older = savedBytes(made.content());
    }
    const std::uint32_t version = qToLittleEndian(DoodleFormat::kAnimationVersion);
    std::memcpy(older.data() + 8, &version, sizeof version);
    const std::vector<FrameNodes> asRead = framesIn(older);
    ASSERT_EQ(asRead[kMasked].front().mask->at(0, 0), SelectionMask::kOne);
    EXPECT_TRUE(asRead[kMasked].front().mask->holdsOffCanvas()) << "read as showing the paint past the canvas";

    const QString path = m_root.filePath(QStringLiteral("older.doodle"));
    writeFile(path, older);
    auto loaded = io::loadFile(path);
    ASSERT_TRUE(loaded) << qPrintable(loaded.error().describe());
    Document doc(std::move(loaded.value().content));
    const FrameHandle& masked = frameHandle(doc, kMasked);
    ASSERT_TRUE(masked && masked->inFile() && !masked->inMemory());
    const QString saved = m_root.filePath(QStringLiteral("saved.doodle"));
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(doc.content(), saved));
    EXPECT_FALSE(masked->inFile()) << "the store's to keep, not the cropped file's";
    const QByteArray bytes = fileBytes(saved);
    EXPECT_NE(versionOf(bytes), DoodleFormat::kOffCanvasMaskVersion);
    const std::vector<FrameNodes> again = framesIn(bytes);
    ASSERT_EQ(again.size(), asRead.size());
    expectCanvasPartOf(asRead[kMasked], again[kMasked], kCanvas);
    m_store->letGo(masked);
    EXPECT_TRUE(sameFrame(*masked->read(), asRead[kMasked]));
    EXPECT_FALSE(masked->damaged());
}

// A file changed on disk since the frames were read from it isn't copied from: its frames, held in memory, are packed as before.
TEST_F(FrameStoreTest, ChangedFileIsRepacked) {
    Document made(kCanvas, Qt::white);
    pictureAnimation(made, 4, m_stack);
    const QString path = m_root.filePath(QStringLiteral("changed.doodle"));
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(made.content(), path));
    std::vector<FrameLease> held;
    for (const AnimationFrame& f : made.animation().track()->frames)
        if (f.layers)
            held.push_back(f.layers->read());
    const std::vector<FrameNodes> before = framesOf(made);
    {
        QFile changed(path);
        ASSERT_TRUE(changed.open(QIODevice::Append));
        changed.write("after the end");  // the same file, changed in place: its size and time differ
    }
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(made.content(), path));
    const std::vector<FrameNodes> again = framesIn(fileBytes(path));
    ASSERT_EQ(again.size(), before.size());
    for (std::size_t i = 0; i < before.size(); ++i)
        EXPECT_TRUE(sameFrame(again[i], before[i])) << "frame " << i;
}

// A frame neither in memory nor readable from its file (changed in place since) is neither copied nor written blank: the save
// is refused, naming the frame, and nothing is left at the path.
TEST_F(FrameStoreTest, UnreadableFrameNamed) {
    Document made(kCanvas, Qt::white);
    pictureAnimation(made, kFrames, m_stack);
    const QString path = m_root.filePath(QStringLiteral("unreadable.doodle"));
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(made.content(), path));
    auto loaded = io::loadFile(path);
    ASSERT_TRUE(loaded);
    Document doc(std::move(loaded.value().content));
    writeFile(path, fileBytes(path) + QByteArray("changed"));
    const QString elsewhere = m_root.filePath(QStringLiteral("elsewhere.doodle"));
    const auto saved = DoodleFormat::saveKeepingFrames(doc.content(), elsewhere);
    ASSERT_FALSE(saved);
    EXPECT_TRUE(saved.error().detail.contains(QStringLiteral("could not be read back"))) << qPrintable(saved.error().detail);
    EXPECT_TRUE(saved.error().detail.contains(QStringLiteral("frame "))) << qPrintable(saved.error().detail);
    EXPECT_FALSE(QFile::exists(elsewhere));
}

// A damaged old file (a frame's chunk not matching its CRC) or a hostile one (a SameAs out of the file, its CRC made right) never
// gets copied into the new one: its frames, opened on demand and never read, can't be verified, nor read, so the save is refused.
TEST_F(FrameStoreTest, BadFileNeverCopied) {
    Document made(kCanvas, Qt::white);
    repeatingAnimation(made, m_stack);
    const QByteArray good = savedBytes(made.content());
    ASSERT_TRUE(readBytes(good));
    const QByteArray damaged = withLastLayerDamaged(good);
    const QByteArray hostile = withSameAs(good, 0, [&](QByteArray& b, qint64) { pointAt(b, qint64(good.size()) + 100, lengthOf(b)); });
    for (const auto& [bytes, what] : {std::pair{damaged, "damaged"}, std::pair{hostile, "hostile"}}) {
        ASSERT_NE(bytes, good) << what;
        const QString path = m_root.filePath(QStringLiteral("%1.doodle").arg(QLatin1String(what)));
        writeFile(path, bytes);
        auto loaded = io::loadFile(path);  // its frames wait in the file, unread
        ASSERT_TRUE(loaded) << what << ": " << qPrintable(loaded.error().describe());
        Document doc(std::move(loaded.value().content));
        const QString target = m_root.filePath(QStringLiteral("%1-saved.doodle").arg(QLatin1String(what)));
        EXPECT_FALSE(DoodleFormat::saveKeepingFrames(doc.content(), target)) << what;
        EXPECT_FALSE(QFile::exists(target)) << what;
        EXPECT_FALSE(DoodleFormat::saveKeepingFrames(doc.content(), path)) << what << " (over itself)";
        EXPECT_EQ(fileBytes(path), bytes) << what << ": the file saved over is left as it was";
    }
}

// A recovery copy of an animation with repeated tiles restores whole: the frames it points at in the saved file read their
// SameAs targets from there.
TEST_F(FrameStoreTest, RecoveryOfRepeatsRestores) {
    Document doc(kCanvas, Qt::white);
    repeatingAnimation(doc, m_stack);
    const QString saved = m_root.filePath(QStringLiteral("repeated.doodle"));
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(doc.content(), saved));
    ASSERT_TRUE(doc.goToFrame(5));
    paint(doc, QRect(0, 0, 30, 30), Qt::red);
    ASSERT_TRUE(doc.goToFrame(0));
    expectWholeCopy(doc, m_root.filePath(QStringLiteral("copy.doodle")));
}

TEST_F(FrameStoreTest, AddVideoPastLimitFails) {
    Document doc(kCanvas, Qt::white);
    animation_ops::PictureTrack spec = pictureTrack();
    spec.pictures = file_limits::kMaxLayers;  // a layer a picture, with the canvas's own: past the limit
    const auto refused = doc.addPictureTrack(spec, [](int) { return QImage(); });
    ASSERT_FALSE(refused);
    EXPECT_EQ(refused.error(), EditError::TooManyLayers);
    EXPECT_TRUE(doc.animation().tracks.empty());
}

namespace {

constexpr int kPastFrame = kFrames - 1;  // away from the playhead, past the frames the document keeps near it

// The first frame (at the playhead) and kPastFrame painted past the canvas's left and right edges, with a mask each that shows
// that paint, so the layers and masks of both hold something past the canvas; the playhead back on the first.
void paintPastTheCanvas(Document& doc) {
    animation(doc);
    const int pastLeft = -1;  // the tile column just past the canvas's left edge
    const int pastRight = kCanvas.width() / Tile::kSize;  // and the one just past its right edge
    for (const int frame : {0, kPastFrame}) {
        if (frame != doc.beat()) {
            ASSERT_TRUE(doc.goToFrame(frame));
        }
        const LayerId id = doc.currentLayerId();
        TiledImage* target = doc.paintTarget(id).value();
        std::ranges::fill(target->writableTile(pastLeft, 0)->px, kChannelOne);
        std::ranges::fill(target->writableTile(pastRight, 1)->px, Channel(kChannelOne / 2));
        doc.notifyPixelsChanged(id, TiledImage::tileRect(pastLeft, 0) | TiledImage::tileRect(pastRight, 1));
        ASSERT_TRUE(doc.addLayerMask(id));  // showing the paint past the canvas
    }
    ASSERT_TRUE(doc.goToFrame(0));
}

}

// Save writes every frame's canvas part alone, the playhead's (the stack) included, and the file needs no kOffCanvasMaskVersion. The
// canvas open keeps all of each: a frame cropped in the file stays the store's, read back whole; the others take the file as copy.
TEST_F(FrameStoreTest, SaveCropsFramesPastTheCanvas) {
    Document doc(kCanvas, Qt::white);
    paintPastTheCanvas(doc);
    const std::vector<FrameNodes> before = framesOf(doc);
    const std::vector<LayerNode> stackBefore = doc.content().state.layers.root().children;
    ASSERT_TRUE(holdsPastCanvas(before[kPastFrame], kCanvas));
    ASSERT_TRUE(holdsPastCanvas(stackBefore, kCanvas));
    const QString path = m_root.filePath(QStringLiteral("cropped.doodle"));
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(doc.content(), path));
    const QByteArray bytes = fileBytes(path);
    EXPECT_NE(versionOf(bytes), DoodleFormat::kOffCanvasMaskVersion);
    const auto read = readBytes(bytes);
    ASSERT_TRUE(read) << qPrintable(read.error().describe());
    expectCanvasPartOf(stackBefore, read.value().content.state.layers.root().children, kCanvas);
    const std::vector<FrameNodes> again = framesIn(bytes);
    ASSERT_EQ(again.size(), before.size());
    for (std::size_t f = 0; f < before.size(); ++f) {
        SCOPED_TRACE(f);
        expectCanvasPartOf(before[f], again[f], kCanvas);
    }
    EXPECT_TRUE(holdsPastCanvas(doc.content().state.layers.root().children, kCanvas));
    const FrameHandle& past = frameHandle(doc, kPastFrame);
    EXPECT_FALSE(past->inFile());
    EXPECT_TRUE(frameHandle(doc, kPastFrame - 1)->inFile());
    m_store->letGo(past);
    EXPECT_FALSE(past->inMemory());
    EXPECT_TRUE(sameFrame(*past->read(), before[kPastFrame]));
    EXPECT_FALSE(past->damaged());
}

// A recovery copy made after such a save brings back the canvas as it was, past the canvas too: a cropped frame isn't the saved
// file's, so the copy holds it whole, and the stack is never cropped.
TEST_F(FrameStoreTest, RecoveryAfterSaveKeepsAll) {
    Document doc(kCanvas, Qt::white);
    paintPastTheCanvas(doc);
    const std::vector<FrameNodes> before = framesOf(doc);
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(doc.content(), m_root.filePath(QStringLiteral("saved.doodle"))));
    const QString copy = m_root.filePath(QStringLiteral("copy.doodle"));
    ASSERT_TRUE(DoodleFormat::writeRecoveryCopy(doc.content(), copy));
    const auto loaded = DoodleFormat::loadRecoveryCopy(copy);
    ASSERT_TRUE(loaded) << qPrintable(loaded.error().describe());
    EXPECT_TRUE(loaded.value().notes.isEmpty());
    EXPECT_TRUE(sameFrame(loaded.value().content.state.layers.root().children, doc.content().state.layers.root().children));
    const std::vector<AnimationFrame>& frames = loaded.value().content.state.animation.tracks.front().frames;
    ASSERT_EQ(frames.size(), before.size());
    for (std::size_t f = 1; f < frames.size(); ++f) {
        ASSERT_TRUE(frames[f].layers) << f;
        EXPECT_TRUE(sameFrame(*frames[f].layers->read(), before[f])) << f;
    }
    EXPECT_TRUE(holdsPastCanvas(*frames[kPastFrame].layers->read(), kCanvas));
}

// A frame waiting in a file that holds it whole (an earlier build's save) is cropped at Save As and at Save over that file, not
// copied from it as it is; a frame with nothing past the canvas is still copied, never read.
TEST_F(FrameStoreTest, CopiedFramesAreCroppedToo) {
    Document made(kCanvas, Qt::white);
    paintPastTheCanvas(made);
    const QString older = m_root.filePath(QStringLiteral("older.doodle"));
    {
        const doodlebold::testing::EarlierTileCodecs earlier;  // an earlier build's file
        ASSERT_TRUE(io::saveFile(made.content(), older, DoodleFormat()));  // an export: everything, past the canvas too, as before
    }
    const QByteArray olderBytes = fileBytes(older);
    ASSERT_EQ(versionOf(olderBytes), DoodleFormat::kOffCanvasMaskVersion);
    const std::vector<FrameNodes> asSaved = framesIn(olderBytes);
    ASSERT_TRUE(holdsPastCanvas(asSaved[kPastFrame], kCanvas));
    auto loaded = io::loadFile(older);
    ASSERT_TRUE(loaded) << qPrintable(loaded.error().describe());
    Document doc(std::move(loaded.value().content));
    const FrameHandle& past = frameHandle(doc, kPastFrame);
    const FrameHandle& unchanged = frameHandle(doc, kPastFrame - 1);
    ASSERT_TRUE(past->inFile() && !past->inMemory());
    ASSERT_TRUE(unchanged->inFile() && !unchanged->inMemory());
    for (const QString& target : {m_root.filePath(QStringLiteral("elsewhere.doodle")), older}) {  // Save As, then Save over it
        SCOPED_TRACE(qPrintable(target));
        ASSERT_TRUE(DoodleFormat::saveKeepingFrames(doc.content(), target));
        const QByteArray bytes = fileBytes(target);
        EXPECT_NE(versionOf(bytes), DoodleFormat::kOffCanvasMaskVersion);
        const std::vector<FrameNodes> again = framesIn(bytes);
        ASSERT_EQ(again.size(), asSaved.size());
        for (std::size_t f = 0; f < asSaved.size(); ++f) {
            SCOPED_TRACE(f);
            expectCanvasPartOf(asSaved[f], again[f], kCanvas);
        }
        EXPECT_FALSE(unchanged->inMemory()) << "copied from the file, not read and packed";
        EXPECT_TRUE(unchanged->inFile());
        EXPECT_FALSE(past->inFile());
    }
    m_store->letGo(past);
    EXPECT_TRUE(sameFrame(*past->read(), asSaved[kPastFrame]));
    EXPECT_FALSE(past->damaged());
}

// An animation saved, opened again with its frames away from the playhead left in the file, its playhead's frame painted, and then
// saved over its own file and under another name (Save As): every frame reads as it was, in the canvas and in both files.
TEST_F(FrameStoreTest, SaveOverThenAsKeepsFrames) {
    Document original(kCanvas, Qt::white);
    pictureAnimation(original, kFrames, m_stack);
    const QString path = m_root.filePath(QStringLiteral("walk.doodle"));
    const QString other = m_root.filePath(QStringLiteral("walk copy.doodle"));
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(original.content(), path));
    auto loaded = io::loadFile(path);
    ASSERT_TRUE(loaded);
    Document doc(std::move(loaded.value().content));
    ASSERT_FALSE(frameHandle(doc, kFrames - 1)->inMemory());  // never looked at
    paint(doc, QRect(0, 0, 10, 10), Qt::red);
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(doc.content(), path));
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(doc.content(), other));
    for (int f = 1; f < kFrames; ++f) {
        EXPECT_TRUE(sameTiles(framePixels(doc.content(), f), framePixels(original.content(), f))) << f;
        EXPECT_FALSE(frameHandle(doc, f)->damaged()) << f;
    }
    for (const QString& file : {path, other}) {
        const auto back = io::loadFile(file);
        ASSERT_TRUE(back) << qPrintable(file);
        doodlebold::testing::expectSameContent(doc.content(), back.value().content);  // the playhead's frame, painted
        for (int f = 1; f < kFrames; ++f)
            EXPECT_TRUE(sameTiles(framePixels(back.value().content, f), framePixels(original.content(), f))) << qPrintable(file) << f;
    }
}

// ---- Saving where saved files aren't held open (Windows; anywhere, with SaveFaults::closesFiles) ----

namespace {

// Saved files are opened for each read, as on Windows, and `replacing` asked before one is replaced; till the test ends.
struct FilesClosed {
    explicit FilesClosed(std::function<bool(const QString&)> replacing = nullptr) {
        DoodleFormat::SaveFaults faults;
        faults.closesFiles = true;
        faults.replacing = std::move(replacing);
        DoodleFormat::setSaveFaultsForTests(std::move(faults));
    }
    ~FilesClosed() { DoodleFormat::setSaveFaultsForTests({}); }
    FilesClosed(const FilesClosed&) = delete;
    FilesClosed& operator=(const FilesClosed&) = delete;
};

// Whether this process has the file open: on Linux alone, as elsewhere the system can't be asked (Windows refuses the replacing then).
bool openHere(const QString& path) {
#ifdef Q_OS_LINUX
    const QDir open(QStringLiteral("/proc/self/fd"));
    return std::ranges::any_of(open.entryList(QDir::Files | QDir::System),
                               [&](const QString& number) { return QFile::symLinkTarget(open.filePath(number)) == path; });
#else
    Q_UNUSED(path);
    return false;
#endif
}

void expectSameFrames(const DocumentContent& content, const std::vector<TiledImage>& pictures) {
    for (std::size_t f = 1; f < pictures.size(); ++f) {
        EXPECT_TRUE(sameTiles(framePixels(content, int(f)), pictures[f])) << f;
        EXPECT_FALSE(content.state.animation.tracks.front().frames[f].layers->damaged()) << f;
    }
}

// The pictures of the frames away from the playhead, which is on the first.
std::vector<TiledImage> awayPictures(const DocumentContent& content) {
    std::vector<TiledImage> out(1);
    for (int f = 1; f < content.state.animation.tracks.front().frameCount(); ++f)
        out.push_back(framePixels(content, f));
    return out;
}

}

// Saved over and over while its frames are read from the file without a pause, as the read-ahead and an export do, and a recovery copy
// that points into it is written: nobody has the file open as it is replaced, every save works, and no frame is told unreadable for
// having been read as its file changed.
TEST_F(FrameStoreTest, NoReaderAtTheReplace) {
    constexpr int kSaves = 30;
    std::atomic<int> foundOpen{0};
    const FilesClosed closed([&foundOpen](const QString& target) {
        foundOpen += openHere(target) ? 1 : 0;
        return true;
    });
    Document doc(kCanvas, Qt::white);
    pictureAnimation(doc, kFrames, m_stack);
    const DocumentContent content = doc.content();
    const std::vector<TiledImage> pictures = awayPictures(content);
    const QString path = m_root.filePath(QStringLiteral("busy.doodle"));
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(content, path));
    std::atomic<int> toldUnreadable{0}, damaged{0};
    QObject::connect(m_store.get(), &FrameStore::savedFileUnreadable, [&toldUnreadable] { ++toldUnreadable; });
    std::atomic<bool> stop{false};
    std::thread reader([&] {
        while (!stop)
            for (int f = 1; f < kFrames; ++f) {
                const FrameHandle& h = content.state.animation.tracks.front().frames[std::size_t(f)].layers;
                m_store->letGo(h);
                (void)h->read();
                damaged += h->damaged() ? 1 : 0;
            }
    });
    std::thread copier([&] {
        while (!stop)  // refused where a save replaces the file while the copy is checked: the canvas is saved then
            (void)DoodleFormat::writeRecoveryCopy(content, m_root.filePath(QStringLiteral("copy.doodle")));
    });
    int saves = 0;
    while (saves < kSaves && DoodleFormat::saveKeepingFrames(content, path))
        ++saves;
    stop = true;
    reader.join();
    copier.join();
    EXPECT_EQ(saves, kSaves);
    EXPECT_EQ(foundOpen, 0);
    EXPECT_EQ(toldUnreadable, 0);
    EXPECT_EQ(damaged, 0);
    expectSameFrames(content, pictures);
    const auto back = io::loadFile(path);
    ASSERT_TRUE(back);
    expectSameFrames(back.value().content, pictures);
}

// The file can't be replaced: its frames read on from the old one, those only an undo step holds too, a recovery copy is whole, and
// the next save works. Each file opens as it should.
TEST_F(FrameStoreTest, FailedReplaceKeepsFrames) {
    const QString path = m_root.filePath(QStringLiteral("refused.doodle"));
    bool replaces = true;
    const FilesClosed closed([&](const QString& target) { return replaces || QFileInfo(target).fileName() != QFileInfo(path).fileName(); });
    Document doc(kCanvas, Qt::white);
    pictureAnimation(doc, kFrames, m_stack);
    const std::vector<TiledImage> pictures = awayPictures(doc.content());
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(doc.content(), path));
    ASSERT_TRUE(doc.deleteFrames({kFrames - 1}));
    replaces = false;
    ASSERT_FALSE(DoodleFormat::saveKeepingFrames(doc.content(), path));
    auto back = io::loadFile(path);
    ASSERT_TRUE(back);
    expectSameFrames(back.value().content, pictures);  // the old file, with the frame deleted since
    ASSERT_TRUE(doc.undo());
    (void)doc.goToFrame(0);
    for (int f = 1; f < kFrames; ++f)
        m_store->letGo(frameHandle(doc, f));
    expectSameFrames(doc.content(), pictures);
    expectWholeCopy(doc, m_root.filePath(QStringLiteral("refused copy.doodle")));
    replaces = true;
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(doc.content(), path));
    for (int f = 1; f < kFrames; ++f)
        m_store->letGo(frameHandle(doc, f));
    expectSameFrames(doc.content(), pictures);
    back = io::loadFile(path);
    ASSERT_TRUE(back);
    expectSameFrames(back.value().content, pictures);
}

namespace {

// A canvas opened by `opened` and saved over by `savedAs`, two paths of one file: a frame only an undo step holds, which waits in the
// file, is read before the file is replaced and comes back whole.
void expectUndoKept(LayerStack& stack, const QString& savedAs, const std::function<QString()>& opened) {
    Document original(kCanvas, Qt::white);
    pictureAnimation(original, kFrames, stack);
    const std::vector<TiledImage> pictures = awayPictures(original.content());
    ASSERT_TRUE(io::saveFile(original.content(), savedAs, DoodleFormat()));
    const QString other = opened();
    if (other.isEmpty())
        GTEST_SKIP() << "this drive gives files no short names";
    auto loaded = io::loadFile(other);
    ASSERT_TRUE(loaded);
    Document doc(loaded.value().content);
    ASSERT_TRUE(doc.deleteFrames({kFrames - 1}));  // never read
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(doc.content(), savedAs));
    ASSERT_TRUE(doc.undo());
    (void)doc.goToFrame(0);
    expectSameFrames(doc.content(), pictures);
}

}

#ifdef Q_OS_UNIX
// By a link to its folder, the way to have two paths of one file here that a short name is on Windows.
TEST_F(FrameStoreTest, SaveOverOtherPathKeepsUndo) {
    const FilesClosed closed;
    ASSERT_TRUE(QDir(m_root.path()).mkdir(QStringLiteral("art")));
    ASSERT_TRUE(QFile::link(m_root.filePath(QStringLiteral("art")), m_root.filePath(QStringLiteral("linked"))));
    QString path = m_root.filePath(QStringLiteral("art/walk.doodle")), linked = m_root.filePath(QStringLiteral("linked/walk.doodle"));
    expectUndoKept(m_stack, path, [&] { return linked; });
    expectUndoKept(m_stack, linked, [&] { return path; });
}
#endif

#ifdef Q_OS_WIN
TEST_F(FrameStoreTest, SaveOverShortNameKeepsUndo) {
    const QString path = m_root.filePath(QStringLiteral("Walk animation.doodle"));
    expectUndoKept(m_stack, path, [&] { return doodlebold::test::shortNameOf(path); });
}
#endif
