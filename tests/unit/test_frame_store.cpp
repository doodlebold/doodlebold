#include "core/animation/FrameStore.h"
#include "core/animation/FrameTileCodec.h"
#include "core/document/Document.h"
#include "core/io/DoodleFormat.h"
#include "core/paint/StrokeMemory.h"

#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>

#include <atomic>
#include <random>

#include <gtest/gtest.h>

using namespace doodlebold;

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
        if (f > 0)
            ASSERT_TRUE(doc.newFrame());
        paint(doc, QRect(0, 0, 10, 10), QColor::fromHsv(f * 40, 255, 255));
    }
    ASSERT_TRUE(doc.goToFrame(0));
}

const FrameHandle& frameHandle(const Document& doc, int frame) {
    return doc.animation().track()->frames[static_cast<std::size_t>(frame)].layers;
}

}

TEST(FrameTileCodec, AnEightBitTileComesBackToTheBit) {
    LayerStack stack(kCanvas);
    const LayerNode n = pictureLayer(stack, 1);
    frame_codec::EightBitPacker packer(1);
    for (const auto& [coord, tile] : n.pixels.tiles()) {
        ASSERT_TRUE(frame_codec::isEightBit(*tile));
        const std::vector<std::uint8_t>& packed = packer.pack(*tile);
        ASSERT_FALSE(packed.empty());
        Tile back(Tile::Unset{});
        ASSERT_TRUE(frame_codec::unpackEightBit(packed.data(), packed.size(), back));
        EXPECT_EQ(back.px, tile->px);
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

TEST_F(FrameStoreTest, AFrameHeldStaysInMemoryWhenTheStoreLetsGo) {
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

TEST_F(FrameStoreTest, TheFramesUsedLeastRecentlyGoPastTheBudget) {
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

TEST_F(FrameStoreTest, PackedTilesPastTheirShareGoToDiskAndComeBack) {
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

TEST_F(FrameStoreTest, PicturesGoToDiskAsSoonAsTheyArePacked) {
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

TEST_F(FrameStoreTest, AFullDiskKeepsTheFrameInMemoryAndSaysSoOnce) {
    std::atomic<int> told{0};
    QObject::connect(m_store.get(), &FrameStore::diskFull, [&told] { ++told; });
    ASSERT_TRUE(QDir(m_store->runFolder()).removeRecursively());  // nowhere to write: as a full disk, the writes fail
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

TEST_F(FrameStoreTest, PaintingAFrameReadBackNeverChangesItsHandle) {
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

TEST_F(FrameStoreTest, TheDocumentKeepsTheFramesNearThePlayheadInMemory) {
    Document doc(kCanvas, Qt::white);
    animation(doc);
    m_store->setBudget(1);
    m_store->waitForWork();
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

TEST_F(FrameStoreTest, AFrameWhoseFilesAreDamagedIsToldOnceAndNeverSaved) {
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

// Frames give way to brushes (decided 2026-12-13): a big brush gets as much room with a long animation open as without it, and
// the frames come back when they are next used.
TEST_F(FrameStoreTest, FramesKeptWholeGiveWayToABigBrush) {
    constexpr std::int64_t kRoom = std::int64_t(512) << 20;    // bytes free for the brush before the animation
    constexpr std::int64_t kNearAndSlack = std::int64_t(96) << 20;  // the frames near the playhead stay, and what the process holds wavers
    constexpr int kVideoFrames = 32;  // 1080p pictures: 16 MB each kept whole, 512 MB in all
    const QSize brushCanvas(16000, 16000);  // a canvas a brush's estimate reaches hundreds of MB on
    BrushSettings brush = defaultSettings(ToolType::Brush);
    brush.size = BrushSettings::kMaxSize;
    stroke_memory::giveBackFreed();
    stroke_memory::usableOverride() = stroke_memory::heldBytes() + kRoom;
    const int alone = stroke_memory::sizeLimit(brush, brushCanvas).value_or(brush.size);
    m_store->setBudget(std::int64_t(4) << 30);  // room to keep them all whole
    constexpr QSize kVideoCanvas(1920, 1080);
    Document doc(kVideoCanvas, Qt::white);
    for (int f = 0; f < kVideoFrames; ++f) {
        if (f > 0)
            ASSERT_TRUE(doc.newFrame());
        QImage picture(kVideoCanvas, QImage::Format_RGBA8888_Premultiplied);
        picture.fill(QColor::fromHsv(f * 10, 200, 200));
        picture.setPixelColor(f, f, Qt::black);
        TiledImage* target = doc.paintTarget(doc.currentLayerId()).value();
        target->writeImage(picture, QPoint(0, 0));
        for (const auto& [coord, tile] : target->tiles())  // every tile its own, as a video's are
            target->setTile(coord.x, coord.y, std::make_shared<Tile>(*tile));
    }
    ASSERT_TRUE(doc.goToFrame(0));
    m_store->waitForWork();
    stroke_memory::giveBackFreed();
    const auto estimate = [&](int size) {
        BrushSettings at = brush;
        at.size = size;
        return stroke_memory::estimateBytes(at, brushCanvas);
    };
    const int withFrames = stroke_memory::sizeLimit(brush, brushCanvas).value_or(brush.size);
    EXPECT_GE(estimate(withFrames), estimate(alone) - kNearAndSlack);
    stroke_memory::makeRoomFor(brush, brushCanvas);  // as a stroke starts
    EXPECT_FALSE(frameHandle(doc, kVideoFrames - 1)->inMemory());
    EXPECT_TRUE(frameHandle(doc, 1)->inMemory());  // near the playhead: stays
    const int afterGoing = stroke_memory::sizeLimit(brush, brushCanvas).value_or(brush.size);
    EXPECT_GE(estimate(afterGoing), estimate(alone) - kNearAndSlack);
    ASSERT_TRUE(doc.goToFrame(kVideoFrames - 1));  // comes back
    EXPECT_EQ(doc.projection().pixel(100, 100), QColor::fromHsv((kVideoFrames - 1) * 10, 200, 200).rgba());
    stroke_memory::usableOverride() = 0;
}
