#include "core/layers/BlendOps.h"
#include "core/document/Document.h"
#include "core/document/Projection.h"
#include "core/layers/Compositor.h"

#include <gtest/gtest.h>

#include <random>
#include <string>

using namespace doodlebold;

namespace {

QImage render(const LayerStack& s, const QColor& paper = Qt::white) {
    QImage out(s.size(), QImage::Format_RGBA8888_Premultiplied);
    Compositor::renderOpaque(s, QRect(QPoint(0, 0), s.size()), paper, &out);
    return out;
}

LayerId addFilled(LayerStack& s, const QColor& c, LayerId parent = kNoLayer) {
    LayerNode n = s.makeRaster(s.nextLayerName());
    n.pixels.fill(c);
    return s.insert(std::move(n), parent, -1);
}

}

TEST(Compositor, EmptyStackShowsPaper) {
    LayerStack s(QSize(70, 70));
    EXPECT_EQ(render(s, QColor(10, 20, 30)).pixel(69, 69), qRgb(10, 20, 30));
}

TEST(Compositor, NormalOpacityAndVisibility) {
    LayerStack s(QSize(16, 16));
    addFilled(s, QColor(0, 0, 255));
    const LayerId top = addFilled(s, QColor(255, 0, 0));
    s.find(top)->props.opacity = 50;
    EXPECT_EQ(render(s).pixel(3, 3), qRgb(128, 0, 128));
    s.find(top)->props.visible = false;
    EXPECT_EQ(render(s).pixel(3, 3), qRgb(0, 0, 255));
}

TEST(Compositor, ClippingLayerOnlyShowsOverItsBase) {
    LayerStack s(QSize(64, 64));
    LayerNode base = s.makeRaster(QStringLiteral("base"));
    base.pixels.fill(QRect(0, 0, 32, 64), QColor(0, 0, 255));
    s.insert(std::move(base), kNoLayer, -1);
    const LayerId clip = addFilled(s, QColor(255, 0, 0));
    s.find(clip)->props.clipping = true;
    const QImage out = render(s);
    EXPECT_EQ(out.pixel(10, 10), qRgb(255, 0, 0));
    EXPECT_EQ(out.pixel(50, 10), qRgb(255, 255, 255));
}

// In a folder, a layer clipped to a base that has no tile somewhere shows nothing there, and where the base has paint shows over
// it, past an empty layer of the folder and an empty tile of the clipped layer: the buffers made only when a layer has a tile.
TEST(Compositor, FolderClipsAcrossEmptyTiles) {
    LayerStack s(QSize(3 * Tile::kSize, Tile::kSize));
    const LayerId folder = s.insert(s.makeFolder(QStringLiteral("F")), kNoLayer, -1);
    s.insert(s.makeRaster(QStringLiteral("empty")), folder, -1);
    LayerNode base = s.makeRaster(QStringLiteral("base"));
    base.pixels.fill(QRect(0, 0, 2 * Tile::kSize, Tile::kSize), QColor(0, 0, 255));
    s.insert(std::move(base), folder, -1);
    LayerNode clip = s.makeRaster(QStringLiteral("clip"));
    clip.pixels.fill(QRect(Tile::kSize, 0, 2 * Tile::kSize, Tile::kSize), QColor(255, 0, 0));
    clip.props.clipping = true;
    s.insert(std::move(clip), folder, -1);
    const QImage out = render(s);
    EXPECT_EQ(out.pixel(10, 10), qRgb(0, 0, 255)) << "the base, where the clipped layer has no tile";
    EXPECT_EQ(out.pixel(Tile::kSize + 10, 10), qRgb(255, 0, 0)) << "the clipped layer over its base";
    EXPECT_EQ(out.pixel(2 * Tile::kSize + 10, 10), qRgb(255, 255, 255)) << "no base: nothing of the clipped layer";
}

TEST(Compositor, PassThroughFolderMatchesFlatLayers) {
    LayerStack flat(QSize(8, 8)), folded(QSize(8, 8));
    addFilled(flat, QColor(30, 160, 90));
    const LayerId t1 = addFilled(flat, QColor(220, 40, 10, 200));
    flat.find(t1)->props.mode = BlendMode::Screen;
    addFilled(folded, QColor(30, 160, 90));
    const LayerId f = folded.insert(folded.makeFolder(QStringLiteral("F")), kNoLayer, -1);
    folded.find(f)->props.mode = BlendMode::PassThrough;
    const LayerId t2 = addFilled(folded, QColor(220, 40, 10, 200), f);
    folded.find(t2)->props.mode = BlendMode::Screen;
    EXPECT_EQ(render(flat).pixel(1, 1), render(folded).pixel(1, 1));
}

TEST(Compositor, FlattenOfOneNormalLayerIsTheLayer) {
    LayerStack s(QSize(70, 70));
    const LayerId a = addFilled(s, QColor(12, 34, 56, 78));
    const TiledImage flat = Compositor::flatten({s.find(a)}, s.size());
    EXPECT_EQ(flat.pixel(69, 69), s.find(a)->pixels.pixel(69, 69));
}

TEST(BlendOps, ClearSourceKeepsBackdrop) {
    for (int m = 1; m < kBlendModeCount; ++m) {
        float dst[4] = {0.3f, 0.2f, 0.1f, 0.6f};
        const float src[4] = {0, 0, 0, 0};
        blend::blendSpan(static_cast<BlendMode>(m), src, 1.0f, dst, 1);
        EXPECT_FLOAT_EQ(dst[0], 0.3f) << blendModeInfo(static_cast<BlendMode>(m)).uiName;
        EXPECT_FLOAT_EQ(dst[3], 0.6f);
    }
}

TEST(BlendOps, OpaqueOverClearShowsSource) {
    for (int m = 1; m < kBlendModeCount; ++m) {
        float dst[4] = {0, 0, 0, 0};
        const float src[4] = {0.25f, 0.5f, 0.75f, 1.0f};
        blend::blendSpan(static_cast<BlendMode>(m), src, 1.0f, dst, 1);
        EXPECT_NEAR(dst[1], 0.5f, 1e-6) << blendModeInfo(static_cast<BlendMode>(m)).uiName;
        EXPECT_FLOAT_EQ(dst[3], 1.0f);
    }
}

namespace {
SelectionMask uniformMask(const QSize& size, int value) {
    SelectionMask m(size);
    const std::vector<std::uint16_t> row(std::size_t(size.width()), static_cast<std::uint16_t>(value));
    for (int y = 0; y < size.height(); ++y)
        m.writeRow(y, 0, size.width(), row.data());
    m.squeeze();
    return m;
}
}

TEST(Compositor, MaskActsLikeAlpha) {
    LayerStack s(QSize(8, 8));
    addFilled(s, QColor(0, 0, 255));
    const LayerId top = addFilled(s, QColor(255, 0, 0));
    s.find(top)->mask = uniformMask(s.size(), SelectionMask::kOne);
    EXPECT_EQ(render(s).pixel(2, 2), qRgb(255, 0, 0));
    s.find(top)->mask = uniformMask(s.size(), 0);
    EXPECT_EQ(render(s).pixel(2, 2), qRgb(0, 0, 255));
    s.find(top)->mask = uniformMask(s.size(), SelectionMask::kOne / 2);
    s.find(top)->props.opacity = 100;
    const QRgb half = render(s).pixel(2, 2);
    s.find(top)->mask.reset();
    s.find(top)->props.opacity = 50;
    const QRgb byOpacity = render(s).pixel(2, 2);
    EXPECT_NEAR(qRed(half), qRed(byOpacity), 1);
    EXPECT_NEAR(qBlue(half), qBlue(byOpacity), 1);
}

// A Normal folder blends its layers with nothing inside it, so a Screen layer in it lands on the backdrop as a Normal one would.
TEST(Compositor, NormalFolderIsolatesModes) {
    LayerStack folded(QSize(8, 8)), plain(QSize(8, 8));
    addFilled(folded, QColor(30, 160, 90));
    const LayerId f = folded.insert(folded.makeFolder(QStringLiteral("F")), kNoLayer, -1);
    folded.find(addFilled(folded, QColor(220, 40, 10), f))->props.mode = BlendMode::Screen;
    addFilled(plain, QColor(30, 160, 90));
    addFilled(plain, QColor(220, 40, 10));
    EXPECT_EQ(render(folded).pixel(1, 1), render(plain).pixel(1, 1));
}

// A Pass Through folder at half opacity fades from what lies below it to what its layers make of it.
TEST(Compositor, PassThroughOpacityCrossFades) {
    LayerStack s(QSize(8, 8));
    addFilled(s, QColor(0, 0, 0));
    const LayerId f = s.insert(s.makeFolder(QStringLiteral("F")), kNoLayer, -1);
    s.find(f)->props.mode = BlendMode::PassThrough;
    s.find(addFilled(s, QColor(200, 100, 50), f))->props.mode = BlendMode::Screen;
    s.find(f)->props.opacity = 50;
    EXPECT_EQ(render(s).pixel(1, 1), qRgb(100, 50, 25));
}

// A mask mixes Brighten's finished result with the backdrop: half the mask gives halfway to the full result, where half the
// layer's alpha would add half the lightness and clip at white (255).
TEST(Compositor, MaskMixesBrightenResult) {
    LayerStack s(QSize(8, 8));
    addFilled(s, QColor(192, 192, 192));
    const LayerId top = addFilled(s, QColor(128, 128, 128));
    s.find(top)->props.mode = BlendMode::Brighten;
    s.find(top)->mask = uniformMask(s.size(), SelectionMask::kOne / 2);
    EXPECT_NEAR(qRed(render(s).pixel(2, 2)), 224, 1);
}

// A clipped Overlay layer works on its base's own colour, within the base's alpha, whatever lies below the base.
TEST(Compositor, ClippedLayerKeepsItsMode) {
    LayerStack s(QSize(8, 8));
    addFilled(s, QColor(192, 192, 192, 128));
    s.find(addFilled(s, QColor(64, 64, 64)))->props.clipping = true;
    s.find(s.root().children.back().props.id)->props.mode = BlendMode::Overlay;
    // Overlay of 64 on 192 is 161, laid at half alpha over the white paper.
    EXPECT_NEAR(qRed(render(s).pixel(2, 2)), (161 + 255 + 1) / 2, 1);
}

// The zoomed-out composite at level 0 is the full-size one: modes, masks, clipping and Pass Through go the same way in both.
TEST(Compositor, ReducedMatchesFullAtLevelZero) {
    LayerStack s(QSize(64, 64));
    addFilled(s, QColor(90, 140, 200));
    const LayerId f = s.insert(s.makeFolder(QStringLiteral("F")), kNoLayer, -1);
    s.find(f)->props.mode = BlendMode::PassThrough;
    s.find(f)->props.opacity = 70;
    const LayerId shine = addFilled(s, QColor(120, 60, 30, 180), f);
    s.find(shine)->props.mode = BlendMode::Brighten;
    s.find(shine)->mask = uniformMask(s.size(), SelectionMask::kOne / 3);
    const LayerId clip = addFilled(s, QColor(250, 10, 90, 200), f);
    s.find(clip)->props.clipping = true;
    s.find(clip)->props.mode = BlendMode::Overlay;
    const CanvasBackground paper;
    QImage full(s.size(), QImage::Format_RGBA8888_Premultiplied), reduced(full);
    Compositor::renderDisplayTiles(s, {QPoint(0, 0)}, paper, &full);
    Compositor::renderDisplayTilesReduced(s, {QPoint(0, 0)}, paper, 0, &reduced);
    EXPECT_EQ(full, reduced);
}

// An area brings only its tiles of the full-size image up to date, so the canvas's catch-up can go a band at a time; the rest come
// with the next call, and the image ends as a fresh one does.
TEST(Projection, AnAreaBringsOnlyItsTilesUpToDate) {
    const QSize size(300, 200);
    const CanvasBackground paper = CanvasBackground::fromPaper(Qt::white);
    LayerStack s(size);
    const LayerId layer = addFilled(s, QColor(0, 0, 255));
    Projection kept(size, paper);
    const QRgb blue = kept.image(s).pixel(10, 150);
    QImage red(size, QImage::Format_ARGB32);
    red.fill(QColor(255, 0, 0));
    s.find(layer)->pixels.writeImage(red, {0, 0});
    kept.invalidate(QRect(QPoint(0, 0), size));
    const QRect band(0, 0, size.width(), 64);
    EXPECT_EQ(kept.image(s, band).pixel(10, 10), qRgb(255, 0, 0));
    EXPECT_EQ(kept.image(s, band).pixel(10, 150), blue) << "a tile outside the band waits";
    Projection fresh(size, paper);
    EXPECT_EQ(kept.image(s), fresh.image(s));
}

// A picture assigned stays shared until one side writes. The projection's first recomposite then copies it, and leaves the picture it
// was given as it was; what it shows is what a fresh projection shows.
TEST(Projection, AssignSharesUntilWritten) {
    const QSize size(300, 200);
    const CanvasBackground paper = CanvasBackground::fromPaper(Qt::white);
    LayerStack s(size);
    const LayerId layer = addFilled(s, QColor(0, 0, 255));
    Projection given(size, paper);
    const QImage picture = given.image(s);
    const QImage before = picture.copy();
    Projection kept(size, paper);
    kept.assign(picture);
    EXPECT_EQ(kept.image(s).constBits(), picture.constBits()) << "shared, not copied";
    QImage red(50, 40, QImage::Format_ARGB32);
    red.fill(QColor(255, 0, 0));
    const QPoint at(100, 70);
    s.find(layer)->pixels.writeImage(red, at);
    kept.invalidate(QRect(at, red.size()));
    EXPECT_NE(kept.image(s).constBits(), picture.constBits()) << "copied when written";
    EXPECT_EQ(picture, before);
    Projection fresh(size, paper);
    EXPECT_EQ(kept.image(s), fresh.image(s));
}

// A projection keeps each zoomed-out level it was asked for: coming back to one, or bringing it up to date a band at a time, it shows
// what a fresh one does.
TEST(Projection, ReturningLevelMatchesFresh) {
    const QSize size(300, 200);
    const CanvasBackground paper = CanvasBackground::fromPaper(Qt::white);
    LayerStack s(size);
    const LayerId layer = addFilled(s, QColor(0, 0, 255, 128));
    Projection kept(size, paper);
    kept.reducedImage(s, 2);
    kept.reducedImage(s, 3);
    QImage red(50, 40, QImage::Format_ARGB32);
    red.fill(QColor(255, 0, 0));
    const QPoint at(100, 70);
    s.find(layer)->pixels.writeImage(red, at);
    kept.invalidate(QRect(at, red.size()));
    const QRect band(0, 0, size.width(), 64);
    kept.reducedImage(s, 1, band);
    for (const int level : {2, 3, 1}) {
        Projection fresh(size, paper);
        EXPECT_EQ(kept.reducedImage(s, level), fresh.reducedImage(s, level)) << level;
    }
}

namespace {

// Sizes whose last block is part off the canvas, as 12033 x 12021 is at 16 (1 and 5 pixels left over), and one that ends on a block.
const QSize kEdgeSizes[] = {{81, 69}, {16 * 7 + 1, 16 * 5 + 5}, {130, 67}, {128, 128}};

// Every pixel of `reduced` that isn't `want`, as "(x, y)" for a failure message, the first few.
std::string pixelsOtherThan(const QImage& reduced, QRgb want) {
    std::string out;
    int count = 0;
    for (int y = 0; y < reduced.height(); ++y)
        for (int x = 0; x < reduced.width(); ++x)
            if (reduced.pixel(x, y) != want && count++ < 6)
                out += " (" + std::to_string(x) + ", " + std::to_string(y) + ") " + QColor(reduced.pixel(x, y)).name().toStdString();
    return count == 0 ? out : std::to_string(count) + " pixels:" + out;
}

}

// A layer filled flat shows flat at every zoomed-out level, its last row and column too, where a block is part off the canvas:
// that block is the average of the canvas pixels in it, not of the whole block with the paper filling what lies past the edge.
TEST(Projection, EdgeRowAveragesCanvas) {
    for (const QSize& size : kEdgeSizes) {
        LayerStack s(size);
        addFilled(s, QColor(0, 68, 71));
        const QRgb want = render(s).pixel(0, 0);
        for (int level = 1; level <= 6; ++level) {
            Projection projection(size, CanvasBackground::fromPaper(Qt::white));
            EXPECT_EQ(pixelsOtherThan(projection.reducedImage(s, level), want), "")
                << size.width() << " x " << size.height() << ", level " << level;
        }
    }
}

// What a layer keeps past the canvas's edge is left out of the last blocks: they show the canvas's own pixels.
TEST(Projection, LevelSkipsPastTheEdge) {
    for (const QSize& size : kEdgeSizes) {
        LayerStack s(size);
        const LayerId layer = addFilled(s, QColor(0, 68, 71));
        const QRgb want = render(s).pixel(0, 0);
        QImage past(Tile::kSize, Tile::kSize, QImage::Format_ARGB32);
        past.fill(QColor(255, 0, 0));
        s.find(layer)->pixels.writeImage(past, QPoint(size.width(), 0));
        s.find(layer)->pixels.writeImage(past, QPoint(0, size.height()));
        for (int level = 1; level <= 6; ++level) {
            Projection projection(size, CanvasBackground::fromPaper(Qt::white));
            EXPECT_EQ(pixelsOtherThan(projection.reducedImage(s, level), want), "")
                << size.width() << " x " << size.height() << ", level " << level;
        }
    }
}

// A mask is 0 past the canvas's edge: over all of the canvas, it leaves the last blocks as covered as the rest.
TEST(Projection, LevelMaskCoversLastBlocks) {
    for (const QSize& size : kEdgeSizes) {
        LayerStack s(size);
        const LayerId layer = addFilled(s, QColor(0, 68, 71));
        s.find(layer)->mask = uniformMask(size, SelectionMask::kOne);
        const QRgb want = render(s).pixel(0, 0);
        for (int level = 1; level <= 6; ++level) {
            Projection projection(size, CanvasBackground::fromPaper(Qt::white));
            EXPECT_EQ(pixelsOtherThan(projection.reducedImage(s, level), want), "")
                << size.width() << " x " << size.height() << ", level " << level;
        }
    }
}

// changedArea: what a layer edit has to composite again. Patches, not fills, so every layer's bounds differ from its neighbours'.
namespace {

const QSize kChangedCanvas(256, 256);
const QRect kPatchA(0, 0, 100, 100);
const QRect kPatchB(60, 60, 100, 100);
const QRect kPatchC(150, 150, 90, 90);

LayerId addPatch(LayerStack& s, const QRect& r, LayerId parent = kNoLayer, int index = -1) {
    LayerNode n = s.makeRaster(s.nextLayerName());
    n.pixels.fill(r, QColor(200, 40, 90, 180));
    return s.insert(std::move(n), parent, index);
}

LayerId addEmpty(LayerStack& s, LayerId parent, int index) {
    return s.insert(s.makeRaster(s.nextLayerName()), parent, index);
}

QRect boundsOf(const LayerStack& s, LayerId id) {
    return s.find(id)->pixels.contentBounds();
}

}

TEST(ChangedArea, EmptyLayerChangesNothing) {
    LayerStack before(kChangedCanvas);
    addPatch(before, kPatchA);
    addPatch(before, kPatchB);
    LayerStack after = before;
    addEmpty(after, kNoLayer, 0);
    EXPECT_TRUE(changedArea(before, after).isEmpty());
    EXPECT_TRUE(changedArea(after, before).isEmpty());
}

TEST(ChangedArea, PaintedLayerChangesItsBounds) {
    LayerStack before(kChangedCanvas);
    addPatch(before, kPatchA);
    addPatch(before, kPatchB);
    LayerStack after = before;
    const LayerId added = addPatch(after, kPatchC, kNoLayer, 0);
    EXPECT_EQ(changedArea(before, after), boundsOf(after, added));
    EXPECT_EQ(changedArea(after, before), boundsOf(after, added));
}

TEST(ChangedArea, SwapChangesOnlyBoth) {
    LayerStack before(kChangedCanvas);
    const LayerId a = addPatch(before, kPatchA);
    const LayerId b = addPatch(before, kPatchB);
    addPatch(before, kPatchC);
    LayerStack after = before;
    ASSERT_TRUE(after.move(a, kNoLayer, 1));
    EXPECT_EQ(changedArea(before, after), boundsOf(before, a) | boundsOf(before, b));
}

TEST(ChangedArea, MoveIntoFolderChangesBounds) {
    LayerStack before(kChangedCanvas);
    const LayerId folder = before.insert(before.makeFolder(QStringLiteral("F")), kNoLayer, -1);
    addPatch(before, kPatchC, folder);
    addPatch(before, kPatchA);
    const LayerId moved = addPatch(before, kPatchB);
    LayerStack after = before;
    ASSERT_TRUE(after.move(moved, folder, 0));
    EXPECT_EQ(changedArea(before, after), boundsOf(before, moved));
}

TEST(ChangedArea, FolderReorderChangesSwapped) {
    LayerStack before(kChangedCanvas);
    addPatch(before, kPatchA);
    const LayerId folder = before.insert(before.makeFolder(QStringLiteral("F")), kNoLayer, -1);
    const LayerId p = addPatch(before, kPatchB, folder);
    const LayerId q = addPatch(before, kPatchC, folder);
    LayerStack after = before;
    ASSERT_TRUE(after.move(q, folder, 0));
    EXPECT_EQ(changedArea(before, after), boundsOf(before, p) | boundsOf(before, q));
}

// The clipped layer vanishes: it now clips onto an empty layer, though no layer it was drawn with moved.
TEST(ChangedArea, EmptyBetweenClipChangesIt) {
    LayerStack before(kChangedCanvas);
    addPatch(before, kPatchA);
    const LayerId clipped = addPatch(before, kPatchB);
    before.find(clipped)->props.clipping = true;
    LayerStack after = before;
    addEmpty(after, kNoLayer, 1);
    EXPECT_EQ(changedArea(before, after), boundsOf(before, clipped));
    EXPECT_EQ(changedArea(after, before), boundsOf(before, clipped));
}

// The first layer of a folder is drawn as an ordinary layer though it clips; with a layer under it, it clips onto that.
TEST(ChangedArea, EmptyUnderClipChangesIt) {
    LayerStack before(kChangedCanvas);
    const LayerId clipping = addPatch(before, kPatchB);
    before.find(clipping)->props.clipping = true;
    LayerStack after = before;
    addEmpty(after, kNoLayer, 0);
    EXPECT_EQ(changedArea(before, after), boundsOf(before, clipping));
}

TEST(ChangedArea, DeletingBaseChangesClipped) {
    LayerStack before(kChangedCanvas);
    addPatch(before, QRect(QPoint(0, 0), kChangedCanvas));
    const LayerId base = addPatch(before, kPatchA);
    const LayerId clipped = addPatch(before, kPatchC);
    before.find(clipped)->props.clipping = true;
    LayerStack after = before;
    after.take(base);
    EXPECT_EQ(changedArea(before, after), boundsOf(before, base) | boundsOf(before, clipped));
}

// The layers clipped above the one that stops clipping clip onto it now, not onto the run's base, which reaches further.
TEST(ChangedArea, UnclippingChangesAbove) {
    LayerStack before(kChangedCanvas);
    addPatch(before, QRect(0, 0, 200, 200));
    const LayerId middle = addPatch(before, QRect(0, 0, 30, 30));
    const LayerId top = addPatch(before, QRect(100, 100, 100, 100));
    before.find(middle)->props.clipping = true;
    before.find(top)->props.clipping = true;
    LayerStack after = before;
    after.find(middle)->props.clipping = false;
    EXPECT_EQ(changedArea(before, after), boundsOf(before, middle) | boundsOf(before, top));
}

// After any layer edit, its undo and its redo, the document's picture is the one composited from scratch: what changedArea leaves
// out really didn't change. The picture is brought up to date before each edit, so only the edit's own area is composited again.
TEST(ChangedArea, PictureMatchesFromScratch) {
    constexpr std::uint32_t kSeed = 20261210;  // any fixed seed: the edits are the same on every run
    constexpr int kEdits = 300;                // enough for every kind of edit to meet clipping runs and folders many times
    const QSize canvas(320, 256);
    Document doc(canvas, Qt::white);
    std::mt19937 random(kSeed);
    const auto pick = [&random](int n) { return static_cast<int>(random() % static_cast<std::uint32_t>(n)); };
    const auto anyLayer = [&] {
        const auto order = doc.layers().displayOrder();
        return order.empty() ? kNoLayer : order[static_cast<std::size_t>(pick(static_cast<int>(order.size())))]->props.id;
    };
    const auto anyFolder = [&] {
        std::vector<LayerId> folders{kNoLayer};
        for (const LayerNode* n : doc.layers().displayOrder())
            if (n->isFolder())
                folders.push_back(n->props.id);
        return folders[static_cast<std::size_t>(pick(static_cast<int>(folders.size())))];
    };
    const auto expectFromScratch = [&](const char* when, int edit) {
        Projection fresh(doc.size(), doc.background());
        ASSERT_EQ(doc.projection(), fresh.image(doc.layers())) << when << " edit " << edit;
    };
    enum Edit {
        Paint,
        AddEmpty,
        AddFolder,
        Delete,
        Move,
        Reorder,
        ToggleClipping,
        kEditKinds
    };
    for (int i = 0; i < kEdits; ++i) {
        doc.projection();
        doc.setCurrentLayer(anyLayer());
        bool done = false;
        switch (pick(kEditKinds)) {
        case Paint: {
            TiledImage pixels(canvas);
            const QRect r(pick(canvas.width()), pick(canvas.height()), 1 + pick(canvas.width()), 1 + pick(canvas.height()));
            pixels.fill(r, QColor(pick(256), pick(256), pick(256), 1 + pick(255)));
            done = bool(doc.addImageLayer(std::move(pixels), QStringLiteral("patch")));
            break;
        }
        case AddEmpty: done = bool(doc.addLayer()); break;
        case AddFolder: done = bool(doc.addFolder()); break;
        case Delete: done = doc.layers().layerCount() > 1 && bool(doc.deleteLayer(anyLayer())); break;
        case Move: {
            const LayerId parent = anyFolder();
            const LayerNode* folder = parent ? doc.layers().find(parent) : &doc.layers().root();
            done = bool(doc.moveLayer(anyLayer(), parent, pick(static_cast<int>(folder->children.size()) + 1)));
            break;
        }
        case Reorder:
            if (const LayerId id = anyLayer()) {
                const LayerNode* folder = doc.layers().parentOf(id);
                done = bool(doc.moveLayer(id, folder->props.id, pick(static_cast<int>(folder->children.size()))));
            }
            break;
        case ToggleClipping:
            if (const LayerId id = anyLayer()) {
                LayerProps props = doc.layer(id)->props;
                props.clipping = !props.clipping;
                done = bool(doc.setLayerProps(id, props));
            }
            break;
        }
        if (!done)
            continue;
        expectFromScratch("after", i);
        doc.projection();
        ASSERT_TRUE(doc.undo());
        expectFromScratch("undone", i);
        doc.projection();
        ASSERT_TRUE(doc.redo());
        expectFromScratch("redone", i);
    }
}
