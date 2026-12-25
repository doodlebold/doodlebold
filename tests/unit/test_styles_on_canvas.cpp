#include "ThreadCheck.h"
#include "core/document/CanvasMemory.h"
#include "core/document/Document.h"
#include "core/document/LayerOps.h"
#include "core/document/TransformSession.h"
#include "core/io/ImageConvert.h"
#include "core/layers/Compositor.h"
#include "core/paint/StrokeController.h"
#include "core/selection/SelectionOps.h"

#include <gtest/gtest.h>

#include <random>

using namespace doodlebold;

namespace {

constexpr QSize kCanvas(640, 384);
constexpr QRect kPaint(200, 120, 180, 110);

LayerStyles everyStyle() {
    LayerStyles s;
    s.dropShadow.on = s.outerGlow.on = s.innerGlow.on = s.innerShadow.on = s.stroke.on = s.bevel.on = s.pattern.on = true;
    QImage dots(6, 5, QImage::Format_ARGB32);
    dots.fill(0xffffffff);
    for (int i = 0; i < 5; ++i)
        dots.setPixel(i, i, 0xff2050a0);
    s.pattern.picture = PatternPicture::make(QStringLiteral("dots"), dots);
    return s;
}

void setStyles(Document& doc, LayerId id, const LayerStyles& styles) {
    LayerProps p = doc.layer(id)->props;
    p.styles = styles;
    ASSERT_TRUE(doc.setLayerProps(id, p).ok());
}

LayerId addPainted(Document& doc, const QRect& area, const QColor& colour, const LayerStyles& styles) {
    const LayerId id = doc.addLayer().value();
    doc.paintTarget(id).value()->fill(area, colour);
    doc.notifyPixelsChanged(id, area);
    if (styles.shows())
        setStyles(doc, id, styles);
    return id;
}

// A styled folder holding a styled layer and a plain one, and a layer clipped to a styled one above it.
struct Scene {
    Document doc{kCanvas, QColor(210, 205, 190)};
    LayerId folder, inner, plain, base, clipped;

    Scene() {
        folder = doc.addFolder().value();
        inner = addPainted(doc, QRect(60, 60, 120, 120), QColor(180, 60, 60), everyStyle());
        plain = addPainted(doc, QRect(150, 90, 90, 150), QColor(60, 140, 60), {});
        EXPECT_TRUE(doc.moveLayer(inner, folder, 0).ok());
        EXPECT_TRUE(doc.moveLayer(plain, folder, 1).ok());
        LayerStyles f;
        f.stroke.on = f.dropShadow.on = true;
        setStyles(doc, folder, f);
        base = addPainted(doc, QRect(360, 100, 140, 160), QColor(70, 70, 190), everyStyle());
        clipped = addPainted(doc, QRect(420, 60, 120, 120), QColor(220, 200, 40), everyStyle());
        LayerProps p = doc.layer(clipped)->props;
        p.clipping = true;
        EXPECT_TRUE(doc.setLayerProps(clipped, p).ok());
    }
};

QImage fresh(const Document& doc, int level) {
    const int block = 1 << level;
    QImage out(QSize((kCanvas.width() + block - 1) / block, (kCanvas.height() + block - 1) / block), QImage::Format_RGBA8888_Premultiplied);
    std::vector<QPoint> tiles;
    for (int y = 0; y * Tile::kSize < kCanvas.height(); ++y)
        for (int x = 0; x * Tile::kSize < kCanvas.width(); ++x)
            tiles.emplace_back(x, y);
    if (level == 0)
        Compositor::renderDisplayTiles(doc.layers(), tiles, doc.background(), &out);
    else
        Compositor::renderDisplayTilesReduced(doc.layers(), tiles, doc.background(), level, &out);
    return out;
}

void expectUpToDate(Document& doc, const char* after) {
    ASSERT_EQ(doc.projection(), fresh(doc, 0)) << after;
    ASSERT_EQ(doc.reducedDisplayImage(1), fresh(doc, 1)) << after << ", at half size";
}

InputSample at(double x, double y) {
    InputSample s;
    s.pos = QPointF(x, y);
    s.kind = PointerKind::Mouse;
    return s;
}

}

// What the canvas keeps from one change to the next is what a picture made afresh shows, whatever was changed.
TEST(StylesOnCanvas, EveryEditIsRedrawn) {
    Scene s;
    Document& doc = s.doc;
    int number = 0;
    // The thread check redraws after every edit too, and makes the picture afresh, which takes far longer, after some.
    const auto expectRedrawn = [&](const char* after) {
        if (thread_check::leftOut(number++)) {
            (void)doc.projection();
            (void)doc.reducedDisplayImage(1);
            return;
        }
        expectUpToDate(doc, after);
    };
    expectRedrawn("as built");
    const auto paint = [&](LayerId id, const QRect& area, const QColor& colour) {
        TileMap before;
        TiledImage* pixels = doc.paintTarget(id).value();
        for (const auto& [coord, tile] : pixels->tiles())
            before[coord] = tile;
        pixels->fill(area, colour);
        doc.notifyPixelsChanged(id, area);
        doc.commitPixelEdit(id, before, QStringLiteral("paint"));
    };
    paint(s.inner, QRect(100, 100, 4, 4), Qt::transparent);
    expectRedrawn("a hole in a styled layer in a styled folder");
    paint(s.plain, QRect(300, 200, 6, 6), Qt::black);
    expectRedrawn("a dot in a plain layer in a styled folder");
    paint(s.base, QRect(560, 300, 6, 6), Qt::black);
    expectRedrawn("a dot in a styled base");
    paint(s.clipped, QRect(380, 220, 6, 6), Qt::black);
    expectRedrawn("a dot in a clipped layer");
    ASSERT_TRUE(doc.moveLayersExactly({s.inner, s.base}, QPoint(23, -17)).ok());
    expectRedrawn("moved");
    ASSERT_TRUE(doc.moveLayer(s.inner, kNoLayer, 0).ok());
    expectRedrawn("out of the folder");
    for (const LayerId id : {s.folder, s.inner, s.base, s.clipped}) {
        LayerProps p = doc.layer(id)->props;
        p.visible = false;
        ASSERT_TRUE(doc.setLayerProps(id, p).ok());
        expectRedrawn("hidden");
        p.visible = true;
        p.opacity = 60;
        LayerStyles changed = everyStyle();
        changed.outerGlow.size = 90;
        p.styles = changed;
        ASSERT_TRUE(doc.setLayerProps(id, p).ok());
        expectRedrawn("shown, fainter, a wider glow");
    }
    ASSERT_TRUE(doc.setSelection(selection::rectangle(doc.size(), QRectF(0, 0, 420, 200), false)).ok());
    ASSERT_TRUE(doc.addLayerMask(s.base).ok());
    expectRedrawn("masked");
    ASSERT_TRUE(doc.setGlobalLight(30).ok());
    expectRedrawn("lit from elsewhere");
    ASSERT_TRUE(doc.deleteLayer(s.folder).ok());
    expectRedrawn("the folder gone");
    while (doc.undoStack()->canUndo()) {
        ASSERT_TRUE(doc.undo().ok());
        expectRedrawn("undone");
    }
}

// Zoomed out, a stroke shows from its blocks until the pen lifts: its styles too, as at full size.
TEST(StylesOnCanvas, StrokeShowsStylesAsItGoes) {
    for (const bool inFolder : {false, true}) {
        Scene zoomed, full;
        const LayerId Scene::* target = inFolder ? &Scene::plain : &Scene::base;
        std::array<std::unique_ptr<StrokeController>, 2> strokes;
        int i = 0;
        for (Scene* s : {&zoomed, &full}) {
            s->doc.setCurrentLayer(s->*target);
            (void)s->doc.reducedDisplayImage(1);
            StrokeController& stroke = *(strokes[static_cast<std::size_t>(i)] = std::make_unique<StrokeController>(&s->doc));
            stroke.paintInBackground([] {}, [&] { stroke.showPaint(); });
            BrushSettings st = defaultSettings(ToolType::Pencil);
            st.size = 300;  // 30 px
            ASSERT_TRUE(stroke.begin(at(40, 330), Qt::black, st));
            stroke.setViewLevel(i == 0 ? 1 : 0);
            for (int k = 1; k <= 5; ++k) {
                stroke.add(at(40 + k * 100, 330 - k * 20));
                stroke.waitUntilCaughtUp();
                stroke.showPaint();
                (void)s->doc.reducedDisplayImage(1);
            }
            ++i;
        }
        const QImage midway = zoomed.doc.reducedDisplayImage(1).copy();
        // The stroke's blocks are its own averages, which can round otherwise than a tile's.
        const QImage reference = full.doc.reducedDisplayImage(1);
        int most = 0;
        for (int y = 0; y < midway.height(); ++y)
            for (int x = 0; x < midway.width(); ++x)
                most = std::max({most, std::abs(qRed(midway.pixel(x, y)) - qRed(reference.pixel(x, y))),
                                 std::abs(qBlue(midway.pixel(x, y)) - qBlue(reference.pixel(x, y)))});
        EXPECT_LE(most, 2) << (inFolder ? "in a styled folder" : "a styled layer");
        EXPECT_NE(midway, fresh(zoomed.doc, 1)) << "the layer itself waits";
        for (const auto& stroke : strokes) {
            stroke->finishInBackground();
            while (stroke->isFinishing() && !stroke->isPainted())
                stroke->showPaint();
            stroke->finish();
        }
        expectUpToDate(zoomed.doc, "the stroke done, zoomed out");
        expectUpToDate(full.doc, "the stroke done");
    }
}

// At half size a style looks as it does at full size, averaged.
TEST(StylesOnCanvas, HalfSizeLooksTheSame) {
    // Of 255, for one style at its start values. A pixel is off by most where a thin line falls between two blocks.
    constexpr double kMean = 1.0;
    constexpr int kMost = 32;
    const LayerStyles all = everyStyle();
    std::vector<std::pair<const char*, LayerStyles>> each(7);
    each[0].first = "drop shadow", each[0].second.dropShadow = all.dropShadow;
    each[1].first = "outer glow", each[1].second.outerGlow = all.outerGlow;
    each[2].first = "pattern", each[2].second.pattern = all.pattern;
    each[3].first = "inner glow", each[3].second.innerGlow = all.innerGlow;
    each[4].first = "inner shadow", each[4].second.innerShadow = all.innerShadow;
    each[5].first = "stroke", each[5].second.stroke = all.stroke;
    each[6].first = "bevel", each[6].second.bevel = all.bevel;
    for (const auto& [name, styles] : each) {
        Document doc(kCanvas, QColor(120, 130, 150));
        addPainted(doc, kPaint, QColor(200, 90, 40), styles);
        const QImage full = doc.projection(), half = doc.reducedDisplayImage(1);
        double sum = 0.0;
        int most = 0;
        const QRect near = kPaint.adjusted(-40, -40, 40, 40);
        for (int y = near.top() / 2; y < near.bottom() / 2; ++y)
            for (int x = near.left() / 2; x < near.right() / 2; ++x) {
                int g = 0;
                for (const QPoint p : {QPoint(0, 0), QPoint(1, 0), QPoint(0, 1), QPoint(1, 1)})
                    g += qGreen(full.pixel(QPoint(x, y) * 2 + p));
                const int d = std::abs(qGreen(half.pixel(x, y)) - (g + 2) / 4);
                sum += d;
                most = std::max(most, d);
            }
        const double mean = sum / (near.width() / 2 * near.height() / 2);
        std::printf("[half size] %s: mean %.2f, most %d\n", name, mean, most);
        EXPECT_LE(mean, kMean) << name;
        EXPECT_LE(most, kMost) << name;
    }
}

// While it is dragged the layer goes without its styles; let go, the preview is what OK leaves, the pattern's place too.
TEST(StylesOnCanvas, TransformPreviewIsTheResult) {
    enum class What {
        Move,
        MoveSeveral,
        Turn,
        Folder
    };
    for (const What what : {What::Move, What::MoveSeveral, What::Turn, What::Folder}) {
        Scene s;
        Document& doc = s.doc;
        const LayerId id = what == What::Folder ? s.folder : s.base;
        doc.setCurrentLayer(id);
        MarqueeOptions options;
        options.preview = options.final;
        auto begun = what == What::Move          ? TransformSession::beginMove(doc, id, options)
                     : what == What::MoveSeveral ? TransformSession::beginMoveLayers(doc, {s.folder, s.base}, options)
                                                 : TransformSession::beginTransform(doc, id, TransformMode::Rotate, options);
        ASSERT_TRUE(begun.ok());
        TransformSession& session = *begun.value();
        ASSERT_EQ(session.image(), doc.projection());
        const QPointF from = session.sourceBounds().topLeft();
        session.beginDrag(
            what == What::Move || what == What::MoveSeveral ? TransformSession::Handle::Inside : TransformSession::Handle::Corner0, from);
        session.dragTo(from + QPointF(40, 25), {});
        const QImage dragged = session.image().copy();
        session.endDrag();
        const QImage rest = session.image().copy();
        EXPECT_NE(dragged, rest) << "the styles come back at rest";
        ASSERT_TRUE(session.commit().ok());
        EXPECT_EQ(doc.projection(), rest) << "what " << int(what);
        expectUpToDate(doc, "transformed");
    }
}

TEST(StylesOnCanvas, CutOutsArePaintAlone) {
    Document doc(kCanvas, Qt::white);
    const LayerId id = addPainted(doc, kPaint, Qt::red, everyStyle());
    const ClipboardImage whole = doc.copy(id).value();
    EXPECT_TRUE(whole.layers.front().props.styles);
    EXPECT_GT(whole.image.width(), kPaint.width()) << "other programs get the shadow";
    ASSERT_TRUE(doc.setSelection(selection::rectangle(doc.size(), QRectF(kPaint.adjusted(20, 20, -20, -20)), false)).ok());
    const ClipboardImage part = doc.copy(id).value();
    EXPECT_FALSE(part.layers.front().props.styles);
    EXPECT_EQ(part.image.size(), kPaint.adjusted(20, 20, -20, -20).size());
}

TEST(StylesOnCanvas, SelectionTakesPaintAlone) {
    Document doc(kCanvas, Qt::white);
    const LayerId folder = doc.addFolder().value();
    const LayerId id = addPainted(doc, kPaint, Qt::red, everyStyle());
    ASSERT_TRUE(doc.moveLayer(id, folder, 0).ok());
    for (const LayerId from : {id, folder}) {
        (void)doc.deselect();
        ASSERT_TRUE(doc.selectionFromLayer(from).ok());
        EXPECT_EQ(doc.selection()->bounds(true), kPaint);
    }
}

TEST(StylesOnCanvas, ExportsAndPreviewsShowThem) {
    Document doc(kCanvas, Qt::white);
    while (doc.layers().root().children.size() > 1)
        ASSERT_TRUE(doc.deleteLayer(doc.currentLayerId()).ok());
    const LayerId id = doc.currentLayerId();
    doc.paintTarget(id).value()->fill(kPaint, Qt::red);
    doc.notifyPixelsChanged(id, kPaint);
    LayerStyles s;
    s.stroke.on = true;
    s.stroke.size = 20;
    s.stroke.paint.colour = 0xff0000ff;
    setStyles(doc, id, s);
    const QPoint onStroke(kPaint.left() - 10, kPaint.center().y());
    DocumentContent content;
    content.state = doc.state();
    EXPECT_EQ(io::flattenedPicture(content, false).pixel(onStroke), qRgb(0, 0, 255));
    EXPECT_GT(io::mergedLayer(content).pixel(onStroke.x(), onStroke.y())[2], 0) << "one plain layer alone isn't taken as it is";
    const QImage cell = doc.cellThumbnail(0, 0, 96);
    EXPECT_GT(qBlue(cell.pixel(onStroke * cell.width() / kCanvas.width())), qRed(cell.pixel(onStroke * cell.width() / kCanvas.width())));
}

// The Layer Styles dialog's preview is only shown: the layers, their undo steps and what a tool reads of them stay, and ending it, or
// an edit, puts the canvas back.
TEST(StylesOnCanvas, PreviewKeepsNothing) {
    Document doc{kCanvas, QColor(210, 205, 190)};
    const LayerId id = addPainted(doc, kPaint, QColor(180, 60, 60), {});
    const int steps = doc.undoStack()->count();
    const QImage before = doc.projection().copy();
    LayerStyles s = everyStyle();
    s.setGlobalLight(45);
    doc.previewLayerStyles({id}, {}, s, 45);
    const QImage shown = doc.projection().copy();
    EXPECT_NE(shown, before);
    EXPECT_TRUE(doc.showsStyles());
    EXPECT_FALSE(doc.layer(id)->props.styles) << "the layer itself has none";
    EXPECT_FALSE(doc.state().layers.find(id)->props.styles);
    EXPECT_EQ(doc.globalLight(), LayerStyles::kDefaultLight);
    EXPECT_EQ(doc.undoStack()->count(), steps);
    doc.endStylesPreview();
    EXPECT_EQ(doc.projection(), before);
    EXPECT_FALSE(doc.showsStyles());

    doc.previewLayerStyles({id}, {}, s, 45);
    (void)doc.projection();
    ASSERT_TRUE(doc.applyLayerStyles({id}, {}, s, 45).ok());
    EXPECT_EQ(doc.projection(), shown) << "kept, it looks as it did in the preview";
    EXPECT_EQ(doc.undoStack()->count(), steps + 1);
    EXPECT_EQ(doc.globalLight(), 45);
    ASSERT_TRUE(doc.undo().ok());
    EXPECT_EQ(doc.projection(), before);
    EXPECT_EQ(doc.globalLight(), LayerStyles::kDefaultLight);
    EXPECT_FALSE(doc.layer(id)->props.styles);
}

// OK with nothing changed, or only settings of styles that are off at their start values, is no undo step.
TEST(StylesOnCanvas, UntouchedStylesAreNoStep) {
    Document doc{kCanvas, Qt::white};
    const LayerId id = addPainted(doc, kPaint, Qt::red, {});
    const int steps = doc.undoStack()->count();
    EXPECT_EQ(doc.applyLayerStyles({id}, {}, LayerStyles(), doc.globalLight()).error(), EditError::NoChange);
    EXPECT_FALSE(doc.layer(id)->props.styles);
    ASSERT_TRUE(doc.applyLayerStyles({id}, {}, everyStyle(), doc.globalLight()).ok());
    EXPECT_EQ(doc.applyLayerStyles({id}, {}, everyStyle(), doc.globalLight()).error(), EditError::NoChange);
    EXPECT_EQ(doc.undoStack()->count(), steps + 1);
}

// Turning the canvas's light in the dialog lights the layers of every other frame too, in the same undo step.
TEST(StylesOnCanvas, OkRelightsEveryFrame) {
    Document doc{QSize(128, 128), Qt::white};
    LayerProps props = doc.currentLayer()->props;
    props.styles = everyStyle();
    ASSERT_TRUE(doc.setLayerProps(props.id, props).ok());
    ASSERT_TRUE(doc.addFrames(1).ok());
    const auto lightOf = [&doc](int beat) {
        const auto stack = doc.frameStack(beat);
        for (const LayerNode& n : stack.root().children)
            if (n.props.styles)
                return n.props.styles->dropShadow.light.angle;
        return 0;
    };
    ASSERT_EQ(lightOf(0), LayerStyles::kDefaultLight);
    const LayerId shown = doc.currentLayerId();
    ASSERT_NE(shown, props.id);
    LayerStyles s;
    s.stroke.on = true;
    s.setGlobalLight(-30);
    const int steps = doc.undoStack()->count();
    doc.previewLayerStyles({shown}, {}, s, -30);
    EXPECT_EQ(lightOf(0), LayerStyles::kDefaultLight) << "the other frames wait for OK";
    ASSERT_TRUE(doc.applyLayerStyles({shown}, {}, s, -30).ok());
    EXPECT_EQ(doc.undoStack()->count(), steps + 1);
    EXPECT_EQ(lightOf(0), -30);
    ASSERT_TRUE(doc.undo().ok());
    EXPECT_EQ(lightOf(0), LayerStyles::kDefaultLight);
}

// Paste and Clear Layer Styles change every chosen layer, a locked one too, in one undo step.
TEST(StylesOnCanvas, PasteAndClearTakeAllChosen) {
    Document doc{kCanvas, Qt::white};
    const LayerId a = addPainted(doc, kPaint, Qt::red, {}), b = addPainted(doc, kPaint.translated(40, 40), Qt::blue, {});
    LayerProps locked = doc.layer(a)->props;
    locked.locked = true;
    ASSERT_TRUE(doc.setLayerProps(a, locked).ok());
    const int steps = doc.undoStack()->count();
    ASSERT_TRUE(doc.pasteLayerStyles({a, b}, everyStyle()).ok());
    EXPECT_TRUE(doc.layer(a)->props.styles.shows() && doc.layer(b)->props.styles.shows());
    EXPECT_EQ(doc.undoStack()->count(), steps + 1);
    ASSERT_TRUE(doc.clearLayerStyles({a, b}).ok());
    EXPECT_FALSE(doc.layer(a)->props.styles || doc.layer(b)->props.styles);
    EXPECT_EQ(doc.undoStack()->count(), steps + 2);
    EXPECT_EQ(doc.clearLayerStyles({a, b}).error(), EditError::NoChange);
}

// OK with several layers chosen gives each of them the styles changed in the dialog, whole, and leaves their other styles: in one undo
// step, and as the preview showed them.
TEST(StylesOnCanvas, OnlyChangedStylesReachAll) {
    Document doc{kCanvas, Qt::white};
    LayerStyles other;
    other.dropShadow.on = true;
    other.dropShadow.size = 25;
    other.stroke.on = true;
    other.stroke.size = 9;
    const LayerId a = addPainted(doc, kPaint, Qt::red, everyStyle());
    const LayerId b = addPainted(doc, kPaint.translated(40, 40), Qt::blue, other), bare = addPainted(doc, kPaint, Qt::green, {});
    const LayerStyles from = *doc.layer(a)->props.styles;
    LayerStyles to = from;
    to.stroke.size = 3;
    to.innerShadow.on = false;
    const int steps = doc.undoStack()->count();
    doc.previewLayerStyles({a, b, bare}, from, to, doc.globalLight());
    const QImage shown = doc.projection().copy();
    EXPECT_EQ(doc.layer(b)->props.styles->stroke.size, 9) << "a preview changes no layer";
    ASSERT_TRUE(doc.applyLayerStyles({a, b, bare}, from, to, doc.globalLight()).ok());
    EXPECT_EQ(doc.projection(), shown);
    EXPECT_EQ(doc.undoStack()->count(), steps + 1);
    EXPECT_EQ(*doc.layer(a)->props.styles, to);
    LayerStyles expected = other;
    expected.stroke = to.stroke;
    expected.innerShadow = to.innerShadow;
    EXPECT_EQ(*doc.layer(b)->props.styles, expected);
    EXPECT_TRUE(doc.layer(bare)->props.styles->stroke.on);
    EXPECT_FALSE(doc.layer(bare)->props.styles->dropShadow.on) << "not changed in the dialog";
    ASSERT_TRUE(doc.undo().ok());
    EXPECT_EQ(*doc.layer(b)->props.styles, other);
    EXPECT_FALSE(doc.layer(bare)->props.styles);
}

// Turning Global Light is no change to the styles that use it: every layer follows it with its own settings.
TEST(StylesOnCanvas, LightAloneSharesNoStyle) {
    Document doc{kCanvas, Qt::white};
    LayerStyles other;
    other.dropShadow.on = true;
    other.dropShadow.size = 25;
    const LayerId a = addPainted(doc, kPaint, Qt::red, everyStyle()), b = addPainted(doc, kPaint, Qt::blue, other);
    const LayerStyles from = *doc.layer(a)->props.styles;
    LayerStyles to = from;
    to.setGlobalLight(45);
    ASSERT_TRUE(doc.applyLayerStyles({a, b}, from, to, 45).ok());
    other.setGlobalLight(45);
    EXPECT_EQ(*doc.layer(b)->props.styles, other);
    EXPECT_EQ(*doc.layer(a)->props.styles, to);
}
