#include "CanvasFrames.h"
#include "ScreenshotSupport.h"
#include "core/document/Document.h"
#include "core/input/TabletStats.h"
#include "core/document/TransformSession.h"
#include "core/selection/SelectionOps.h"
#include "core/tools/ToolBox.h"
#include "ui/CanvasView.h"
#include "ui/DocumentTabs.h"
#include "ui/Theme.h"

#include <QCoreApplication>
#include <QImage>
#include <QMouseEvent>
#include <QPainter>
#include <QRandomGenerator>

#include <gtest/gtest.h>

#include <cstdlib>
#include <memory>
#include <optional>

using namespace doodlebold;
using test::Match;

// What the canvas shows, drawn by OpenGL, against the layers composited afresh.
namespace {

// Not a whole number of 64 px tiles, so the last ones are part off the canvas; a multiple of 8, so that a view of kView at 25 %, 50 %,
// 100 % and 200 % has the canvas's pixels on the screen's and the compositor's picture is what each screen pixel should show.
const QSize kDoc(1000, 712);
const QSize kView(640, 400);
constexpr double kZooms[] = {0.25, 0.5, 1.0, 2.0};
// What a channel may be off by where a screen pixel shows one pixel of a picture: OpenGL's filtering weighs its neighbours by nothing,
// but may round (llvmpipe is exact, a graphics card places a sample to a 256th of a pixel).
constexpr int kRounding = 2;

// A texture this large holds a part of kDoc, 256 px of it round what the part draws: three parts across and two down.
constexpr int kSmallTexture = 1024 - 128;

int levelAt(double zoom) {
    return zoom <= 0.25 ? 2 : zoom <= 0.5 ? 1 : 0;
}

// Opaque noise: any two neighbouring pixels differ, so a picture a pixel off is far off.
QImage noise(const QSize& size, quint32 seed) {
    QImage img(size, QImage::Format_ARGB32_Premultiplied);
    QRandomGenerator random(seed);
    for (int y = 0; y < size.height(); ++y) {
        auto* row = reinterpret_cast<QRgb*>(img.scanLine(y));
        for (int x = 0; x < size.width(); ++x)
            row[x] = random.generate() | 0xff000000u;
    }
    return img;
}

// Squares of kCell px in colours of their own, `offset` px to the right and down.
constexpr int kCell = 64;
QImage cells(const QSize& size, int offset, quint32 seed) {
    QImage img(size, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    QPainter p(&img);
    QRandomGenerator random(seed);
    for (int y = offset; y < size.height(); y += kCell)
        for (int x = offset; x < size.width(); x += kCell)
            p.fillRect(x, y, kCell, kCell, QColor::fromRgb(random.generate() | 0xff000000u));
    return img;
}

struct Canvas {
    TabletStats stats;
    Document doc;
    ToolBox tools;
    std::unique_ptr<CanvasView> view;
    std::unique_ptr<test::ShownFrames> frames;

    // `largestTexture` px a side is the most the graphics are taken to hold, which cuts a larger canvas into several (0: their own).
    explicit Canvas(const QImage& picture = noise(kDoc, 1), int largestTexture = 0) : doc(picture.size(), Qt::white) {
        write(picture);
        CanvasView::setLargestTextureForTesting(largestTexture);
        view = std::make_unique<CanvasView>(&doc, &stats);
        view->setToolBox(&tools);
        view->setFastZoomedOut(false);
        view->setBrushOutline(false);
        BrushOptions o = tools.options();
        o.stabilizer = StabilizerLevel{0};  // the stroke goes where the pointer does
        tools.setOptions(o);
        tools.setColor(Qt::black);
        frames = std::make_unique<test::ShownFrames>(*view);
        view->resize(kView);
        view->show();
        EXPECT_TRUE(test::waitUntil([&] { return view->isValid() && frames->count() > 0; }));
        CanvasView::setLargestTextureForTesting(0);
        view->resetView();
    }

    void write(const QImage& picture) {
        doc.paintTarget(doc.currentLayerId()).value()->writeImage(picture, {0, 0});
        doc.notifyPixelsChanged(doc.currentLayerId(), doc.rect());
    }
    void addLayer(const QImage& picture, BlendMode mode, int opacity) {
        ASSERT_TRUE(doc.addLayer().ok());
        write(picture);
        LayerProps props = doc.currentLayer()->props;
        props.mode = mode;
        props.opacity = opacity;
        if (props != doc.currentLayer()->props) {
            ASSERT_TRUE(doc.setLayerProps(doc.currentLayerId(), props).ok());
        }
    }
    void look(double zoom, double degrees = 0.0) {
        view->resetView();
        view->setZoom(zoom, view->rect().center());
        view->centreOn(QPointF(doc.rect().width() / 2.0, doc.rect().height() / 2.0));
        view->setRotation(degrees);
    }

    QPointF onScreen(const QPointF& docPoint) const { return test::widgetToDocument(*view).inverted().map(docPoint); }
    void send(QEvent::Type type, const QPointF& docPoint) {
        const QPointF at = onScreen(docPoint);
        const bool up = type == QEvent::MouseButtonRelease;
        QMouseEvent e(type, at, view->mapToGlobal(at), type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                      up ? Qt::NoButton : Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(view.get(), &e);
    }
    void press(const QPointF& at) { send(QEvent::MouseButtonPress, at); }
    void move(const QPointF& at) { send(QEvent::MouseMove, at); }
    void release(const QPointF& at) { send(QEvent::MouseButtonRelease, at); }
    void drag(const QPointF& from, const QPointF& to) {
        constexpr int kSteps = 12;
        press(from);
        for (int i = 1; i <= kSteps; ++i)
            move(from + (to - from) * (double(i) / kSteps));
    }

    // The last frame on the screen against the layers, at the zoom it's shown at, not turned.
    Match match() {
        const int level = levelAt(view->zoom());
        return test::compareUpright(*view, frames->last(), level > 0 ? test::reducedLayersOf(doc, level) : test::layersOf(doc), level,
                                    kRounding);
    }
    // Waits for the canvas to show its layers, without asking it for a frame.
    testing::AssertionResult showsLayers() {
        Match m;
        int seen = -1;
        const bool shown = test::waitUntil([&] {
            if (frames->count() == seen)
                return false;
            seen = frames->count();
            m = match();
            return m.compared > 0 && m.off == 0;
        });
        return shown ? testing::AssertionSuccess() : testing::AssertionFailure() << m;
    }
};

}

// At each zoom the canvas shows the picture of its layers, a multiplied and a half see-through one among them, pixel for pixel.
TEST(CanvasPicture, MatchesLayersAtEveryZoomOnGl) {
    DOODLEBOLD_NEEDS_SHOWN_FRAMES();
    Canvas c;
    c.addLayer(cells(kDoc, 0, 2), BlendMode::Multiply, 70);
    c.addLayer(cells(kDoc, 300, 3), BlendMode::Normal, 45);
    for (const double zoom : kZooms) {
        c.look(zoom);
        EXPECT_TRUE(c.showsLayers()) << "zoom " << zoom;
    }
}

// Turned and flipped too. A screen pixel then lies across several of the canvas's, so the picture is of flat squares, and the pixels
// compared are those whose neighbourhood is all of one colour: every way of smoothing gives that colour.
TEST(CanvasPicture, MatchesLayersTurnedOnGl) {
    DOODLEBOLD_NEEDS_SHOWN_FRAMES();
    constexpr double kReach = 2.0;  // screen px round a pixel that smoothing may read: a pixel of the reduced picture and half of the next
    constexpr double kLeastCompared = 0.2;  // of the canvas in view: at 25 % the edges, 8 screen px apart, leave a quarter of it
    Canvas c(cells(kDoc, 0, 2));
    c.addLayer(cells(kDoc, kCell / 2, 3), BlendMode::Multiply, 60);
    const QImage layers = test::layersOf(c.doc);
    for (const bool flipped : {false, true})
        for (const double degrees : {0.0, 30.0, 90.0, -135.0})
            for (const double zoom : kZooms) {
                SCOPED_TRACE(testing::Message() << "zoom " << zoom << ", " << degrees << (flipped ? " degrees, flipped" : " degrees"));
                c.look(zoom, degrees);
                if (flipped)
                    c.view->toggleFlip();
                ASSERT_TRUE(c.frames->next());
                const QImage& frame = c.frames->last();
                const QTransform toDoc = test::widgetToDocument(*c.view);
                const double reach = kReach / zoom;
                Match m;
                int inside = 0;
                for (int y = 0; y < frame.height(); ++y)
                    for (int x = 0; x < frame.width(); ++x) {
                        const QPointF at = toDoc.map(QPointF(x + 0.5, y + 0.5));
                        if (!QRectF(layers.rect()).contains(at))
                            continue;
                        ++inside;
                        const QRectF round(at.x() - reach, at.y() - reach, 2 * reach, 2 * reach);
                        if (!QRectF(layers.rect()).adjusted(0, 0, -1, -1).contains(round))
                            continue;
                        const QRgb wanted = layers.pixel(at.toPoint());
                        if (layers.pixel(round.topLeft().toPoint()) != wanted || layers.pixel(round.topRight().toPoint()) != wanted ||
                            layers.pixel(round.bottomLeft().toPoint()) != wanted || layers.pixel(round.bottomRight().toPoint()) != wanted)
                            continue;
                        const int by = test::differenceOf(frame.pixel(x, y), wanted);
                        if (by > kRounding && m.off++ == 0)
                            m.firstOff = QPoint(x, y);
                        m.most = std::max(m.most, by);
                        ++m.compared;
                    }
                EXPECT_EQ(m.off, 0) << m;
                EXPECT_GE(m.compared, kLeastCompared * inside);
            }
}

// A stroke across many tiles, its undo and its redo each reach the screen by themselves, everywhere, and at the other zooms after: their
// pictures are kept apart, and each has to hear of the change. So do the textures of a canvas cut into several, under the stroke or not.
TEST(CanvasPicture, StrokeUndoAndRedoShowOnGl) {
    DOODLEBOLD_NEEDS_SHOWN_FRAMES();
    for (const auto& [zoom, largestTexture] : {std::pair{1.0, 0}, std::pair{0.25, 0}, std::pair{1.0, kSmallTexture}}) {
        Canvas c(noise(kDoc, 1), largestTexture);
        ASSERT_TRUE(c.tools.selectToolOfType(ToolType::Pencil));
        for (const double z : kZooms) {
            c.look(z);
            ASSERT_TRUE(c.showsLayers()) << "each zoom has its picture before the stroke";
        }
        c.look(zoom);
        SCOPED_TRACE(testing::Message() << "zoom " << zoom << (largestTexture ? ", cut" : ""));
        const QImage before = test::layersOf(c.doc);
        c.drag({250, 200}, {740, 500});
        c.release({740, 500});
        ASSERT_TRUE(test::waitUntil([&] { return !c.view->isPainting() && !c.view->isStrokeFinishing(); }));
        const QImage painted = test::layersOf(c.doc);
        ASSERT_NE(painted, before);
        EXPECT_TRUE(c.showsLayers()) << "painted";
        ASSERT_TRUE(c.doc.undo().ok());
        ASSERT_EQ(test::layersOf(c.doc), before);
        EXPECT_TRUE(c.showsLayers()) << "undone";
        ASSERT_TRUE(c.doc.redo().ok());
        ASSERT_EQ(test::layersOf(c.doc), painted);
        EXPECT_TRUE(c.showsLayers()) << "redone";
        for (const double z : kZooms) {
            c.look(z);
            EXPECT_TRUE(c.showsLayers()) << "redone, then looked at from zoom " << z;
        }
    }
}

// From the first of its paint until its layer has it, no frame takes back any of a stroke: not between the pen's last move and its
// lift, nor as the zoomed-out view's own picture of the stroke gives way to the layer's.
TEST(CanvasPicture, StrokeNeverVanishesOnGl) {
    DOODLEBOLD_NEEDS_SHOWN_FRAMES();
    // Levels a pixel may lighten: 7 here, as the brush takes up some of the white under it. Well under kDark, which a frame without the stroke
    // takes back.
    constexpr int kTakenBack = 32;
    constexpr int kDark = 100;  // levels the stroke darkens the white by, and more
    constexpr int kSteps = 8;
    constexpr int kFastSteps = 10;
    QImage white(kDoc, QImage::Format_ARGB32_Premultiplied);
    white.fill(Qt::white);
    Canvas c(white);
    ASSERT_TRUE(c.tools.selectToolOfType(ToolType::WaterColor));  // the slowest: it goes on painting after the pen lifts
    BrushSettings brush = c.tools.settings();
    brush.size = 1000;  // 100 px
    c.tools.setSettings(brush);
    const QPointF from(250, 200), to(740, 500);
    for (const double zoom : {1.0, 0.41, 0.25}) {
        SCOPED_TRACE(testing::Message() << "zoom " << zoom);
        c.look(zoom);
        ASSERT_TRUE(c.frames->next());
        QImage previous = c.frames->last();
        int takenBack = 0, darkest = 0;
        c.frames->onFrame = [&](const QImage& frame) {
            for (int y = 0; y < frame.height(); ++y)
                for (int x = 0; x < frame.width(); ++x) {
                    takenBack = std::max(takenBack, qGreen(frame.pixel(x, y)) - qGreen(previous.pixel(x, y)));
                    darkest = std::max(darkest, qGreen(white.pixel(0, 0)) - qGreen(frame.pixel(x, y)));
                }
            previous = frame;
        };
        c.press(from);
        for (int i = 1; i <= kSteps; ++i) {
            c.move(from + (to - from) * (double(i) / kSteps));
            EXPECT_TRUE(c.frames->next()) << "move " << i << " shows";
        }
        EXPECT_TRUE(test::waitUntil([&] { return darkest > kDark; })) << "the stroke shows before the pen lifts";
        for (int i = 1; i <= kFastSteps; ++i)  // too fast for the brush, so there's paint to come after the lift
            c.move(to + QPointF(i % 2 ? -450 : 0, -15 * i));
        c.release(to);
        EXPECT_TRUE(c.view->isStrokeFinishing()) << "still painting as the pen lifts";
        const int lifted = c.frames->count();
        ASSERT_TRUE(test::waitUntil([&] { return !c.view->isPainting() && !c.view->isStrokeFinishing(); }));
        EXPECT_GT(c.frames->count(), lifted) << "frames of the paint that came after the lift";
        c.view->update();
        EXPECT_TRUE(c.frames->next()) << "the layer's own picture of it";
        c.frames->onFrame = {};
        EXPECT_LE(takenBack, kTakenBack);
        ASSERT_TRUE(c.doc.undo().ok());
    }
}

namespace {

// Layers below, moved and above, for the pictures a dragged layer is drawn between. The moved one is either see-through with nothing
// but the moved pixels on it, or solid with pixels that stay: while it's dragged, moved pixels let what stays under them through, as if
// they were on a layer of their own (FloatingPreview).
struct Stack : Canvas {
    static constexpr QRect kLifted{300, 220, 260, 180};

    explicit Stack(bool seeThrough, int largestTexture = 0) : Canvas(cells(kDoc, 0, 2), largestTexture) {
        QImage moving = cells(kDoc, kCell / 2, 3);
        if (seeThrough) {
            const QImage lifted = moving.copy(kLifted);
            moving.fill(Qt::transparent);
            QPainter(&moving).drawImage(kLifted.topLeft(), lifted);
        }
        addLayer(moving, BlendMode::Normal, seeThrough ? 60 : 100);
        const LayerId moved = doc.currentLayerId();
        addLayer(cells(kDoc, 400, 4), BlendMode::Normal, 50);
        doc.setCurrentLayer(moved);
        EXPECT_TRUE(doc.setSelection(selection::marquee(kDoc, kLifted.topLeft(), kLifted.bottomRight())).ok());
        view->setSelectionVisible(false);  // its ants would lie over the picture
        tools.setFixedTool(FixedTool::Marquee);
    }

    // A frame of the drag that OpenGL drew, with the pointer at `at`. The drag settles for the CPU's picture once no move has come for
    // CanvasView::kSettleMs, which a busy machine can take over one frame: then the pointer moves away and back.
    QImage draggedFrame(const QPointF& at) {
        QImage drawn;
        const auto byOpenGl = [this] { return view->transformSession() && view->transformSession()->gpuPreviewActive(); };
        frames->onFrame = [&](const QImage& frame) {
            if (byOpenGl())
                drawn = frame;
        };
        EXPECT_TRUE(test::waitUntil([&] {
            if (drawn.isNull() && !byOpenGl()) {
                move(at + QPointF(1, 1));
                move(at);
            }
            return !drawn.isNull();
        })) << "drawn by OpenGL";
        frames->onFrame = {};
        return drawn;
    }
};

}

// A selection's pixels moved by dragging it: while it's dragged (drawn by OpenGL between the layers below and above), when it's let go,
// and as committed, the canvas shows the layers with them there. On a canvas too large for one texture the drag is drawn without
// OpenGL's part in it, and looks the same.
TEST(CanvasPicture, MovedSelectionShowsOnGl) {
    DOODLEBOLD_NEEDS_SHOWN_FRAMES();
    struct Case {
        double zoom;
        bool seeThrough;
        int largestTexture;
    };
    for (const Case& k : {Case{1.0, false, 0}, Case{2.0, false, 0}, Case{0.5, false, 0}, Case{1.0, true, 0}, Case{0.5, true, 0},
                          Case{1.0, false, kSmallTexture}}) {
        SCOPED_TRACE(testing::Message() << "zoom " << k.zoom << (k.seeThrough ? ", see-through" : "") << (k.largestTexture ? ", cut" : ""));
        Stack c(k.seeThrough, k.largestTexture);
        c.look(k.zoom);
        ASSERT_TRUE(c.showsLayers());
        const QPointF from = QRectF(Stack::kLifted).center(), to = from + QPointF(48, 32);
        c.drag(from, to);
        ASSERT_NE(c.view->transformSession(), nullptr);
        QImage dragged;
        if (k.largestTexture == 0) {
            dragged = c.draggedFrame(to);
        } else {
            ASSERT_TRUE(c.frames->next());
            ASSERT_FALSE(c.view->transformSession()->gpuPreviewActive());
            dragged = c.frames->last();
        }
        c.release(to);
        ASSERT_TRUE(c.frames->next());
        const QImage dropped = c.frames->last();
        c.view->commitTransform();
        ASSERT_EQ(c.view->transformSession(), nullptr);
        EXPECT_TRUE(c.showsLayers()) << "committed";
        const int level = levelAt(k.zoom);
        const QImage layers = level > 0 ? test::reducedLayersOf(c.doc, level) : test::layersOf(c.doc);
        const Match whileDragged = test::compareUpright(*c.view, dragged, layers, level, kRounding);
        const Match whenDropped = test::compareUpright(*c.view, dropped, layers, level, kRounding);
        EXPECT_EQ(whileDragged.off, 0) << "dragged: " << whileDragged;
        EXPECT_EQ(whenDropped.off, 0) << "dropped: " << whenDropped;
    }
}

// The same for a box pulled out of shape by a corner, without and with Perspective, away from its outline and handles, which are drawn
// over the picture. The drag and the result have one quality.
TEST(CanvasPicture, TransformedLayerShowsOnGl) {
    DOODLEBOLD_NEEDS_SHOWN_FRAMES();
    constexpr double kHandles = 16;  // screen px round the box's outline that its line and handles may cover
    constexpr int kKernel = 6;  // levels OpenGL's picture of the pulled pixels may be off the compositor's: 1 here (llvmpipe)
    constexpr int kGuideLines = 2000;  // px Deform's seven guide lines, 1 px wide, take inside the box: 1,625 here
    for (const TransformMode mode : {TransformMode::Freeform, TransformMode::Deform}) {
        SCOPED_TRACE(mode == TransformMode::Freeform ? "Freeform" : "Deform");
        Stack c(true);
        FixedToolOptions o = c.tools.fixedOptions();
        o.marquee.dragging = o.marquee.preview = o.marquee.final = transform::Interpolation::Bicubic;
        o.marquee.perspective = 50;
        c.tools.setFixedOptions(o);
        c.look(1.0);
        ASSERT_TRUE(c.view->beginTransform(mode));
        const TransformSession* session = c.view->transformSession();
        const QPointF corner = session->floatingQuad().corner[2];
        c.drag(corner, corner + QPointF(70, 50));
        const QImage dragged = c.draggedFrame(corner + QPointF(70, 50));
        const transform::Quad quad = session->floatingQuad();
        c.release(corner + QPointF(70, 50));
        c.view->commitTransform();
        EXPECT_TRUE(c.showsLayers()) << "committed";
        const auto nearOutline = [&](const QPoint& p) {
            const QPointF at(p.x() + 0.5, p.y() + 0.5);
            for (std::size_t i = 0; i < quad.corner.size(); ++i) {
                const QPointF a = c.onScreen(quad.corner[i]), along = c.onScreen(quad.corner[(i + 1) % quad.corner.size()]) - a;
                const double t = std::clamp(QPointF::dotProduct(at - a, along) / QPointF::dotProduct(along, along), 0.0, 1.0);
                if (QLineF(at, a + along * t).length() <= kHandles)
                    return true;
            }
            return false;
        };
        const Match m = test::compareUpright(*c.view, dragged, test::layersOf(c.doc), 0, kKernel, nearOutline);
        EXPECT_LE(m.off, mode == TransformMode::Deform ? kGuideLines : 0) << m;
    }
}

// A layer with styles that reach past its paint keeps them while it is moved, resized, pulled out of shape and warped. The stroke has
// one colour, so the styles show by it alone: a shadow or an outline carried with the picture isn't the one drawn afresh round it.
TEST(CanvasPicture, DraggedLayerKeepsStylesOnGl) {
    DOODLEBOLD_NEEDS_SHOWN_FRAMES();
    const QRect paint(kDoc.width() / 2 - 60, kDoc.height() / 2 - 50, 120, 100);
    const QRgb strokeColour = qRgb(16, 32, 240);
    constexpr int kStroke = 12;  // px, wide enough to be hit in its middle under any of the shapes
    constexpr int kNear = 40;  // levels a channel of the stroke's colour may be off, for the layer edge's softness
    for (const std::optional<TransformMode> mode : {std::optional<TransformMode>(), std::optional(TransformMode::Resize),
                                                    std::optional(TransformMode::Deform), std::optional(TransformMode::Warp)}) {
        SCOPED_TRACE(mode ? transformModeKey(*mode).toStdString() : "moved");
        QImage picture(kDoc, QImage::Format_ARGB32_Premultiplied);
        picture.fill(Qt::transparent);
        {
            QPainter p(&picture);
            p.fillRect(paint, Qt::red);
        }
        Canvas c(QImage(kDoc, QImage::Format_ARGB32_Premultiplied));
        c.write(picture);
        LayerStyles styles;
        styles.stroke.on = styles.dropShadow.on = true;
        styles.stroke.size = kStroke;
        styles.stroke.paint.colour = strokeColour;
        ASSERT_TRUE(c.doc.pasteLayerStyles({c.doc.currentLayerId()}, styles).ok());
        c.look(1.0);
        ASSERT_TRUE(c.view->beginTransform(mode.value_or(TransformMode::Resize)));
        const TransformSession* session = c.view->transformSession();
        const bool byCorner = mode.has_value();
        const QPointF from = byCorner ? QPointF(paint.right() + 1, paint.bottom() + 1) : QPointF(paint.center());
        const QPointF to = from + QPointF(40, 30);
        c.drag(from, to);
        const auto until = c.frames->count();
        c.view->update();
        ASSERT_TRUE(test::waitUntil([&] { return c.frames->count() > until; }));
        ASSERT_TRUE(session->gpuPreviewActive()) << "the graphics card draws the drag";
        const QImage dragged = c.frames->last();
        const auto land = session->floatingLanding();
        // Half the stroke's width past the middle of each half of each side, away from the handles.
        const double half = kStroke / 2.0;
        int seen = 0, asked = 0;
        for (const double along : {0.25, 0.75})
            for (const QPointF& p : {QPointF(paint.left() + along * paint.width(), paint.top() - half),
                                     QPointF(paint.left() + along * paint.width(), paint.bottom() + 1 + half),
                                     QPointF(paint.left() - half, paint.top() + along * paint.height()),
                                     QPointF(paint.right() + 1 + half, paint.top() + along * paint.height())}) {
                const QRgb got = dragged.pixel(c.onScreen(land(p)).toPoint());
                ++asked;
                seen += std::abs(qRed(got) - qRed(strokeColour)) <= kNear && std::abs(qGreen(got) - qGreen(strokeColour)) <= kNear &&
                                std::abs(qBlue(got) - qBlue(strokeColour)) <= kNear
                            ? 1
                            : 0;
            }
        EXPECT_EQ(seen, asked);
        EXPECT_TRUE(test::saveScreenshot(QPixmap::fromImage(dragged),
                                         QStringLiteral("styled_drag_%1").arg(mode ? transformModeKey(*mode) : QStringLiteral("move"))));
        c.release(to);
        ASSERT_TRUE(c.frames->next());
        EXPECT_TRUE(test::saveScreenshot(QPixmap::fromImage(c.frames->last()),
                                         QStringLiteral("styled_drop_%1").arg(mode ? transformModeKey(*mode) : QStringLiteral("move"))));
        c.view->commitTransform();
    }
}

// The canvas shows its layers after a change of its window's size, and of the canvas's own, which needs textures of another size.
TEST(CanvasPicture, ShowsLayersInAnotherSizeOnGl) {
    DOODLEBOLD_NEEDS_SHOWN_FRAMES();
    Canvas c;
    for (const double zoom : {1.0, 0.25}) {
        SCOPED_TRACE(testing::Message() << "zoom " << zoom);
        for (const QSize& size : {QSize(800, 560), QSize(320, 240), kView}) {
            c.view->resize(size);
            c.look(zoom);
            EXPECT_TRUE(test::waitUntil([&] { return c.frames->last().size() == size; }));
            EXPECT_TRUE(c.showsLayers()) << "view " << size.width() << " x " << size.height();
        }
    }
    ASSERT_TRUE(c.doc.rotateCanvas(true).ok());
    ASSERT_EQ(c.doc.size(), kDoc.transposed());
    for (const double zoom : {1.0, 0.25}) {
        c.look(zoom);
        c.view->centreOn(QPointF(kDoc.height() / 2.0, 800));  // where the canvas wasn't before it was turned
        EXPECT_TRUE(c.showsLayers()) << "canvas turned, zoom " << zoom;
    }
    ASSERT_TRUE(c.doc.undo().ok());
    c.look(1.0);
    EXPECT_TRUE(c.showsLayers()) << "turned back";
}

// The canvas loses its OpenGL context, and all it had in it, when it moves to another window. It shows its layers in the new one, draws a
// drag there, and goes on with the drag in a third.
TEST(CanvasPicture, ShowsLayersInANewContextOnGl) {
    DOODLEBOLD_NEEDS_SHOWN_FRAMES();
    QWidget first, second;  // before the canvas, which goes first
    Stack c(false);
    c.look(1.0);
    ASSERT_TRUE(c.showsLayers());
    const auto moveTo = [&](QWidget& window) {
        window.resize(700, 500);
        window.show();
        bool lost = false;
        QObject::connect(c.view->context(), &QOpenGLContext::aboutToBeDestroyed, &window, [&lost] { lost = true; });
        c.view->setParent(&window);
        c.view->resize(kView);
        c.view->show();
        EXPECT_TRUE(lost) << "it has a new context";
        EXPECT_TRUE(c.frames->next());
    };
    moveTo(first);
    for (const double zoom : kZooms) {
        c.look(zoom);
        EXPECT_TRUE(c.showsLayers()) << "zoom " << zoom;
    }
    c.look(1.0);
    const QPointF from = QRectF(Stack::kLifted).center(), to = from + QPointF(48, 32);
    c.drag(from, to);
    std::vector<QImage> dragged{c.draggedFrame(to)};
    moveTo(second);
    dragged.push_back(c.draggedFrame(to));
    c.release(to);
    c.view->commitTransform();
    EXPECT_TRUE(c.showsLayers()) << "committed";
    for (const QImage& frame : dragged) {
        const Match m = test::compareUpright(*c.view, frame, test::layersOf(c.doc), 0, kRounding);
        EXPECT_EQ(m.off, 0) << (&frame == &dragged.front() ? "dragged: " : "dragged into another window: ") << m;
    }
}

// A canvas shows again after it was hidden, with what changed in it meanwhile.
TEST(CanvasPicture, ChangesWhileHiddenShowOnGl) {
    DOODLEBOLD_NEEDS_SHOWN_FRAMES();
    Canvas c;
    for (const double zoom : {1.0, 0.25}) {
        c.look(zoom);
        ASSERT_TRUE(c.showsLayers());
        c.view->hide();
        c.write(noise(kDoc, zoom < 1.0 ? 2 : 3));
        c.view->show();
        ASSERT_TRUE(c.frames->next());
        EXPECT_TRUE(c.showsLayers()) << "zoom " << zoom;
    }
}

// Each tab shows its own canvas, whichever was looked at before it, and what changed in it while it was behind.
TEST(CanvasPicture, EachTabShowsItsOwnOnGl) {
    DOODLEBOLD_NEEDS_SHOWN_FRAMES();
    TabletStats stats;
    DocumentTabs tabs(&stats);
    tabs.resize(900, 700);
    tabs.show();
    struct Tab {
        Document* doc;
        CanvasView* view;
        std::unique_ptr<test::ShownFrames> frames;
    };
    std::vector<Tab> all;
    for (const quint32 seed : {1u, 2u}) {
        auto* doc = new Document(kDoc, Qt::white);
        doc->paintTarget(doc->currentLayerId()).value()->writeImage(noise(kDoc, seed), {0, 0});
        doc->notifyPixelsChanged(doc->currentLayerId(), doc->rect());
        CanvasView* view = tabs.addDocument(doc);
        all.push_back({doc, view, std::make_unique<test::ShownFrames>(*view)});
    }
    const auto shows = [&](const Tab& tab) {
        Match m;
        const bool shown = test::waitUntil([&] {
            if (tab.frames->count() == 0)
                return false;
            const int edge = Theme::kRadiusLg;  // the card's round corners are painted over the picture
            m = test::compareUpright(*tab.view, tab.frames->last(), test::layersOf(*tab.doc), 0, kRounding, [&](const QPoint& p) {
                return (p.x() < edge || p.x() >= tab.view->width() - edge) && (p.y() < edge || p.y() >= tab.view->height() - edge);
            });
            return m.compared > 0 && m.off == 0;
        });
        return shown ? testing::AssertionSuccess() : testing::AssertionFailure() << m;
    };
    for (const int i : {1, 0, 1, 0}) {
        tabs.setCurrentIndex(i);
        const Tab& tab = all[std::size_t(i)];
        tab.view->resetView();
        tab.view->setZoom(1.0, tab.view->rect().center());
        tab.view->centreOn(QPointF(tab.view->width() % 2 / 2.0 + kDoc.width() / 2, tab.view->height() % 2 / 2.0 + kDoc.height() / 2));
        EXPECT_TRUE(shows(tab)) << "tab " << i;
        const Tab& behind = all[std::size_t(1 - i)];
        behind.doc->paintTarget(behind.doc->currentLayerId()).value()->fill(QRect(400, 300, 150, 90), QColor(20 * i, 200, 60));
        behind.doc->notifyPixelsChanged(behind.doc->currentLayerId(), QRect(400, 300, 150, 90));
    }
}

// With the Selection Pen the selection shows as a tint over the picture, on its own pixels and no others, and follows a change to it.
TEST(CanvasPicture, SelectionTintsItsPixelsOnGl) {
    DOODLEBOLD_NEEDS_SHOWN_FRAMES();
    QImage grey(kDoc, QImage::Format_ARGB32_Premultiplied);
    grey.fill(QColor(200, 200, 200));
    Canvas c(grey);
    ASSERT_TRUE(c.tools.selectToolOfType(ToolType::SelectionPen));
    const QColor tint = Theme::color(Theme::Token::SelectionTint);
    const auto over = [&](int under, int colour) { return int(std::lround(under + (colour - under) * double(tint.alphaF()))); };
    const QRgb tinted = qRgb(over(200, tint.red()), over(200, tint.green()), over(200, tint.blue()));
    c.look(1.0);
    for (const QRect& selected : {QRect(400, 300, 130, 70), QRect(450, 340, 200, 90)}) {
        ASSERT_TRUE(c.doc.setSelection(selection::marquee(kDoc, selected.topLeft(), selected.bottomRight())).ok());
        QImage wanted = grey;
        for (int y = selected.top(); y <= selected.bottom(); ++y)
            for (int x = selected.left(); x <= selected.right(); ++x)
                wanted.setPixel(x, y, tinted);
        Match m;
        EXPECT_TRUE(test::waitUntil([&] {
            m = test::compareUpright(*c.view, c.frames->last(), wanted, 0, kRounding);
            return m.compared > 0 && m.off == 0;
        })) << m;
    }
}
