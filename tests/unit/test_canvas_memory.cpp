#include "core/animation/AnimationOps.h"
#include "core/animation/FrameLayers.h"
#include "core/animation/Composites.h"
#include "core/animation/FrameStore.h"
#include "core/document/CanvasMemory.h"
#include "core/document/Document.h"
#include "core/document/DocumentState.h"
#include "core/document/LayerOps.h"
#include "core/document/NewCanvas.h"
#include "core/io/DocumentFormat.h"
#include "core/io/DoodleFormat.h"
#include "core/paint/StrokeMemory.h"
#include "core/raster/TiledImage.h"
#include "core/selection/SelectionMask.h"
#include "core/selection/SelectionOps.h"
#include "core/transform/Resample.h"

#include <QFile>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include <algorithm>
#include <random>
#include <unordered_set>

using namespace doodlebold;
using canvas_memory::Painted;

namespace {

constexpr std::int64_t kMB = std::int64_t{1} << 20;
// How far over the count may be: on canvases this small most tiles made lie at a painting's edge, where a square counts whole.
constexpr double kMostOver = 1.2;
constexpr double kSpareTiles = 4.0 * sizeof(Tile);

// The memory limit set for a test, and the machine's own back after it.
struct MemorySetTo {
    explicit MemorySetTo(std::int64_t bytes) { stroke_memory::setPolicy({bytes, true}); }
    ~MemorySetTo() { stroke_memory::setPolicy({}); }
};

// What an edit made: the bytes of the tiles `s` has that aren't shared by a mask's full tile, each counted once.
std::int64_t heldTiles(const DocumentState& s) {
    std::unordered_set<const void*> seen;
    std::int64_t bytes = 0;
    const auto mask = [&](const SelectionMask& m) {
        for (const auto& [at, t] : m.tiles())
            if (t && !SelectionMask::isFull(t.get()) && seen.insert(t.get()).second)
                bytes += std::int64_t(sizeof(SelectionTile));
    };
    const auto walk = [&](auto&& self, const std::vector<LayerNode>& nodes) -> void {
        for (const LayerNode& n : nodes) {
            if (n.mask)
                mask(*n.mask);
            for (const auto& [at, t] : n.pixels.tiles())
                if (t && seen.insert(t.get()).second)
                    bytes += std::int64_t(sizeof(Tile));
            self(self, n.children);
        }
    };
    walk(walk, s.layers.root().children);
    if (s.selection)
        mask(*s.selection);
    return bytes;
}

void paint(TiledImage& image, const QRect& r) {
    QImage part(r.size(), QImage::Format_RGBA8888_Premultiplied);
    part.fill(Qt::red);
    image.writeImage(part, r.topLeft());
}

// A full layer, one with a few dabs anywhere, an empty one, and one in a folder with a mask that shows a part.
DocumentState someLayers(const QSize& canvas, unsigned seed) {
    std::mt19937 random(seed);
    const auto upTo = [&](int most) { return int(random() % unsigned(std::max(1, most))); };
    DocumentState s;
    s.layers = LayerStack(canvas);
    const auto add = [&](auto&& fill) {
        LayerNode n = s.layers.makeRaster(s.layers.nextLayerName());
        fill(n);
        s.layers.insert(std::move(n), kNoLayer, -1);
    };
    add([](LayerNode& n) { n.pixels.fill(Qt::blue); });
    add([&](LayerNode& n) {
        for (int i = 0; i < 5; ++i)
            paint(n.pixels, QRect(upTo(canvas.width() - 9), upTo(canvas.height() - 9), 9, 9));
    });
    add([](LayerNode&) {});
    add([&](LayerNode& n) {
        paint(n.pixels, QRect(upTo(canvas.width() / 2), upTo(canvas.height() / 2), canvas.width() / 3 + 1, canvas.height() / 3 + 1));
        n.mask = SelectionMask(canvas);
        n.mask->fillRect(QRect(upTo(50), upTo(50), canvas.width() / 2 + 1, canvas.height() / 2 + 1), SelectionMask::kOne);
        n.mask->keepOffCanvas();
    });
    return s;
}

}

// The count is what the edit makes, or a little more, for any size, shape and filter: never less.
TEST(CanvasMemory, ScaledCountIsNeverLow) {
    for (unsigned seed = 0; seed < 6; ++seed) {
        const QSize canvas(200 + int(seed) * 97, 330 - int(seed) * 41);
        const DocumentState before = someLayers(canvas, seed);
        const Painted painted(canvas, before.layers.root().children);
        for (const QSize& size : {QSize(1, 1), QSize(64, 64), QSize(100, 90), QSize(399, 660), QSize(640, 640), QSize(1700, 210)})
            for (const auto filter : {transform::ScaleFilter::Nearest, transform::ScaleFilter::Bilinear, transform::ScaleFilter::Bicubic}) {
                DocumentState after = before;
                ASSERT_TRUE(layer_ops::scaleCanvas(after, size, filter));
                const std::int64_t made = heldTiles(after), counted = painted.scaledBytes(size);
                EXPECT_GE(counted, made) << seed << ": " << size.width() << " x " << size.height();
                if (filter == transform::ScaleFilter::Bicubic) {
                    EXPECT_LE(double(counted), double(made) * kMostOver + kSpareTiles)
                        << seed << ": " << size.width() << " x " << size.height();
                }
            }
    }
}

TEST(CanvasMemory, ResizedCountIsNeverLow) {
    for (unsigned seed = 0; seed < 6; ++seed) {
        const QSize canvas(200 + int(seed) * 97, 330 - int(seed) * 41);
        const DocumentState before = someLayers(canvas, seed);
        const Painted painted(canvas, before.layers.root().children);
        for (const QSize& size : {QSize(1, 1), QSize(100, 90), QSize(canvas.width(), 900), QSize(1000, 1000)})
            for (const Qt::Alignment anchor :
                 {Qt::Alignment(Qt::AlignCenter), Qt::AlignLeft | Qt::AlignTop, Qt::AlignRight | Qt::AlignBottom}) {
                const QPoint offset = layer_ops::canvasOffset(canvas, size, anchor);
                DocumentState after = before;
                ASSERT_TRUE(layer_ops::resizeCanvas(after, size, offset));
                const std::int64_t made = heldTiles(after), counted = painted.resizedBytes(size, offset);
                EXPECT_GE(counted, made) << seed << ": " << size.width() << " x " << size.height();
                EXPECT_LE(double(counted), double(made) * kMostOver + kSpareTiles)
                    << seed << ": " << size.width() << " x " << size.height();
            }
    }
}

TEST(CanvasMemory, EmptyLayersCountNothing) {
    LayerStack layers(QSize(1000, 1000));
    layers.insert(layers.makeRaster(QStringLiteral("Layer1")), kNoLayer, -1);
    const Painted painted(layers.size(), layers.root().children);
    EXPECT_EQ(painted.scaledBytes(QSize(kMaxCanvasSide, kMaxCanvasSide)), 0);
    EXPECT_EQ(painted.resizedBytes(QSize(kMaxCanvasSide, kMaxCanvasSide), QPoint(0, 0)), 0);
}

TEST(CanvasMemory, RefusesOnlyPastWhatIsLeft) {
    const std::int64_t allowed = stroke_memory::heldBytes() + 500 * kMB;
    const MemorySetTo memory(allowed);
    canvas_memory::Left left;
    EXPECT_EQ(left.whyNot(100 * kMB), QString());
    const QString text = left.whyNot(20 * 1024 * kMB);
    EXPECT_TRUE(text.startsWith(QStringLiteral("This size needs about 20 GB of memory. Doodlebold has about "))) << text.toStdString();
    EXPECT_TRUE(
        text.endsWith(QStringLiteral(" left of the %1 it may use. You can raise it in Options › Performance.").arg(memoryAmount(allowed))))
        << text.toStdString();
}

// Frames kept in memory that a brush would push out count as free here too.
TEST(CanvasMemory, WhatGivesWayIsFree) {
    const MemorySetTo memory(stroke_memory::heldBytes() + 500 * kMB);
    canvas_memory::Left left;
    EXPECT_NE(left.whyNot(1000 * kMB), QString());
    stroke_memory::setGivesWay({[] { return 800 * kMB; }, [] {}});
    EXPECT_EQ(left.whyNot(1000 * kMB), QString());
    stroke_memory::setGivesWay({});
}

// Frames in memory count, up to what the frame store keeps at once; those waiting in their file don't, and aren't read for it.
TEST(CanvasMemory, LoadedFramesCount) {
    const QSize canvas(320, 256), twice(640, 512);
    const auto needsAtTwice = [&](const DocumentState& of) {
        return canvas_memory::CanvasNeeds(of).total(twice, [&](const Painted& painted) { return painted.scaledBytes(twice); });
    };
    DocumentState s;
    s.layers = LayerStack(canvas);
    s.layers.insert(s.layers.makeRaster(QStringLiteral("Layer1")), kNoLayer, -1);
    s.current = s.layers.root().children.back().props.id;
    s.layers.find(s.current)->pixels.fill(Qt::blue);
    const std::int64_t onePicture = needsAtTwice(s);
    constexpr int kFrames = 3;
    for (int i = 0; i < kFrames; ++i) {
        ASSERT_TRUE(animation_ops::newFrame(s));
        s.layers.find(s.current)->pixels.fill(Qt::blue);
    }
    const std::int64_t oneFrame = 10 * 8 * std::int64_t(sizeof(Tile));  // twice the size, in tiles
    EXPECT_GE(needsAtTwice(s), onePicture + kFrames * oneFrame);

    bool read = false;
    for (AnimationTrack& t : s.animation.tracks)
        for (AnimationFrame& f : t.frames)
            if (f.layers)
                f.layers = FrameLayers::fromFile({s.layers.makeRaster(QStringLiteral("Layer1"))}, true, [&read](const FrameNodes&) {
                    read = true;
                    return std::optional<FrameNodes>();
                });
    EXPECT_LT(needsAtTwice(s), onePicture + oneFrame);
    EXPECT_FALSE(read);
}

// A frame waiting in its file is counted as the edit reaches it: one that doesn't fit stops the edit, and the canvas is as it was.
TEST(CanvasMemory, WaitingFrameStopsTheEdit) {
    const QTemporaryDir folder;
    const QSize canvas(1500, 1500), size(2500, 2500);
    DocumentState s;
    s.layers = LayerStack(canvas);
    s.layers.insert(s.layers.makeRaster(QStringLiteral("Layer1")), kNoLayer, -1);
    s.current = s.layers.root().children.back().props.id;
    constexpr int kFrames = 12;
    for (int i = 0; i < kFrames; ++i)
        ASSERT_TRUE(animation_ops::newFrame(s));
    int read = 0;
    for (AnimationFrame& f : s.animation.tracks.front().frames)
        if (f.layers)
            f.layers = FrameLayers::fromFile({s.layers.makeRaster(QStringLiteral("Layer1"))}, true, [&read](const FrameNodes& outline) {
                ++read;
                FrameNodes nodes = outline;
                nodes.front().pixels.fill(Qt::blue);
                return std::optional(nodes);
            });
    DocumentContent content;
    content.state = std::move(s);
    Document doc(std::move(content));
    const auto newTiles = [&](const Painted& painted) { return painted.scaledBytes(size); };
    const auto scale = [&](std::int64_t room) {
        const MemorySetTo memory(stroke_memory::heldBytes() + room);
        read = 0;
        canvas_memory::FrameCheck check(doc.state(), size, newTiles);
        const EditResult<> done =
            doc.scaleImage(size, transform::ScaleFilter::Bilinear, {}, {}, [&](const DocumentState& frame) { return check.fits(frame); });
        EXPECT_EQ(done.ok(), check.whyNot().isEmpty());
        return std::pair(done, check.whyNot());
    };
    const FrameHandle first = doc.state().animation.tracks.front().frames.front().layers;
    const auto expectStopped = [&](std::int64_t room) {
        const auto [stopped, why] = scale(room);
        ASSERT_FALSE(stopped);
        EXPECT_EQ(stopped.error(), EditError::Cancelled);
        EXPECT_TRUE(why.startsWith(QStringLiteral("This size needs about "))) << why.toStdString();
        EXPECT_LT(read, kFrames);
        EXPECT_EQ(doc.size(), canvas);
        EXPECT_EQ(doc.state().animation.tracks.front().frames.front().layers, first);
        EXPECT_EQ(doc.undoStack()->count(), 0);
    };
    expectStopped(300 * kMB);  // some frames' 50 MB, not twelve's
    // With a frame store, as in the program: it lets every frame go that it can, so only one too large by itself stops the edit.
    const std::shared_ptr<FrameStore> store = FrameStore::make(folder.path());
    store->setBudget(1000 * kMB);
    FrameStore::setShared(store);
    expectStopped(40 * kMB);
    EXPECT_TRUE(scale(1000 * 1024 * kMB).first);
    EXPECT_EQ(doc.size(), size);
    FrameStore::setShared(nullptr);
}

namespace {

std::vector<FrameHandle> handlesOf(const DocumentState& s) {
    std::vector<FrameHandle> out;
    for (const animation_ops::FramePlace& place : animation_ops::everyFrame(s.animation))
        out.push_back(place.frame().layers);
    return out;
}

bool samePixels(const FrameNodes& a, const FrameNodes& b) {
    return std::ranges::equal(a, b, [](const LayerNode& m, const LayerNode& n) {
        const auto& tiles = m.pixels.tiles();
        return tiles.size() == n.pixels.tiles().size() && samePixels(m.children, n.children) &&
               std::ranges::all_of(tiles, [&](const auto& t) {
                   const auto other = n.pixels.tiles().find(t.first);
                   return other != n.pixels.tiles().end() && other->second->px == t.second->px;
               });
    });
}

DocumentContent reopened(const QString& path) {
    QFile file(path);
    EXPECT_TRUE(file.open(QIODevice::ReadOnly));
    FileResult<LoadedDocument> back = DoodleFormat().read(file);
    EXPECT_TRUE(back.ok());
    return back.ok() ? std::move(back.value().content) : DocumentContent{};
}

enum class CompositeIs {
    None,
    Closed,
    Open
};

class CanvasMemoryStop : public ::testing::TestWithParam<CompositeIs> {};

}

// An animation just opened, one of its later frames far heavier than the memory left: the edit stops before it, and the canvas, its
// undo, its changed mark, what is held and what it saves are as they were.
TEST_P(CanvasMemoryStop, HeavyUnreadFrameStops) {
    const QTemporaryDir folder;
    const std::shared_ptr<FrameStore> store = FrameStore::make(folder.path());
    store->setBudget(2000 * kMB);
    FrameStore::setShared(store);
    const QSize canvas(1500, 1500), size(2500, 2500);
    constexpr int kFrames = 12, kHeavy = 8, kHeavyLayers = 20;  // 20 × 48 MB at the new size
    const QString path = folder.filePath(QStringLiteral("animation.doodle"));
    {
        DocumentState s;
        s.layers = LayerStack(canvas);
        s.layers.insert(s.layers.makeRaster(QStringLiteral("Layer1")), kNoLayer, -1);
        s.current = s.layers.root().children.back().props.id;
        for (int i = 0; i < kFrames; ++i) {
            if (i > 0)
                ASSERT_TRUE(animation_ops::newFrame(s));
            paint(s.layers.find(s.current)->pixels, QRect(100 * i, 50, 90, 90));
            for (int l = 1; i == kHeavy && l < kHeavyLayers; ++l) {
                LayerNode n = s.layers.makeRaster(s.layers.nextLayerName());
                n.pixels.fill(QColor(10 * l, 90, 40));
                s.layers.insert(std::move(n), kNoLayer, -1);
            }
        }
        DocumentContent content;
        content.state = std::move(s);
        Document made(std::move(content));
        if (GetParam() != CompositeIs::None)
            ASSERT_TRUE(made.makeComposite({{0, 2}, {0, 3}}));
        ASSERT_TRUE(made.goToBeat(0));
        ASSERT_TRUE(DoodleFormat::saveKeepingFrames(made.content(), path).ok());
    }
    DocumentContent content = reopened(path);
    content.state.selection = selection::marquee(canvas, QPoint(10, 10), QPoint(400, 300));
    Document doc(std::move(content));
    if (GetParam() == CompositeIs::Open)
        ASSERT_TRUE(doc.openComposite(doc.animation().composites.front()->id));
    store->waitForWork();

    const DocumentState before = doc.state();
    const std::vector<FrameHandle> frames = handlesOf(before);
    const auto heavy = std::ranges::find_if(frames, [](const FrameHandle& h) { return h && h->nodeCount() == kHeavyLayers; });
    ASSERT_NE(heavy, frames.end());
    ASSERT_FALSE((*heavy)->inMemory()) << "it waits in the file";
    store->giveWay();
    const std::int64_t whole = store->wholeBytes();
    const auto newTiles = [&](const Painted& painted) { return painted.scaledBytes(size); };
    {
        const MemorySetTo memory(stroke_memory::heldBytes() + 500 * kMB);
        canvas_memory::Left left;
        EXPECT_EQ(left.whyNot(canvas_memory::CanvasNeeds(before).total(size, newTiles)), QString()) << "the dialog can't know";
        canvas_memory::FrameCheck check(before, size, newTiles);
        int asked = 0;
        const EditResult<> done = doc.scaleImage(size, transform::ScaleFilter::Bicubic, 300.0, {}, [&](const DocumentState& frame) {
            ++asked;
            return check.fits(frame);
        });
        ASSERT_FALSE(done);
        EXPECT_EQ(done.error(), EditError::Cancelled);
        EXPECT_FALSE(check.whyNot().isEmpty());
        EXPECT_GT(asked, 1) << "lighter frames were scaled before it";
    }
    EXPECT_EQ(handlesOf(doc.state()), frames);
    EXPECT_TRUE(samePixels(doc.state().layers.root().children, before.layers.root().children));
    EXPECT_EQ(doc.size(), canvas);
    EXPECT_EQ(doc.resolution(), before.resolution);
    ASSERT_TRUE(doc.state().selection);
    EXPECT_EQ(doc.state().selection->bounds(true), before.selection->bounds(true));
    EXPECT_EQ(doc.undoStack()->count(), 0);
    EXPECT_FALSE(doc.isModified());
    EXPECT_EQ(doc.openCompositeId() != 0, GetParam() == CompositeIs::Open);
    store->waitForWork();
    store->giveWay();
    EXPECT_LE(store->wholeBytes(), whole) << "the frames scaled so far are gone";

    const QString again = folder.filePath(QStringLiteral("again.doodle"));
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(doc.content(), again).ok());
    const std::vector<FrameHandle> first = handlesOf(reopened(path).state), second = handlesOf(reopened(again).state);
    ASSERT_EQ(first.size(), second.size());
    for (std::size_t i = 0; i < first.size(); ++i) {
        ASSERT_EQ(first[i] == nullptr, second[i] == nullptr) << i;
        if (first[i])
            EXPECT_TRUE(samePixels(*first[i]->read(), *second[i]->read())) << i;
    }
    FrameStore::setShared(nullptr);
}

INSTANTIATE_TEST_SUITE_P(Composites, CanvasMemoryStop, ::testing::Values(CompositeIs::None, CompositeIs::Closed, CompositeIs::Open));

// A frame the store has packed and let go of counts by where its tiles are, without being read back.
TEST(CanvasMemory, PackedFramesCount) {
    const QTemporaryDir folder;
    const std::shared_ptr<FrameStore> store = FrameStore::make(folder.path());
    FrameStore::setShared(store);
    const QSize canvas(320, 256), twice(640, 512);
    DocumentState s;
    s.layers = LayerStack(canvas);
    s.layers.insert(s.layers.makeRaster(QStringLiteral("Layer1")), kNoLayer, -1);
    s.current = s.layers.root().children.back().props.id;
    s.layers.find(s.current)->pixels.fill(Qt::blue);
    ASSERT_TRUE(animation_ops::newFrame(s));
    const auto needs = [&] {
        return canvas_memory::CanvasNeeds(s).total(twice, [&](const Painted& painted) { return painted.scaledBytes(twice); });
    };
    const FrameHandle frame = s.animation.tracks.front().frames.front().layers;
    ASSERT_TRUE(frame);
    store->letGo(frame);
    ASSERT_FALSE(frame->inMemory());
    const std::int64_t packed = needs();
    EXPECT_FALSE(frame->inMemory()) << "counted without reading it";
    const std::int64_t oneFrame = 10 * 8 * std::int64_t(sizeof(Tile));  // twice the size, in tiles
    EXPECT_GE(packed, oneFrame);
    const FrameLease held = frame->read();
    EXPECT_GE(needs(), packed) << "painted all over, so the same, and what the frame itself may give way";
    FrameStore::setShared(nullptr);
}

// An animation's onion skins and faded tracks are drawn in a second picture beside the canvas's own: both count, with the smaller copies
// a zoomed-out view keeps, whether its frames are in memory or wait in a file. So does a faded track of one frame.
TEST(CanvasMemory, BothPicturesCount) {
    const QSize canvas(600, 400), size(3600, 2400);  // a picture far larger than what the count allows for working memory
    const auto expectCounted = [&](const DocumentState& s, const char* what) {
        const std::int64_t counted =
            canvas_memory::CanvasNeeds(s).total(size, [&](const Painted& painted) { return painted.scaledBytes(size); });
        DocumentContent content;
        content.state = s;
        Document doc(std::move(content));
        const std::int64_t old = doc.projection().sizeInBytes();
        ASSERT_TRUE(doc.scaleImage(size, transform::ScaleFilter::Bilinear)) << what;
        ASSERT_TRUE(doc.hasUnderlay()) << what;
        std::int64_t held = doc.projection().sizeInBytes() + doc.displayImage().sizeInBytes();
        ASSERT_NE(doc.projection().constBits(), doc.displayImage().constBits()) << what;
        for (int level = 1; level <= 3; ++level)
            held += doc.reducedDisplayImage(level).sizeInBytes();
        EXPECT_GE(counted, held - old) << what;
    };
    DocumentState one;
    one.layers = LayerStack(canvas);
    one.layers.insert(one.layers.makeRaster(QStringLiteral("Layer1")), kNoLayer, -1);
    one.current = one.layers.root().children.back().props.id;
    paint(one.layers.find(one.current)->pixels, QRect(10, 10, 20, 20));
    DocumentState onion = one;
    ASSERT_TRUE(animation_ops::newFrame(onion));
    expectCounted(onion, "onion skins");

    DocumentState faded = onion;
    faded.animation.view.onionSkin = false;
    faded.animation.tracks.front().opacity = 50;
    expectCounted(faded, "a faded track");

    DocumentState waiting = onion;
    for (AnimationFrame& f : waiting.animation.tracks.front().frames)
        if (f.layers)
            f.layers = FrameLayers::fromFile(*f.layers->outline(), true, [](const FrameNodes& outline) { return std::optional(outline); });
    expectCounted(waiting, "frames in a file");

    DocumentState single = faded;
    ASSERT_TRUE(animation_ops::deleteFrames(single, {0}));
    ASSERT_EQ(single.animation.tracks.front().frameCount(), 1);
    expectCounted(single, "one faded frame");
}
