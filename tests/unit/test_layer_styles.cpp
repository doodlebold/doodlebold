#include "core/animation/AnimationOps.h"
#include "core/document/Document.h"
#include "core/document/LayerOps.h"
#include "core/document/TransformEdits.h"
#include "core/layers/LayerStyles.h"
#include "core/selection/SelectionOps.h"

#include <gtest/gtest.h>

using namespace doodlebold;

namespace {

using Bevel = LayerStyles::BevelStyle;

QImage checks(const QSize& size, QRgb a = 0xffcc3300, QRgb b = 0x40008844) {
    QImage out(size, QImage::Format_ARGB32);
    for (int y = 0; y < size.height(); ++y)
        for (int x = 0; x < size.width(); ++x)
            out.setPixel(x, y, (x / 3 + y / 3) % 2 ? a : b);
    return out;
}

LayerStyles everyStyle() {
    LayerStyles s;
    s.dropShadow.on = s.outerGlow.on = s.innerGlow.on = s.innerShadow.on = s.stroke.on = s.bevel.on = s.pattern.on = true;
    s.pattern.picture = PatternPicture::make(QStringLiteral("checks"), checks(QSize(12, 9)));
    return s;
}

DocumentState painted(const LayerStyles& styles, const QSize& canvas = QSize(200, 160)) {
    DocumentState s;
    s.layers = LayerStack(canvas);
    LayerNode n = s.layers.makeRaster(QStringLiteral("painted"));
    n.pixels.fill(QRect(60, 50, 40, 30), QColor(200, 90, 40));
    n.props.styles = styles;
    s.current = s.layers.insert(std::move(n), kNoLayer, -1);
    return s;
}

const LayerStyles& stylesOf(const DocumentState& s, LayerId id) {
    return *s.layers.find(id)->props.styles;
}

}

TEST(LayerStyles, EqualByValue) {
    const LayerStylesRef a(everyStyle()), b(everyStyle());
    EXPECT_NE(&*a, &*b);
    EXPECT_EQ(a, b) << "a pattern is told by its picture, not by where it is kept";
    LayerStyles changed = everyStyle();
    changed.bevel.soften = 3;
    EXPECT_FALSE(a == LayerStylesRef(changed));
    changed = everyStyle();
    changed.pattern.picture = PatternPicture::make(QStringLiteral("checks"), checks(QSize(12, 9), 0xffcc3301));
    EXPECT_FALSE(a == LayerStylesRef(changed));
    EXPECT_FALSE(a == LayerStylesRef());
    EXPECT_EQ(LayerStylesRef(), LayerStylesRef());
}

TEST(LayerStyles, ShowsOnlyWhatIsDrawn) {
    EXPECT_FALSE(LayerStyles{}.shows());
    LayerStyles s;
    s.dropShadow.on = true;
    EXPECT_TRUE(s.shows());
    s.dropShadow.paint.opacity = 0;
    EXPECT_FALSE(s.shows());
    LayerStyles pattern;
    pattern.pattern.on = true;
    EXPECT_FALSE(pattern.shows()) << "no picture chosen";
    LayerStyles emboss;
    emboss.bevel.on = true;
    emboss.bevel.style = Bevel::StrokeEmboss;
    EXPECT_FALSE(emboss.shows()) << "no stroke to emboss";
    emboss.stroke.on = true;
    EXPECT_TRUE(emboss.shows());
}

TEST(LayerStyles, ClampsEveryValue) {
    LayerStyles s;
    s.dropShadow = {true, {BlendMode::PassThrough, 0x00123456, 300}, {true, 541}, 900, -5, 61};
    s.innerShadow.light.angle = -190;
    s.outerGlow.size = -1;
    s.innerGlow.spread = 101;
    s.stroke.size = 0;
    s.pattern.scale = 5000;
    s.pattern.offset = {1 << 30, -(1 << 30)};
    s.bevel.depth = 0;
    s.bevel.altitude = 91;
    s.bevel.soften = 17;
    s.bevel.size = 61;
    const LayerStyles c = s.clamped();
    EXPECT_EQ(c.dropShadow, (LayerStyles::Shadow{true, {BlendMode::Normal, 0xff123456, 100}, {true, -179}, 60, 0, 60}));
    EXPECT_EQ(c.innerShadow.light.angle, 170);
    EXPECT_EQ(c.outerGlow.size, 0);
    EXPECT_EQ(c.innerGlow.spread, 100);
    EXPECT_EQ(c.stroke.size, 1);
    EXPECT_EQ(c.pattern.scale, 500);
    EXPECT_EQ(c.pattern.offset, QPoint(LayerStyles::kMostPatternOffset, -LayerStyles::kMostPatternOffset));
    EXPECT_EQ(c.bevel.depth, 1);
    EXPECT_EQ(c.bevel.altitude, 90);
    EXPECT_EQ(c.bevel.soften, 16);
    EXPECT_EQ(c.bevel.size, 60);
    EXPECT_EQ(c.clamped(), c);
    EXPECT_EQ(everyStyle().clamped(), everyStyle()) << "the start values are in range";
}

TEST(LayerStyles, PatternIsKeptWithinItsSide) {
    const auto wide = PatternPicture::make(QStringLiteral("wide"), checks(QSize(3000, 30)));
    EXPECT_EQ(wide->image.size(), QSize(1024, 10));
    EXPECT_EQ(PatternPicture::make(QString(), QImage()), nullptr);
    const auto small = PatternPicture::make(QStringLiteral("small"), checks(QSize(12, 9)));
    EXPECT_EQ(PatternPicture::make(QStringLiteral("other name"), small->image)->id, small->id) << "told by its pixels alone";
}

TEST(LayerStyles, ReachGoesWhereTheShadowFalls) {
    LayerStyles s;
    s.dropShadow.on = true;
    s.dropShadow.light.angle = 180;  // lit from the left: it falls to the right
    s.dropShadow.distance = 40;
    s.dropShadow.size = 6;
    const QMargins r = s.reach();
    EXPECT_GE(r.right(), 46);
    EXPECT_LT(r.left(), 20);
    EXPECT_EQ(LayerStyles{}.reach(), QMargins());
}

TEST(LayerStyles, PropsKeepNoStartValues) {
    DocumentState s = painted({});
    s.globalLight = 30;
    LayerProps p = s.layers.find(s.current)->props;
    p.styles = {};
    ASSERT_TRUE(layer_ops::setProps(s, s.current, p).ok());
    p.styles = LayerStyles{};
    EXPECT_EQ(layer_ops::setProps(s, s.current, p).error(), EditError::NoChange) << "an untouched dialog leaves the layer as it was";
    LayerStyles off;
    off.stroke.size = 9;
    p.styles = off;
    ASSERT_TRUE(layer_ops::setProps(s, s.current, p).ok()) << "a style switched off keeps its settings";
    EXPECT_EQ(stylesOf(s, s.current).stroke.size, 9);
    EXPECT_EQ(stylesOf(s, s.current).dropShadow.light.angle, 30) << "lit by the canvas's light";
}

TEST(LayerStyles, GlobalLightReachesEveryFrame) {
    Document doc(QSize(128, 128), QColor(Qt::white));
    LayerProps p = doc.layer(doc.currentLayerId())->props;
    LayerStyles s;
    s.dropShadow.on = s.bevel.on = true;
    s.bevel.light = {false, 77};
    p.styles = s;
    ASSERT_TRUE(doc.setLayerProps(p.id, p).ok());
    ASSERT_TRUE(doc.addFrames(1).ok());
    ASSERT_TRUE(doc.setGlobalLight(-60).ok());
    EXPECT_EQ(doc.globalLight(), -60);
    EXPECT_EQ(doc.setGlobalLight(300).error(), EditError::NoChange) << "the same direction";
    const auto lit = [&](int beat) {
        const auto stack = doc.frameStack(beat);
        for (const LayerNode& n : stack.root().children)
            if (n.props.styles)
                return std::pair(n.props.styles->dropShadow.light.angle, n.props.styles->bevel.light.angle);
        return std::pair(0, 0);
    };
    EXPECT_EQ(lit(0), std::pair(-60, 77)) << "a style with a light of its own keeps it";
    ASSERT_TRUE(doc.undo().ok());
    EXPECT_EQ(doc.globalLight(), 120);
    EXPECT_EQ(lit(0), std::pair(120, 77));
}

TEST(LayerStyles, PasteTakesTheCanvasLight) {
    DocumentState from = painted(everyStyle()), to = painted({});
    to.globalLight = 10;
    const auto ids = layer_ops::pasteLayers(to, from.layers.root().children, from.layers.size());
    ASSERT_TRUE(ids.ok());
    EXPECT_EQ(stylesOf(to, ids.value()[0]).innerShadow.light.angle, 10);
}

TEST(LayerStyles, TurnedCanvasTurnsTheLight) {
    DocumentState s = painted(everyStyle());
    const LayerId id = s.current;
    ASSERT_TRUE(layer_ops::rotateCanvas(s, true).ok());
    EXPECT_EQ(s.globalLight, 30);
    EXPECT_EQ(stylesOf(s, id).bevel.light.angle, 30);
    ASSERT_TRUE(layer_ops::reverseCanvas(s, true).ok());
    EXPECT_EQ(s.globalLight, 150);
    ASSERT_TRUE(layer_ops::reverseCanvas(s, false).ok());
    EXPECT_EQ(s.globalLight, -150);
    ASSERT_TRUE(layer_ops::rotateCanvas(s, false).ok());
    EXPECT_EQ(s.globalLight, -60);
    EXPECT_EQ(stylesOf(s, id).dropShadow.light.angle, -60);
}

TEST(LayerStyles, ImageSizeScalesThem) {
    LayerStyles styles = everyStyle();
    styles.innerShadow.size = 0;
    styles.bevel.size = 40;
    styles.pattern.offset = {10, -7};
    DocumentState s = painted(styles);
    ASSERT_TRUE(layer_ops::scaleCanvas(s, QSize(400, 320), transform::ScaleFilter::Bilinear).ok());
    const LayerStyles& grown = stylesOf(s, s.current);
    EXPECT_EQ(grown.dropShadow.distance, 20);
    EXPECT_EQ(grown.stroke.size, 8);
    EXPECT_EQ(grown.innerShadow.size, 0);
    EXPECT_EQ(grown.bevel.size, 60) << "the most there is";
    EXPECT_EQ(grown.pattern.scale, 200);
    EXPECT_EQ(grown.pattern.offset, QPoint(20, -14));
}

TEST(LayerStyles, PatternMovesWithItsLayer) {
    DocumentState s = painted(everyStyle());
    const LayerId id = s.current;
    const auto offset = [&] { return stylesOf(s, id).pattern.offset; };
    ASSERT_TRUE(transform_edits::moveLayerExactly(s, id, transform::Turn::None, QPoint(7, -3)).ok());
    EXPECT_EQ(offset(), QPoint(7, -3));
    ASSERT_TRUE(transform_edits::moveLayersExactly(s, {id}, QPoint(1, 1)).ok());
    EXPECT_EQ(offset(), QPoint(8, -2));
    const QRect box = transform_edits::transformBounds(s, id);
    ASSERT_TRUE(
        transform_edits::transformLayer(s, id, transform::Quad::of(QRectF(box).translated(5, 5)), transform::Interpolation::Nearest).ok());
    EXPECT_EQ(offset(), QPoint(13, 3));
    ASSERT_TRUE(layer_ops::resizeCanvas(s, QSize(220, 180), QPoint(10, 20)).ok());
    EXPECT_EQ(offset(), QPoint(23, 23)) << "Canvas Size moves the picture";
    s.selection = selection::marquee(s.layers.size(), QPoint(70, 70), QPoint(90, 90));
    ASSERT_TRUE(transform_edits::moveLayerExactly(s, id, transform::Turn::None, QPoint(4, 4)).ok());
    EXPECT_EQ(offset(), QPoint(23, 23)) << "only a part of the paint moved";
}

TEST(LayerStyles, FolderMovesPatternsOnce) {
    DocumentState s = painted(everyStyle());
    const LayerId inner = s.current;
    LayerNode folder = s.layers.makeFolder(QStringLiteral("folder"));
    folder.props.styles = everyStyle();
    const LayerId outer = s.layers.insert(std::move(folder), kNoLayer, -1);
    ASSERT_TRUE(s.layers.move(inner, outer, 0));
    ASSERT_TRUE(transform_edits::moveLayersExactly(s, {outer, inner}, QPoint(6, 0)).ok());
    EXPECT_EQ(stylesOf(s, inner).pattern.offset, QPoint(6, 0));
    EXPECT_EQ(stylesOf(s, outer).pattern.offset, QPoint(6, 0));
}

TEST(LayerStyles, MergesKeepNoStyles) {
    DocumentState s = painted(everyStyle());
    const LayerId lower = s.current;
    const LayerId upper = layer_ops::duplicate(s, lower).value();
    EXPECT_EQ(stylesOf(s, upper), everyStyle()) << "Duplicate keeps them";
    DocumentState down = s, all = s, visible = s, flat = s, transfer = s;
    ASSERT_TRUE(layer_ops::mergeDown(down, upper).ok());
    EXPECT_FALSE(down.layers.find(lower)->props.styles);
    ASSERT_TRUE(layer_ops::mergeLayers(all, {lower, upper}).ok());
    EXPECT_FALSE(all.layers.find(lower)->props.styles);
    EXPECT_FALSE(visible.layers.find(layer_ops::mergeVisible(visible).value())->props.styles);
    EXPECT_FALSE(flat.layers.find(layer_ops::flatten(flat).value())->props.styles);
    ASSERT_TRUE(layer_ops::transferDown(transfer, upper).ok());
    EXPECT_FALSE(transfer.layers.find(lower)->props.styles);
    EXPECT_EQ(stylesOf(transfer, upper), everyStyle()) << "for new paint";
}

TEST(LayerStyles, RasterizeTakesTheirMask) {
    DocumentState s = painted(everyStyle());
    const LayerId id = s.current;
    ASSERT_TRUE(layer_ops::addMask(s, id).ok());
    ASSERT_TRUE(layer_ops::rasterize(s, id).ok());
    const LayerNode* n = s.layers.find(id);
    EXPECT_FALSE(n->props.styles);
    EXPECT_FALSE(n->mask) << "it would cut what the styles draw outside it";
    EXPECT_FALSE(s.maskTarget);
    EXPECT_EQ(layer_ops::rasterize(s, id).error(), EditError::NoChange);
    LayerStyles off;
    off.stroke.size = 9;
    DocumentState plain = painted(off);
    EXPECT_EQ(layer_ops::rasterize(plain, plain.current).error(), EditError::NoChange) << "no style shows";
}

TEST(LayerStyles, ApplyMaskKeepsThem) {
    DocumentState s = painted(everyStyle());
    ASSERT_TRUE(layer_ops::addMask(s, s.current).ok());
    ASSERT_TRUE(layer_ops::applyMask(s, s.current).ok());
    EXPECT_EQ(stylesOf(s, s.current), everyStyle());
}

// A pattern given to a layer stays where that layer has it, and settings tried in a style that is off again turn it off nowhere else.
TEST(LayerStyles, ChangesKeepWhatIsTheLayers) {
    const LayerStyles from;
    LayerStyles to, own;
    to.pattern = everyStyle().pattern;
    to.pattern.offset = {5, 5};
    to.stroke.size = 30;
    own.pattern.offset = {-7, 3};
    own.stroke.on = true;
    const LayerStyles got = own.withChanges(from, to);
    EXPECT_TRUE(got.pattern.on);
    EXPECT_EQ(got.pattern.offset, QPoint(-7, 3));
    EXPECT_EQ(got.stroke, own.stroke);
    EXPECT_EQ(from.withChanges(from, to).stroke, to.stroke) << "its own layer keeps the settings for later";
}
