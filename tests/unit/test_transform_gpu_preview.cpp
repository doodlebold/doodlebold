#include "core/document/TransformSession.h"
#include "core/layers/Compositor.h"
#include "core/selection/SelectionOps.h"

#include <QPainter>
#include <QRandomGenerator>

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <utility>

using namespace doodlebold;
using H = TransformSession::Handle;

namespace {

const QSize kCanvas(300, 200);

void redSquare(Document& doc) {
    doc.paintTarget(doc.currentLayerId()).value()->fill(QRect(100, 60, 40, 40), Qt::red);
    doc.notifyPixelsChanged(doc.currentLayerId(), QRect(100, 60, 40, 40));
}

std::shared_ptr<TransformSession> begin(Document& doc, TransformMode mode, const MarqueeOptions& o = MarqueeOptions{}) {
    auto s = TransformSession::beginTransform(doc, doc.currentLayerId(), mode, o);
    EXPECT_TRUE(s.ok());
    return s.value();
}

bool samePixels(const TiledImage& a, const TiledImage& b) {
    for (int y = 0; y < kCanvas.height(); ++y)
        for (int x = 0; x < kCanvas.width(); ++x)
            if (a.pixel(x, y) != b.pixel(x, y))
                return false;
    return true;
}

void dragInSteps(TransformSession& s, H handle, QPointF from, QPointF to, int steps = 6) {
    s.beginDrag(handle, from);
    for (int i = 1; i <= steps; ++i)
        s.dragTo(from + (to - from) * (double(i) / steps), {});
}

}

TEST(TransformSessionGpuPreview, DragSkipsCpuResample) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    auto s = begin(doc, TransformMode::Freeform);
    s->setGpuPreview(true);
    const std::uint64_t cpu = s->cpuPreviewCount();
    EXPECT_FALSE(s->gpuPreviewActive());

    dragInSteps(*s, H::Corner2, {140, 100}, {190, 150});
    EXPECT_EQ(s->cpuPreviewCount(), cpu);
    EXPECT_EQ(s->gpuPreviewSteps(), 6u);
    EXPECT_TRUE(s->gpuPreviewActive());
    EXPECT_EQ(s->floatingQuad().corner[2], QPointF(190, 150));
    s->takeDirty();
    EXPECT_TRUE(s->takeDirty().isEmpty());

    s->settlePreview();
    EXPECT_EQ(s->cpuPreviewCount(), cpu + 1);
    EXPECT_FALSE(s->gpuPreviewActive());
    EXPECT_FALSE(s->takeDirty().isEmpty());
    EXPECT_EQ(s->image().pixelColor(150, 110), QColor(Qt::red));

    s->dragTo({195, 155}, {});
    EXPECT_TRUE(s->gpuPreviewActive());
    EXPECT_EQ(s->cpuPreviewCount(), cpu + 1);
    s->endDrag();
    EXPECT_EQ(s->cpuPreviewCount(), cpu + 2);
    EXPECT_FALSE(s->gpuPreviewActive());
    EXPECT_EQ(s->image().pixelColor(150, 110), QColor(Qt::red));
}

// A warp's drag steps are drawn by the GPU too: only its grid moves until the drag pauses or ends.
TEST(TransformSessionGpuPreview, WarpDragSkipsCpuResample) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    auto s = begin(doc, TransformMode::Warp);
    s->setGpuPreview(true);
    const std::uint64_t cpu = s->cpuPreviewCount();
    const QPointF corner(140, 100);
    s->beginWarpDrag(s->warpHitTest(corner, 1.0), corner);
    for (int i = 1; i <= 6; ++i)
        s->dragTo(corner + QPointF(5, 4) * i, {});
    EXPECT_EQ(s->cpuPreviewCount(), cpu);
    EXPECT_EQ(s->gpuPreviewSteps(), 6u);
    EXPECT_TRUE(s->gpuPreviewActive());
    EXPECT_EQ(s->warp().point.back(), QPointF(170, 124));
    s->endDrag();
    EXPECT_EQ(s->cpuPreviewCount(), cpu + 1);
    EXPECT_FALSE(s->gpuPreviewActive());
    EXPECT_EQ(s->image().pixelColor(160, 115), QColor(Qt::red));
}

TEST(TransformSessionGpuPreview, WithoutTheOptInEveryStepResamples) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    auto s = begin(doc, TransformMode::Freeform);
    EXPECT_FALSE(s->gpuPreview());
    const std::uint64_t cpu = s->cpuPreviewCount();
    dragInSteps(*s, H::Corner2, {140, 100}, {190, 150});
    EXPECT_EQ(s->cpuPreviewCount(), cpu + 6);
    EXPECT_EQ(s->gpuPreviewSteps(), 0u);
    EXPECT_FALSE(s->gpuPreviewActive());
}

TEST(TransformSessionGpuPreview, StillClickNoResample) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    auto s = begin(doc, TransformMode::Freeform);
    s->setGpuPreview(true);
    const std::uint64_t cpu = s->cpuPreviewCount();
    s->beginDrag(H::Corner2, {140, 100});
    s->endDrag();
    EXPECT_EQ(s->cpuPreviewCount(), cpu);
}

TEST(TransformSessionGpuPreview, CpuPreviewMatchesNoGpu) {
    for (TransformMode mode : {TransformMode::Resize, TransformMode::Rotate, TransformMode::Freeform, TransformMode::Deform}) {
        Document a(kCanvas, Qt::white), b(kCanvas, Qt::white);
        redSquare(a);
        redSquare(b);
        auto cpu = begin(a, mode);
        auto gpu = begin(b, mode);
        gpu->setGpuPreview(true);
        dragInSteps(*cpu, H::Corner2, {140, 100}, {170, 125});
        dragInSteps(*gpu, H::Corner2, {140, 100}, {170, 125});
        cpu->endDrag();
        gpu->endDrag();
        EXPECT_EQ(cpu->quad(), gpu->quad());
        EXPECT_EQ(cpu->image(), gpu->image()) << int(mode);
    }
}

TEST(TransformSessionGpuPreview, ApplyMatchesDocument) {
    const QPointF to(175, 128);
    for (int perspective : {0, 50}) {
        Document ref(kCanvas, Qt::white), viaGpu(kCanvas, Qt::white), viaCpu(kCanvas, Qt::white);
        redSquare(ref);
        redSquare(viaGpu);
        redSquare(viaCpu);
        MarqueeOptions o;
        o.final = transform::Interpolation::Bicubic;
        o.perspective = perspective;
        auto g = begin(viaGpu, TransformMode::Freeform, o);
        g->setGpuPreview(true);
        auto c = begin(viaCpu, TransformMode::Freeform, o);
        dragInSteps(*g, H::Corner2, {140, 100}, to);
        g->settlePreview();
        g->dragTo(to + QPointF(3, 3), {});
        ASSERT_TRUE(g->gpuPreviewActive());
        const transform::Quad quad = g->quad();
        c->beginDrag(H::Corner2, {140, 100});
        c->dragTo(quad.corner[2], {});
        c->endDrag();
        ASSERT_EQ(c->quad(), quad);

        const int steps = ref.undoStack()->count();
        ASSERT_TRUE(g->commit());
        ASSERT_TRUE(c->commit());
        ASSERT_TRUE(ref.transformLayer(ref.currentLayerId(), quad, o.final, g->perspective()));
        EXPECT_TRUE(samePixels(viaGpu.currentLayer()->pixels, ref.currentLayer()->pixels)) << perspective;
        EXPECT_TRUE(samePixels(viaCpu.currentLayer()->pixels, ref.currentLayer()->pixels)) << perspective;
        EXPECT_EQ(viaGpu.undoStack()->count(), steps + 1);
    }
}

TEST(TransformSessionGpuPreview, MoveSessionsDragTheBoxToo) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    auto made = TransformSession::beginMove(doc, doc.currentLayerId(), MarqueeOptions{});
    ASSERT_TRUE(made.ok());
    const auto& s = made.value();
    s->setGpuPreview(true);
    const std::uint64_t cpu = s->cpuPreviewCount();
    dragInSteps(*s, H::Inside, {120, 80}, {150, 95}, 5);
    EXPECT_EQ(s->cpuPreviewCount(), cpu);
    EXPECT_TRUE(s->gpuPreviewActive());
    const transform::Quad q = s->floatingQuad();
    EXPECT_EQ(q.corner[0], QPointF(130, 75));
    EXPECT_EQ(q.corner[2], QPointF(170, 115));
    s->endDrag();
    EXPECT_EQ(s->image().pixelColor(135, 80), QColor(Qt::red));
    EXPECT_EQ(s->image().pixelColor(110, 70), QColor(Qt::white));
}

// A Move only shifts by whole pixels and never resamples, so its float is drawn in Nearest whatever the Dragging quality; a
// transform's in the Dragging quality, never above Preview and Final.
TEST(TransformSessionGpuPreview, MovesFloatInNearest) {
    MarqueeOptions o;
    o.dragging = transform::Interpolation::Lanczos3;
    o.preview = transform::Interpolation::Bicubic;
    {
        Document doc(kCanvas, Qt::white);
        redSquare(doc);
        auto moving = TransformSession::beginMove(doc, doc.currentLayerId(), o);
        ASSERT_TRUE(moving.ok());
        EXPECT_EQ(moving.value()->floatingQuality(), transform::Interpolation::Nearest);
    }
    for (const auto& [options, want] :
         {std::pair{o, transform::Interpolation::Bicubic}, std::pair{MarqueeOptions{}, MarqueeOptions{}.dragging}}) {
        Document doc(kCanvas, Qt::white);
        redSquare(doc);
        EXPECT_EQ(begin(doc, TransformMode::Resize, options)->floatingQuality(), want);
    }
}

TEST(TransformSessionGpuPreview, FloatHasBelowAndAbove) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    const LayerId base = doc.currentLayerId();
    ASSERT_TRUE(doc.addLayer());
    doc.paintTarget(doc.currentLayerId()).value()->fill(QRect(10, 10, 20, 20), Qt::blue);
    doc.notifyPixelsChanged(doc.currentLayerId(), QRect(10, 10, 20, 20));
    doc.setCurrentLayer(base);
    LayerProps props = doc.currentLayer()->props;
    props.opacity = 50;
    ASSERT_TRUE(doc.setLayerProps(base, props));

    auto s = begin(doc, TransformMode::Resize);
    EXPECT_FALSE(s->floatingPreviewReady());
    const FloatingPreview& f = s->floatingPreview();
    EXPECT_TRUE(s->floatingPreviewReady());
    EXPECT_EQ(f.box, QRect(100, 60, 40, 40));
    EXPECT_NEAR(f.opacity, 0.5, 1e-9);
    ASSERT_EQ(f.source.size(), QSize(40, 40));
    EXPECT_EQ(f.source.pixelColor(5, 5), QColor(Qt::red));
    ASSERT_EQ(f.below.size(), kCanvas);
    EXPECT_EQ(f.below.pixelColor(110, 70), QColor(Qt::white));
    EXPECT_EQ(f.below.pixelColor(15, 15), QColor(Qt::white));
    ASSERT_FALSE(f.above.isNull());
    EXPECT_EQ(f.above.pixelColor(15, 15), QColor(Qt::blue));
    EXPECT_EQ(f.above.pixelColor(110, 70).alpha(), 0);
}

namespace {

// Premultiplied noise, so every byte of a picture made from it shows.
QImage noise(const QSize& size, quint32 seed) {
    QImage img(size, QImage::Format_RGBA8888_Premultiplied);
    QRandomGenerator random(seed);
    for (int y = 0; y < size.height(); ++y) {
        auto* row = reinterpret_cast<QRgb*>(img.scanLine(y));
        for (int x = 0; x < size.width(); ++x)
            row[x] = qPremultiply(QRgb(random.generate()));
    }
    return img;
}

// The preview's `source` where it sits in its box, transparent round it.
QImage inBox(const FloatingPreview& f) {
    QImage img(f.box.size(), QImage::Format_RGBA8888_Premultiplied);
    img.fill(Qt::transparent);
    const QPoint at = f.sourceRect.topLeft() - f.box.topLeft();
    for (int y = 0; y < f.source.height(); ++y)
        std::memcpy(img.scanLine(at.y() + y) + qsizetype(at.x()) * 4, f.source.constScanLine(y), std::size_t(f.source.width()) * 4);
    return img;
}

}

namespace {

// A stroke round the paint and a shadow, which reach past it.
LayerStyles strokeAndShadow() {
    LayerStyles s;
    s.stroke.on = true;
    s.stroke.size = 6;
    s.stroke.paint.colour = 0xff1020f0;
    s.dropShadow.on = true;
    return s;
}

// The most any channel of two pictures of one size differs by.
int mostApart(const QImage& a, const QImage& b) {
    int most = 0;
    for (int y = 0; y < a.height(); ++y)
        for (int x = 0; x < a.width(); ++x) {
            const QRgb p = a.pixel(x, y), q = b.pixel(x, y);
            most = std::max({most, std::abs(qRed(p) - qRed(q)), std::abs(qGreen(p) - qGreen(q)), std::abs(qBlue(p) - qBlue(q))});
        }
    return most;
}

// The preview drawn as a move by `offset` draws it.
QImage movedPreview(const FloatingPreview& f, const QPoint& offset) {
    QImage img = f.below;
    QPainter p(&img);
    p.setOpacity(f.opacity);
    p.drawImage(f.sourceRect.topLeft() + offset, f.source);
    p.setOpacity(1.0);
    if (!f.above.isNull())
        p.drawImage(0, 0, f.above);
    return img;
}

constexpr int kEightBits = 2;  // levels a picture composited from 8-bit pictures may be off the compositor's own

}

// A dragged layer keeps its styles, and those of the folder it is in: they are in the picture that floats, which moved is the picture the
// move leaves.
TEST(TransformSessionGpuPreview, StylesFloatWithTheLayer) {
    for (const bool folder : {false, true}) {
        SCOPED_TRACE(folder ? "the folder's" : "the layer's");
        Document doc(kCanvas, Qt::white);
        redSquare(doc);
        const LayerId layer = doc.currentLayerId();
        LayerId styled = layer;
        if (folder) {
            styled = doc.addFolder().value();
            ASSERT_TRUE(doc.moveLayers({layer}, styled, 0));
        }
        ASSERT_TRUE(doc.pasteLayerStyles({styled}, strokeAndShadow()));
        auto s = TransformSession::beginMove(doc, layer, MarqueeOptions{}).value();
        s->setGpuPreview(true);
        ASSERT_TRUE(s->gpuPreview());
        dragInSteps(*s, H::Inside, {110, 70}, {150, 95});
        const FloatingPreview& f = s->floatingPreview();
        EXPECT_EQ(f.box, QRect(100, 60, 40, 40));
        EXPECT_EQ(f.shown(), s->styledBounds());
        EXPECT_EQ(f.source.pixelColor(QPoint(97, 80) - f.sourceRect.topLeft()), QColor(0x10, 0x20, 0xf0)) << "the stroke";
        const QImage dragged = movedPreview(f, s->offset());
        s->endDrag();
        EXPECT_LE(mostApart(dragged, s->image()), kEightBits);
    }
}

// A folder dragged whole keeps its styles, round what its mask shows of it, and those of the layers in it.
TEST(TransformSessionGpuPreview, StylesFloatWithAFolder) {
    for (const bool masked : {false, true}) {
        SCOPED_TRACE(masked ? "masked" : "with a styled layer in it");
        Document doc(kCanvas, Qt::white);
        redSquare(doc);
        const LayerId layer = doc.currentLayerId();
        const LayerId folder = doc.addFolder().value();
        ASSERT_TRUE(doc.moveLayers({layer}, folder, 0));
        ASSERT_TRUE(doc.pasteLayerStyles({folder}, strokeAndShadow()));
        if (masked) {
            ASSERT_TRUE(doc.setSelection(selection::rectangle(kCanvas, QRectF(90, 50, 40, 80), false)));
            ASSERT_TRUE(doc.addLayerMask(folder));
            doc.setMaskTarget(false);
        } else {
            ASSERT_TRUE(doc.pasteLayerStyles({layer}, strokeAndShadow()));
        }
        doc.setCurrentLayer(folder);
        auto s = begin(doc, TransformMode::Resize);
        s->setGpuPreview(true);
        ASSERT_TRUE(s->gpuPreview());
        dragInSteps(*s, H::Inside, {110, 70}, {150, 95});
        const QPointF moved = s->floatingQuad().corner[0] - QPointF(s->sourceBounds().topLeft());
        const QImage dragged = movedPreview(s->floatingPreview(), moved.toPoint());
        s->endDrag();
        EXPECT_LE(mostApart(dragged, s->image()), kEightBits);
    }
}

// A masked folder moved or transformed takes along what its mask shows of the strokes and shadows of the layers in it, which reach past
// their paint: a move leaves the same picture elsewhere, and every other shape a stroke on each side.
TEST(TransformEdits, FolderMaskTakesInnerStyles) {
    constexpr int kStroke = 6;  // px, strokeAndShadow's
    const QRect paint(100, 60, 40, 40);
    const QPoint offset(40, 25);
    const auto maskedFolder = [&](Document& doc) {
        redSquare(doc);
        const LayerId layer = doc.currentLayerId();
        const LayerId folder = doc.addFolder().value();
        EXPECT_TRUE(doc.moveLayers({layer}, folder, 0));
        EXPECT_TRUE(doc.pasteLayerStyles({layer}, strokeAndShadow()));
        EXPECT_TRUE(doc.setSelection(selection::rectangle(kCanvas, QRectF(paint).adjusted(-20, -20, 20, 20), false)));
        EXPECT_TRUE(doc.addLayerMask(folder));
        doc.setMaskTarget(false);
        doc.setCurrentLayer(folder);
        return folder;
    };
    using transform::Interpolation;
    using transform::Quad;
    const Quad there = Quad::of(QRectF(paint.translated(offset)));
    const Quad larger = Quad::of(QRectF(100, 60, 80, 70));
    const Quad pulled{{QPointF(100, 60), QPointF(150, 50), QPointF(190, 130), QPointF(95, 110)}};
    transform::Warp bent = transform::Warp::over(paint, Quad::of(QRectF(paint)), 0.0, transform::Warp::kDefaultCells);
    bent.point.back() += QPointF(30, 20);
    const auto along = [](const Quad& q, double perspective) { return transform::pointLanding(QRect(100, 60, 40, 40), q, perspective); };
    const struct {
        const char* name;
        std::function<EditResult<>(Document&, LayerId)> edit;
        std::function<QPointF(const QPointF&)> landing;  // none: a move
    } ways[] = {
        {"moved", [&](Document& d, LayerId id) { return d.moveLayersExactly({id}, offset); }, {}},
        {"transformed there", [&](Document& d, LayerId id) { return d.transformLayer(id, there, Interpolation::Bicubic, 0.0); }, {}},
        {"resized", [&](Document& d, LayerId id) { return d.transformLayer(id, larger, Interpolation::Bicubic, 0.0); }, along(larger, 0.0)},
        {"deformed", [&](Document& d, LayerId id) { return d.transformLayer(id, pulled, Interpolation::Bicubic, 0.0); },
         along(pulled, 0.0)},
        {"in perspective", [&](Document& d, LayerId id) { return d.transformLayer(id, pulled, Interpolation::Bicubic, 0.5); },
         along(pulled, 0.5)},
        {"warped", [&](Document& d, LayerId id) { return d.warpLayer(id, bent, Interpolation::Bicubic); },
         transform::pointLanding(paint, bent)}};
    for (const auto& way : ways) {
        SCOPED_TRACE(way.name);
        Document doc(kCanvas, Qt::white);
        const LayerId folder = maskedFolder(doc);
        const QImage before = doc.displayImage().copy();
        ASSERT_TRUE(way.edit(doc, folder));
        const QImage after = doc.displayImage().copy();
        if (!way.landing) {
            QImage moved(before.size(), before.format());
            moved.fill(Qt::white);
            QPainter(&moved).drawImage(offset, before);
            EXPECT_EQ(mostApart(moved, after), 0);
            continue;
        }
        for (const auto& [side, out] : {std::pair(QPointF(120, 60), QPointF(0, -1)), std::pair(QPointF(140, 80), QPointF(1, 0)),
                                        std::pair(QPointF(120, 100), QPointF(0, 1)), std::pair(QPointF(100, 80), QPointF(-1, 0))}) {
            const QPointF at = way.landing(side), past = way.landing(side + out) - at;
            const QPointF stroke = at + past * (kStroke / 2.0) / std::hypot(past.x(), past.y());
            EXPECT_EQ(after.pixelColor(stroke.toPoint()), QColor(0x10, 0x20, 0xf0)) << side.x() << "," << side.y();
        }
    }
}

// What is dragged keeps its styles where the CPU draws it too: two layers moved together, one in a folder that moves whole.
TEST(TransformSession, StylesMoveWithSeveral) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    const LayerId red = doc.currentLayerId();
    const LayerId blue = doc.addLayer().value();
    doc.paintTarget(blue).value()->fill(QRect(40, 30, 30, 30), Qt::blue);
    doc.notifyPixelsChanged(blue, QRect(40, 30, 30, 30));
    const LayerId folder = doc.addFolder().value();
    ASSERT_TRUE(doc.moveLayers({blue}, folder, 0));
    ASSERT_TRUE(doc.pasteLayerStyles({red, blue}, strokeAndShadow()));
    auto s = TransformSession::beginMoveLayers(doc, {red, folder}, MarqueeOptions{}).value();
    const QImage before = s->image().copy();
    s->beginDrag(H::Inside, {110, 70});
    s->dragTo({110.2, 70}, {});
    EXPECT_EQ(s->image(), before) << "not moved yet";
    s->dragTo({150, 95}, {});
    const QImage dragged = s->image().copy();
    s->endDrag();
    EXPECT_LE(mostApart(dragged, s->image()), kEightBits);
    s->beginDrag(H::Inside, {150, 95});
    s->dragTo({110, 70}, {});
    s->endDrag();
    EXPECT_EQ(s->image(), before) << "back where it was";
}

// The lifted pixels' picture, put back in the box it was cut from, and the picture above them are TiledImage::toImage's to the
// byte, wherever the box falls: across tiles and past missing ones, left of and above the canvas, and past the room a layer keeps
// off it. The box is cut to the tiles the lifted pixels have.
TEST(TransformSessionGpuPreview, PicturesMatchToImage) {
    LayerStack layers(kCanvas);
    const LayerId id = layers.insert(layers.makeRaster(layers.nextLayerName()), kNoLayer, -1);
    LayerNode above = layers.makeRaster(layers.nextLayerName());
    above.pixels.writeImage(noise(QSize(90, 70), 1), QPoint(-30, 150));
    above.pixels.writeImage(noise(QSize(40, 40), 2), QPoint(200, 20));
    const LayerId aboveId = layers.insert(std::move(above), kNoLayer, -1);
    TiledImage part(kCanvas);
    part.writeImage(noise(QSize(70, 50), 3), QPoint(-40, -20));
    part.writeImage(noise(QSize(100, 30), 4), QPoint(130, 70));
    part.writeImage(noise(QSize(10, 10), 5), QPoint(-TiledImage::kOffCanvas, 5));
    const TiledImage rest(kCanvas);
    const QImage wantedAbove = Compositor::flatten({layers.find(aboveId)}, kCanvas).toImage();
    for (const QRect& box : {QRect(-50, -30, 300, 160), QRect(13, 7, 5, 3), QRect(64, 64, 64, 64), QRect(250, 150, 80, 90),
                             QRect(-TiledImage::kOffCanvas - 10, 0, 40, 30)}) {
        const FloatingPreview f = buildFloatingPreview(layers, id, rest, part, box, CanvasBackground::fromPaper(Qt::white));
        EXPECT_TRUE(box.contains(f.sourceRect));
        EXPECT_EQ(inBox(f), part.toImage(box)) << box.x() << "," << box.y() << " " << box.width() << "x" << box.height();
        EXPECT_EQ(f.above, wantedAbove);
    }
}

// The picture below is the composite of the tree with the layer holding only what stays, over paper and over transparency, as a
// picture made and composited in one go.
TEST(TransformSessionGpuPreview, BelowMatchesComposite) {
    LayerStack layers(kCanvas);
    LayerNode under = layers.makeRaster(layers.nextLayerName());
    under.pixels.writeImage(noise(QSize(250, 170), 6), QPoint(20, 10));
    layers.insert(std::move(under), kNoLayer, -1);
    const LayerId id = layers.insert(layers.makeRaster(layers.nextLayerName()), kNoLayer, -1);
    TiledImage rest(kCanvas);
    rest.writeImage(noise(QSize(120, 90), 7), QPoint(150, 100));
    const TiledImage part(kCanvas);
    CanvasBackground transparent;
    transparent.mode = BackgroundMode::TransparencyBrightChecker;
    for (const CanvasBackground& background : {CanvasBackground::fromPaper(Qt::white), transparent}) {
        LayerStack tree = layers;
        tree.find(id)->pixels = rest;
        QImage wanted(kCanvas, QImage::Format_RGBA8888_Premultiplied);
        Compositor::renderDisplay(tree, QRect(QPoint(0, 0), kCanvas), background, &wanted);
        EXPECT_EQ(buildFloatingPreview(layers, id, rest, part, QRect(0, 0, 10, 10), background).below, wanted)
            << (background.isTransparent() ? "over transparency" : "over paper");
    }
}

// Under a mask that shows a square of a layer filled all over, the lifted pixels' picture is only the tiles round the square.
TEST(TransformSessionGpuPreview, SourceIsCutToItsTiles) {
    const QSize canvas(640, 480);
    Document doc(canvas, Qt::white);
    ASSERT_TRUE(doc.fillLayer(doc.currentLayerId(), Qt::red));
    ASSERT_TRUE(doc.setSelection(selection::rectangle(canvas, QRectF(200, 150, 100, 70), false)));
    ASSERT_TRUE(doc.addLayerMask(doc.currentLayerId()));  // from the selection
    doc.setMaskTarget(false);  // the layer's own thumbnail chosen: the layer moves, its linked mask with it
    auto s = TransformSession::beginMove(doc, doc.currentLayerId(), MarqueeOptions{}).value();
    const FloatingPreview& f = s->floatingPreview();
    EXPECT_EQ(f.box, QRect(QPoint(0, 0), canvas));
    EXPECT_EQ(f.sourceRect, QRect(QPoint(3 * Tile::kSize, 2 * Tile::kSize), QPoint(5 * Tile::kSize - 1, 4 * Tile::kSize - 1)));
    EXPECT_EQ(f.source.pixelColor(QPoint(250, 180) - f.sourceRect.topLeft()), QColor(Qt::red));
}

TEST(TransformSessionGpuPreview, BelowKeepsWhatStays) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    ASSERT_TRUE(doc.setSelection(selection::marquee(kCanvas, QPoint(100, 60), QPoint(119, 99))));
    auto s = begin(doc, TransformMode::Resize);
    const FloatingPreview& f = s->floatingPreview();
    EXPECT_EQ(f.box, QRect(100, 60, 20, 40));
    EXPECT_EQ(f.below.pixelColor(110, 70), QColor(Qt::white));
    EXPECT_EQ(f.below.pixelColor(130, 70), QColor(Qt::red));
    EXPECT_EQ(f.above.isNull(), true);
}

namespace {

// Two frames: frame 0 red in the top-left corner, frame 1 (current) the red square; the onion skins (on by default) show
// frame 0 under it.
void twoFrames(Document& doc) {
    doc.paintTarget(doc.currentLayerId()).value()->fill(QRect(10, 10, 30, 30), Qt::red);
    doc.notifyPixelsChanged(doc.currentLayerId(), QRect(10, 10, 30, 30));
    ASSERT_TRUE(doc.newFrame());
    redSquare(doc);
}

}

TEST(TransformSessionGpuPreview, BelowHasOnionSkins) {
    Document doc(kCanvas, Qt::white);
    twoFrames(doc);
    const QRgb onion = doc.displayImage().pixel(20, 20);
    ASSERT_NE(onion, QColor(Qt::white).rgba());
    auto s = begin(doc, TransformMode::Resize);
    EXPECT_EQ(s->floatingPreview().below.pixel(20, 20), onion);
}

// The layer's track at half opacity, under a track with a blue frame: the floating pixels are drawn at the track's opacity, and
// the track above is over them, not under. The faded track's folder has no id of its own.
TEST(TransformSessionGpuPreview, FadedTrackFloatsFaded) {
    constexpr int kHalf = 50;  // percent
    Document doc(kCanvas, Qt::white);
    twoFrames(doc);
    ASSERT_TRUE(doc.addTrack());
    doc.paintTarget(doc.currentLayerId()).value()->fill(QRect(200, 20, 20, 20), Qt::blue);
    doc.notifyPixelsChanged(doc.currentLayerId(), QRect(200, 20, 20, 20));
    ASSERT_TRUE(doc.setFrameHold(0, 2));  // shown over both of the lower track's frames
    ASSERT_TRUE(doc.goToCell(0, 1));
    ASSERT_TRUE(doc.setTrackOpacity(0, kHalf));
    auto s = begin(doc, TransformMode::Resize);
    const FloatingPreview& f = s->floatingPreview();
    EXPECT_NEAR(f.opacity, double(kHalf) / AnimationTrack::kFullOpacity, 1e-9);
    ASSERT_FALSE(f.above.isNull());
    EXPECT_EQ(f.above.pixelColor(210, 30), QColor(Qt::blue));
    EXPECT_EQ(f.below.pixelColor(210, 30), QColor(Qt::white));
}

// Two layers moved together on a faded track, whose folder has no id of its own: a styled one that isn't moved stays where it is.
TEST(TransformSession, OnlyMovedStylesMove) {
    constexpr int kHalf = 50;  // percent
    Document doc(kCanvas, Qt::white);
    twoFrames(doc);
    const LayerId red = doc.currentLayerId();
    const LayerId moved = doc.addLayer().value();
    doc.paintTarget(moved).value()->fill(QRect(60, 60, 20, 20), Qt::green);
    const LayerId still = doc.addLayer().value();
    doc.paintTarget(still).value()->fill(QRect(200, 20, 30, 30), Qt::blue);
    ASSERT_TRUE(doc.pasteLayerStyles({red, still}, strokeAndShadow()));
    ASSERT_TRUE(doc.setTrackOpacity(0, kHalf));
    auto s = TransformSession::beginMoveLayers(doc, {red, moved}, MarqueeOptions{}).value();
    s->beginDrag(H::Inside, {110, 70});
    s->dragTo({150, 95}, {});
    const QImage dragged = s->image().copy();
    s->endDrag();
    EXPECT_LE(mostApart(dragged, s->image()), kEightBits);
}

// A Move dragged on the GPU and dropped never writes the canvas picture it took at the start, so it never copies it, and at the
// drop the document recomposites its own picture in place.
TEST(TransformSessionGpuPreview, DropRecompositesInPlace) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    const uchar* pixels = doc.layersDisplayImage().constBits();
    auto s = TransformSession::beginMove(doc, doc.currentLayerId(), MarqueeOptions{}).value();
    EXPECT_EQ(s->image().constBits(), pixels) << "the session shares the document's picture";
    s->setGpuPreview(true);
    dragInSteps(*s, H::Inside, {120, 80}, {150, 95}, 5);
    s->endDrag();
    ASSERT_TRUE(s->commit());
    const QImage& after = doc.layersDisplayImage();
    EXPECT_EQ(after.constBits(), pixels);
    EXPECT_EQ(after.pixelColor(145, 90), QColor(Qt::red)) << "moved";
    EXPECT_EQ(after.pixelColor(110, 70), QColor(Qt::white));
}

// The GPU draws the lifted pixels, and what lies above them, without the masks of the folders they are in. So a layer moved in a
// folder whose mask is on drags on the CPU's preview, which keeps the folder's mask on it, at every depth.
TEST(TransformSessionGpuPreview, MaskedFolderDragsOnCpu) {
    Document doc(kCanvas, Qt::white);
    const LayerId folder = doc.addFolder().value();
    const LayerId inner = doc.addFolder().value();
    ASSERT_TRUE(doc.moveLayer(inner, folder, 0));
    const LayerId layer = doc.addLayer().value();
    ASSERT_TRUE(doc.moveLayer(layer, inner, 0));
    redSquare(doc);
    ASSERT_TRUE(doc.addLayerMask(folder));
    ASSERT_TRUE(doc.setSelection(selection::rectangle(doc.size(), QRectF(0, 0, 150, 200), false)));
    ASSERT_TRUE(doc.clearLayer(folder));  // hides the left half, the square's first place among it
    ASSERT_TRUE(doc.deselect());
    doc.setCurrentLayer(layer);

    auto s = TransformSession::beginMove(doc, layer, MarqueeOptions{}).value();
    s->setGpuPreview(true);
    EXPECT_FALSE(s->gpuPreview()) << "the folder's mask is on";
    dragInSteps(*s, H::Inside, {120, 80}, {170, 80}, 5);
    EXPECT_EQ(s->image().pixelColor(125, 80), QColor(Qt::white)) << "moved, still under the folder's mask";
    EXPECT_EQ(s->image().pixelColor(165, 80), QColor(Qt::red)) << "past the mask's edge";
    s->endDrag();

    LayerProps p = doc.layer(folder)->props;
    p.maskEnabled = false;
    ASSERT_TRUE(doc.setLayerProps(folder, p));
    auto off = TransformSession::beginMove(doc, layer, MarqueeOptions{}).value();
    off->setGpuPreview(true);
    EXPECT_TRUE(off->gpuPreview()) << "with the mask off, the GPU's preview is exact";
}

// A folder is drawn by the GPU as one picture of the layers inside it, so no step resamples them. With a mask inside that is on and
// stays where it is, or under a masked folder, the CPU draws it, as for a layer.
TEST(TransformSessionGpuPreview, FolderDragsOnGpu) {
    Document doc(kCanvas, Qt::white);
    redSquare(doc);
    const LayerId red = doc.currentLayerId();
    const LayerId blue = doc.addLayer().value();
    doc.paintTarget(blue).value()->fill(QRect(120, 80, 40, 40), Qt::blue);
    doc.notifyPixelsChanged(blue, QRect(120, 80, 40, 40));
    const LayerId folder = doc.addFolder().value();
    ASSERT_TRUE(doc.moveLayers({red, blue}, folder, 0));
    const LayerId above = doc.addLayer().value();
    doc.paintTarget(above).value()->fill(QRect(0, 0, 20, 20), Qt::green);
    ASSERT_EQ(doc.layers().root().children.back().props.id, above) << "over the folder, not in it";
    doc.setCurrentLayer(folder);

    auto s = begin(doc, TransformMode::Resize);
    s->setGpuPreview(true);
    ASSERT_TRUE(s->gpuPreview());
    const std::uint64_t cpu = s->cpuPreviewCount();
    dragInSteps(*s, H::Inside, {110, 70}, {160, 70});
    EXPECT_EQ(s->cpuPreviewCount(), cpu);
    const FloatingPreview& floating = s->floatingPreview();
    const QPoint from = floating.sourceRect.topLeft();
    EXPECT_EQ(floating.box, QRect(100, 60, 60, 60));
    EXPECT_EQ(floating.source.pixelColor(QPoint(105, 65) - from), QColor(Qt::red));
    EXPECT_EQ(floating.source.pixelColor(QPoint(130, 90) - from), QColor(Qt::blue)) << "the upper layer over the lower";
    EXPECT_EQ(floating.below.pixelColor(105, 65), QColor(Qt::white)) << "nothing of the folder stays behind";
    EXPECT_EQ(floating.above.pixelColor(10, 10), QColor(Qt::green));
    s->settlePreview();
    EXPECT_EQ(s->cpuPreviewCount(), cpu) << "a rest in the drag doesn't resample every layer";
    s->endDrag();
    EXPECT_EQ(s->cpuPreviewCount(), cpu + 1) << "the picture as it will be, once the drag ends";
    EXPECT_EQ(s->image().pixelColor(155, 65), QColor(Qt::red));
    EXPECT_EQ(s->image().pixelColor(105, 65), QColor(Qt::white));

    ASSERT_TRUE(doc.addLayerMask(blue));
    doc.setMaskTarget(false);
    LayerProps props = doc.layer(blue)->props;
    props.maskLinked = false;
    ASSERT_TRUE(doc.setLayerProps(blue, props));
    doc.setCurrentLayer(folder);
    auto still = begin(doc, TransformMode::Resize);
    still->setGpuPreview(true);
    EXPECT_FALSE(still->gpuPreview()) << "a mask inside stays where it is";
}

namespace {

// A Deform session with its top-left corner pulled in, the Perspective slider at `perspective` %.
std::shared_ptr<TransformSession> deformed(Document& doc, bool gpu, int perspective = 0) {
    redSquare(doc);
    MarqueeOptions o;
    o.perspective = perspective;
    auto s = begin(doc, TransformMode::Deform, o);
    s->setGpuPreview(gpu);
    dragInSteps(*s, H::Corner0, {100, 60}, {112, 70});
    s->endDrag();
    return s;
}

}

// Moved after a Deform, the Perspective slider reshapes the picture a step at a time as a handle drag does: with the GPU preview on,
// each step only redraws the quad, and the Preview quality is resampled once it settles, giving the pixels a session begun at that
// Perspective gives. It had resampled in the Preview quality at every step, on the interface's thread.
TEST(TransformSessionGpuPreview, PerspectiveSlidesAsADrag) {
    Document doc(kCanvas, Qt::white);
    auto s = deformed(doc, true);
    const std::uint64_t cpu = s->cpuPreviewCount();
    MarqueeOptions o = s->options();
    for (const int p : {10, 20, 30, 40}) {
        o.perspective = p;
        s->setOptions(o);
    }
    EXPECT_EQ(s->cpuPreviewCount(), cpu);
    EXPECT_TRUE(s->gpuPreviewActive());
    s->settlePreview();
    EXPECT_EQ(s->cpuPreviewCount(), cpu + 1);
    EXPECT_FALSE(s->previewUnsettled());
    Document same(kCanvas, Qt::white);
    EXPECT_EQ(s->image(), deformed(same, true, 40)->image());
}

// Without the GPU preview the slider's steps are resampled in the Dragging quality, and the Preview quality once it settles.
TEST(TransformSessionGpuPreview, PerspectiveDraftsOnTheCpu) {
    Document doc(kCanvas, Qt::white);
    auto s = deformed(doc, false);
    MarqueeOptions o = s->options();
    o.perspective = 40;
    s->setOptions(o);
    EXPECT_TRUE(s->previewUnsettled());
    Document draft(kCanvas, Qt::white);
    MarqueeOptions dragged;
    dragged.preview = dragged.dragging;
    redSquare(draft);
    dragged.perspective = 40;
    auto d = begin(draft, TransformMode::Deform, dragged);
    dragInSteps(*d, H::Corner0, {100, 60}, {112, 70});
    d->endDrag();
    EXPECT_EQ(s->image(), d->image()) << "in the Dragging quality while it moves";
    s->settlePreview();
    EXPECT_FALSE(s->previewUnsettled());
    Document same(kCanvas, Qt::white);
    EXPECT_EQ(s->image(), deformed(same, false, 40)->image());
    o.preview = transform::Interpolation::Nearest;  // any other option still applies at once
    s->setOptions(o);
    EXPECT_FALSE(s->previewUnsettled());
}
