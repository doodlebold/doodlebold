#include "core/document/FloatingPreview.h"
#include "core/view/MipmapChain.h"
#include "platform/Platform.h"
#include "ui/FloatingLayerRenderer.h"
#include "core/transform/Resample.h"
#include "core/transform/Warp.h"

#include <QImage>
#include <QMatrix4x4>
#include <QPainter>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QRandomGenerator>

#include <gtest/gtest.h>

#include <cstring>
#include <functional>
#include <memory>
#include <numbers>
#include <vector>

using namespace doodlebold;

namespace {

// A context of the canvas's kind on a surface of its own, current while it lives; `ok` is false where there is no OpenGL (the
// offscreen platform).
struct Gl {
    QOffscreenSurface surface;
    QOpenGLContext context;
    bool ok = false;

    Gl() {
        surface.setFormat(platform::defaultSurfaceFormat());
        surface.create();
        context.setFormat(platform::defaultSurfaceFormat());
        ok = context.create() && platform::canDrawTheCanvas(context.format()) && context.makeCurrent(&surface);
    }
    ~Gl() {
        if (ok)
            context.doneCurrent();
    }
    QOpenGLFunctions& f() { return *context.functions(); }
};

// Premultiplied noise, uneven in size so the smaller levels' odd rows and columns show.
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

// Every level of `tex`, read back through a framebuffer.
std::vector<QImage> levels(QOpenGLFunctions& gl, GLuint tex, const QSize& base) {
    std::vector<QImage> out;
    GLuint frame = 0;
    gl.glGenFramebuffers(1, &frame);
    gl.glBindFramebuffer(GL_FRAMEBUFFER, frame);
    gl.glPixelStorei(GL_PACK_ALIGNMENT, 4);
    for (int level = 0; level <= MipmapChain::levelsAfter(base); ++level) {
        const QSize size = MipmapChain::levelSize(base, level);
        gl.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, level);
        QImage img(size, QImage::Format_RGBA8888_Premultiplied);
        gl.glReadPixels(0, 0, size.width(), size.height(), GL_RGBA, GL_UNSIGNED_BYTE, img.bits());
        out.push_back(img);
    }
    gl.glBindFramebuffer(GL_FRAMEBUFFER, 0);
    gl.glDeleteFramebuffers(1, &frame);
    return out;
}

// `image` as the renderer uploaded it before it gave textures their levels' room up front: glTexImage2D, then glGenerateMipmap.
std::vector<QImage> levelsAsBefore(QOpenGLFunctions& gl, const QImage& image) {
    GLuint tex = 0;
    gl.glGenTextures(1, &tex);
    gl.glBindTexture(GL_TEXTURE_2D, tex);
    gl.glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    gl.glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, image.width(), image.height(), 0, GL_RGBA, GL_UNSIGNED_BYTE, image.constBits());
    gl.glGenerateMipmap(GL_TEXTURE_2D);
    std::vector<QImage> out = levels(gl, tex, image.size());
    gl.glDeleteTextures(1, &tex);
    return out;
}

void expectSameLevels(const std::vector<QImage>& got, const std::vector<QImage>& wanted, const char* what) {
    ASSERT_EQ(got.size(), wanted.size()) << what;
    for (std::size_t level = 0; level < got.size(); ++level)
        EXPECT_EQ(got[level], wanted[level]) << what << ", level " << level;
}

}

// The preview's three textures, with all their levels' room given up front where the context can, hold the same levels as the
// pictures uploaded the way they were before.
TEST(FloatingTextures, StorageKeepsTheLevels) {
    Gl gl;
    if (!gl.ok)
        GTEST_SKIP() << "no OpenGL on this platform";
    FloatingLayerRenderer renderer;
    ASSERT_TRUE(renderer.initialize()) << renderer.log().toStdString();
    if (!renderer.usesTexStorage())
        GTEST_SKIP() << "no glTexStorage2D here: the textures are made as before";
    const QSize canvas(301, 203);
    FloatingPreview preview;
    preview.below = noise(canvas, 1);
    preview.above = noise(canvas, 2);
    preview.source = noise(QSize(97, 61), 3);
    preview.box = preview.sourceRect = QRect(QPoint(40, 30), preview.source.size());
    renderer.load(&preview, preview);
    expectSameLevels(levels(gl.f(), renderer.belowTexture(), canvas), levelsAsBefore(gl.f(), preview.below), "below");
    expectSameLevels(levels(gl.f(), renderer.aboveTexture(), canvas), levelsAsBefore(gl.f(), preview.above), "above");
    expectSameLevels(levels(gl.f(), renderer.sourceTexture(), preview.source.size()), levelsAsBefore(gl.f(), preview.source), "source");
    renderer.release();
}

// The lifted pixels' texture is the box's size with only their own rectangle uploaded into it. Its levels are those of the whole
// box's picture uploaded as before, with or without glTexStorage2D; and the clear round the rectangle, made inside the canvas's
// painting, leaves the framebuffer, scissor test, colour mask and clear colour as it found them.
TEST(FloatingTextures, CutSourceKeepsTheLevels) {
    Gl gl;
    if (!gl.ok)
        GTEST_SKIP() << "no OpenGL on this platform";
    QOpenGLFunctions& f = gl.f();
    const QSize canvas(301, 203);
    FloatingPreview preview;
    preview.below = noise(canvas, 1);
    preview.box = QRect(40, 30, 197, 161);
    preview.sourceRect = QRect(100, 94, 64, 70);
    preview.source = noise(preview.sourceRect.size(), 3);
    QImage wholeBox(preview.box.size(), QImage::Format_RGBA8888_Premultiplied);
    wholeBox.fill(Qt::transparent);
    for (int y = 0; y < preview.source.height(); ++y)
        std::memcpy(wholeBox.scanLine(preview.sourceRect.top() - preview.box.top() + y) +
                        qsizetype(preview.sourceRect.left() - preview.box.left()) * 4,
                    preview.source.constScanLine(y), std::size_t(preview.source.width()) * 4);
    const std::vector<QImage> wanted = levelsAsBefore(f, wholeBox);
    for (const bool storage : {true, false}) {
        FloatingLayerRenderer::setTexStorageForTesting(storage);
        FloatingLayerRenderer renderer;
        ASSERT_TRUE(renderer.initialize()) << renderer.log().toStdString();
        FloatingLayerRenderer::setTexStorageForTesting(true);
        GLuint painting = 0;
        f.glGenFramebuffers(1, &painting);
        f.glBindFramebuffer(GL_FRAMEBUFFER, painting);
        f.glEnable(GL_SCISSOR_TEST);
        f.glScissor(0, 0, 1, 1);
        f.glColorMask(GL_FALSE, GL_TRUE, GL_FALSE, GL_TRUE);
        f.glClearColor(0.25f, 0.5f, 0.75f, 1.0f);
        renderer.load(&preview, preview);
        GLint bound = 0;
        f.glGetIntegerv(GL_FRAMEBUFFER_BINDING, &bound);
        EXPECT_EQ(GLuint(bound), painting);
        EXPECT_TRUE(f.glIsEnabled(GL_SCISSOR_TEST));
        GLboolean mask[4] = {};
        f.glGetBooleanv(GL_COLOR_WRITEMASK, mask);
        EXPECT_EQ(mask[0], GL_FALSE);
        EXPECT_EQ(mask[1], GL_TRUE);
        GLfloat colour[4] = {};
        f.glGetFloatv(GL_COLOR_CLEAR_VALUE, colour);
        EXPECT_EQ(colour[2], 0.75f);
        f.glDisable(GL_SCISSOR_TEST);
        f.glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        f.glBindFramebuffer(GL_FRAMEBUFFER, 0);
        f.glDeleteFramebuffers(1, &painting);
        if (!storage) {
            EXPECT_FALSE(renderer.usesTexStorage());
        }
        expectSameLevels(levels(f, renderer.sourceTexture(), preview.box.size()), wanted, storage ? "with storage" : "without");
        renderer.release();
    }
}

namespace {

// A picture with smooth shading and hard edges, partly see-through, premultiplied.
QImage shadedAndHard(const QSize& size) {
    QImage img(size, QImage::Format_RGBA8888_Premultiplied);
    img.fill(Qt::transparent);
    QPainter p(&img);
    QRadialGradient shade(QPointF(size.width() * 0.3, size.height() * 0.4), size.width() * 0.8);
    shade.setColorAt(0, QColor(250, 210, 120));
    shade.setColorAt(0.5, QColor(40, 120, 200, 200));
    shade.setColorAt(1, QColor(20, 30, 60));
    p.fillRect(img.rect(), shade);
    p.fillRect(QRect(size.width() / 2, size.height() / 4, size.width() / 5, size.height() / 2), Qt::black);
    p.fillRect(QRect(size.width() / 8, size.height() * 2 / 3, size.width() / 3, 3), Qt::white);
    return img;
}

// What `draw` draws over transparency, read back as a picture of the canvas shown `zoom` times its size.
QImage drawnBy(QOpenGLFunctions& f, const QSize& canvas, int zoom, const std::function<void(const QMatrix4x4&)>& draw) {
    const QSize screen = canvas * zoom;
    GLuint target = 0, frame = 0;
    f.glGenTextures(1, &target);
    f.glBindTexture(GL_TEXTURE_2D, target);
    f.glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, screen.width(), screen.height(), 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    f.glGenFramebuffers(1, &frame);
    f.glBindFramebuffer(GL_FRAMEBUFFER, frame);
    f.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target, 0);
    f.glViewport(0, 0, screen.width(), screen.height());
    f.glClearColor(0, 0, 0, 0);
    f.glClear(GL_COLOR_BUFFER_BIT);
    QMatrix4x4 docToClip;
    docToClip.ortho(0, float(canvas.width()), 0, float(canvas.height()), -1, 1);  // the canvas's row 0 first, as read back
    draw(docToClip);
    QImage out(screen, QImage::Format_RGBA8888_Premultiplied);
    f.glPixelStorei(GL_PACK_ALIGNMENT, 4);
    f.glReadPixels(0, 0, screen.width(), screen.height(), GL_RGBA, GL_UNSIGNED_BYTE, out.bits());
    f.glBindFramebuffer(GL_FRAMEBUFFER, 0);
    f.glDeleteFramebuffers(1, &frame);
    f.glDeleteTextures(1, &target);
    return out;
}

// What drawFloating draws over transparency for `quad`, read back as a picture of the canvas shown `zoom` times its size.
QImage drawn(QOpenGLFunctions& f, FloatingLayerRenderer& renderer, const QSize& canvas, const transform::Quad& quad,
             transform::Interpolation quality, int zoom = 1, double perspective = 0.0) {
    return drawnBy(f, canvas, zoom, [&](const QMatrix4x4& docToClip) { renderer.drawFloating(docToClip, quad, perspective, quality); });
}

// The most and the mean difference between the GPU's picture and the CPU's, in 8-bit levels of a channel, the CPU's pixels shown
// `zoom` times their size.
struct Difference {
    int most = 0;
    double mean = 0.0;
};
Difference difference(const QImage& gpu, const QImage& cpu, int zoom) {
    Difference d;
    double sum = 0;
    for (int y = 0; y < gpu.height(); ++y)
        for (int x = 0; x < gpu.width(); ++x)
            for (int c = 0; c < 4; ++c) {
                const int by = std::abs(int(gpu.constScanLine(y)[x * 4 + c]) - int(cpu.constScanLine(y / zoom)[x / zoom * 4 + c]));
                d.most = std::max(d.most, by);
                sum += by;
            }
    d.mean = sum / (gpu.width() * gpu.height() * 4);
    return d;
}
}

// The GPU preview while dragging draws close to what resample gives in the same quality, as the canvas shows it (magnified, each
// pixel a block): on a picture with smooth shading and hard edges, enlarged, shrunk, squashed along one axis, turned, and turned
// at 300 %. Measured on Mesa's software renderer, in 8-bit levels of a channel:
// - the kernel qualities within 1 enlarged or turned, Bilinear within 4 (GL's filtering places a sample to a 256th of a texel);
// - shrunk, within 32 at hard edges, 0.06 on average: a mipmap level stands in for part of the kernel's widening;
// - squashed to a quarter one way, within 94 with a kernel and 108 with Bilinear, 0.21 on average, at hard edges: the level is
//   chosen by the larger shrink, so the other axis is read from a level blurred along it too;
// - Nearest's edge is all or nothing in the result but anti-aliased over a screen pixel in the preview (up to 160, 0.4 on
//   average), as before the qualities were made real.
TEST(FloatingTextures, PreviewIsCloseToTheResult) {
    // The most a channel may differ, enlarged or turned: with a kernel, and with GL's bilinear filtering, each with room over what
    // Mesa gave for another renderer's rounding.
    constexpr int kKernelLevels = 3;
    constexpr int kLinearLevels = 8;
    constexpr int kShrunkLevels = 40;          // shrunk evenly
    constexpr int kSquashedLevels = 128;       // shrunk along one axis
    constexpr double kMeanLevels = 0.1;        // on average, every channel of the canvas
    constexpr double kSquashedMeanLevels = 0.4;
    constexpr double kNearestMeanLevels = 0.5;  // Nearest, on average
    Gl gl;
    if (!gl.ok)
        GTEST_SKIP() << "no OpenGL on this platform";
    const QSize canvas(320, 260);
    FloatingPreview preview;
    preview.below = QImage(canvas, QImage::Format_RGBA8888_Premultiplied);
    preview.below.fill(Qt::transparent);
    preview.box = preview.sourceRect = QRect(60, 50, 120, 90);
    preview.source = shadedAndHard(preview.box.size());
    TiledImage layer(canvas);
    layer.writeImage(preview.source, preview.box.topLeft());
    FloatingLayerRenderer renderer;
    ASSERT_TRUE(renderer.initialize()) << renderer.log().toStdString();
    renderer.load(&preview, preview);
    const QPointF centre = QRectF(preview.box).center();
    const auto about = [&](const QTransform& t) {  // t about the box's centre: Qt's products apply their left side first
        return QTransform::fromTranslate(-centre.x(), -centre.y()) * t * QTransform::fromTranslate(centre.x(), centre.y());
    };
    struct Case {
        const char* name;
        QTransform move;
        int zoom;
        int most;  // for the smooth qualities, with the kernel; Bilinear's is at least kLinearLevels
        double mean;
    };
    const Case cases[] = {{"enlarged", about(QTransform::fromScale(1.7, 1.7)), 1, kKernelLevels, kMeanLevels},
                          {"shrunk", about(QTransform::fromScale(0.5, 0.5)), 1, kShrunkLevels, kMeanLevels},
                          {"squashed", about(QTransform::fromScale(1.0, 0.25)), 1, kSquashedLevels, kSquashedMeanLevels},
                          {"turned", about(QTransform().rotate(30)), 1, kKernelLevels, kMeanLevels},
                          {"turned at 300 %", about(QTransform().rotate(30)), 3, kKernelLevels, kMeanLevels}};
    for (const transform::Interpolation q :
         {transform::Interpolation::Nearest, transform::Interpolation::Bilinear, transform::Interpolation::Bicubic,
          transform::Interpolation::Lanczos2, transform::Interpolation::Lanczos3})
        for (const Case& k : cases) {
            const transform::Quad quad = transform::Quad::of(QRectF(preview.box)).transformed(k.move);
            const QImage gpu = drawn(gl.f(), renderer, canvas, quad, q, k.zoom);
            const QImage cpu = transform::resample(layer, preview.box, quad, q)
                                   .toImage(QRect(QPoint(0, 0), canvas))
                                   .convertToFormat(QImage::Format_RGBA8888_Premultiplied);
            int most = 0;
            double sum = 0;
            for (int y = 0; y < gpu.height(); ++y)
                for (int x = 0; x < gpu.width(); ++x)
                    for (int c = 0; c < 4; ++c) {
                        const int d =
                            std::abs(int(gpu.constScanLine(y)[x * 4 + c]) - int(cpu.constScanLine(y / k.zoom)[x / k.zoom * 4 + c]));
                        most = std::max(most, d);
                        sum += d;
                    }
            const double mean = sum / (gpu.width() * gpu.height() * 4);
            if (q == transform::Interpolation::Nearest) {
                EXPECT_LE(mean, kNearestMeanLevels) << k.name;
                continue;
            }
            EXPECT_LE(most, q == transform::Interpolation::Bilinear ? std::max(k.most, kLinearLevels) : k.most) << int(q) << " " << k.name;
            EXPECT_LE(mean, k.mean) << int(q) << " " << k.name;
        }
    renderer.release();
}

// A dart (a corner pulled in past the diagonal) is drawn without Perspective, as resample carries it: the same at 100 as at 0.
TEST(FloatingTextures, DartPreviewTakesNoPerspective) {
    Gl gl;
    if (!gl.ok)
        GTEST_SKIP() << "no OpenGL on this platform";
    const QSize canvas(320, 260);
    FloatingPreview preview;
    preview.below = QImage(canvas, QImage::Format_RGBA8888_Premultiplied);
    preview.below.fill(Qt::transparent);
    preview.box = preview.sourceRect = QRect(60, 50, 120, 90);
    preview.source = shadedAndHard(preview.box.size());
    FloatingLayerRenderer renderer;
    ASSERT_TRUE(renderer.initialize()) << renderer.log().toStdString();
    renderer.load(&preview, preview);
    const QRectF box(preview.box);
    const transform::Quad dart{{box.topLeft(), box.topRight(), box.bottomRight(), box.topLeft() + QPointF(80, 30)}};
    for (const transform::Interpolation q :
         {transform::Interpolation::Nearest, transform::Interpolation::Bilinear, transform::Interpolation::Lanczos3})
        EXPECT_EQ(drawn(gl.f(), renderer, canvas, dart, q, 1, 1.0), drawn(gl.f(), renderer, canvas, dart, q, 1, 0.0)) << int(q);
    renderer.release();
}

// The GPU preview keeps within the box's outline, beyond the soft edge the quality allows (transform::outlineBand) and a screen
// pixel over which the clip is anti-aliased: at Perspective 0 to 100, for a convex box, one with a corner a pixel from the diagonal,
// a dart, and one pulled well in, as in a recording where the picture had spilled past the outline.
TEST(FloatingTextures, PreviewStaysInTheOutline) {
    Gl gl;
    if (!gl.ok)
        GTEST_SKIP() << "no OpenGL on this platform";
    const QSize canvas(240, 240);
    FloatingPreview preview;
    preview.below = QImage(canvas, QImage::Format_RGBA8888_Premultiplied);
    preview.below.fill(Qt::transparent);
    preview.box = preview.sourceRect = QRect(40, 40, 160, 160);
    preview.source = shadedAndHard(preview.box.size());
    FloatingLayerRenderer renderer;
    ASSERT_TRUE(renderer.initialize()) << renderer.log().toStdString();
    renderer.load(&preview, preview);
    const auto pulled = [&](QPointF to) {
        transform::Quad q = transform::Quad::of(QRectF(preview.box));
        q.corner[0] = to;
        return q;
    };
    const double offDiagonal = 240.0 - std::numbers::sqrt2;  // x + y on the diagonal is 240; this lies a pixel from it
    const transform::Quad boxes[] = {pulled({80, 70}), pulled({offDiagonal / 2 - 0.5, offDiagonal / 2 + 0.5}), pulled({150, 140}),
                                     pulled({136, 181})};
    constexpr double kScreenPixel = 1.0;  // the clip's own anti-aliasing, at 100 %
    for (const transform::Quad& q : boxes)
        for (const int perspective : {0, 25, 37, 50, 75, 100})
            for (const transform::Interpolation i : {transform::Interpolation::Nearest, transform::Interpolation::Bilinear,
                                                     transform::Interpolation::Bicubic, transform::Interpolation::Lanczos3}) {
                const QImage gpu = drawn(gl.f(), renderer, canvas, q, i, 1, perspective / 100.0);
                const QPolygonF outline({q.corner[0], q.corner[1], q.corner[2], q.corner[3]});
                const double band = transform::outlineBand(preview.box, q, i) + kScreenPixel;
                for (int y = 0; y < canvas.height(); ++y)
                    for (int x = 0; x < canvas.width(); ++x) {
                        const QPointF c(x + 0.5, y + 0.5);
                        if (gpu.constScanLine(y)[x * 4 + 3] == 0 || outline.containsPoint(c, Qt::OddEvenFill))
                            continue;
                        double least = 1e30;
                        for (int k = 0; k < 4; ++k) {
                            const QPointF a = outline[k], ab = outline[(k + 1) % 4] - a;
                            const double t = std::clamp(QPointF::dotProduct(c - a, ab) / QPointF::dotProduct(ab, ab), 0.0, 1.0);
                            least = std::min(least, QLineF(c, a + ab * t).length());
                        }
                        ASSERT_LE(least, band) << "Perspective " << perspective << ", quality " << int(i) << ", corner " << q.corner[0].x()
                                               << "," << q.corner[0].y() << " at " << x << "," << y;
                    }
            }
    renderer.release();
}

// A warp's GPU preview draws close to what resample gives in the same quality: a label wrapped round a cylinder and an S-curve
// (whose edge bends with a radius of about 9 px at its peaks), as the canvas shows them at 100 % and at 300 % (each document pixel
// a block), and the S-curve enlarged everywhere. Both follow the surface's own curved outline. Measured on Mesa's software
// renderer, in 8-bit levels of a channel:
// - the kernel qualities within 5, 0.014 on average;
// - Bilinear within 55, 0.14 on average, at hard edges where the warp shrinks the picture a little: GL's filtering blends in the
//   next mipmap level at any shrink, the CPU's kernel only widens, as for a shrunk quad. Enlarged everywhere, within 1;
// - Nearest's edge is anti-aliased over a screen pixel in the preview and all or nothing in the result (0.18 on average), as for
//   a quad.
TEST(FloatingTextures, WarpPreviewIsCloseToTheResult) {
    // The most a channel may differ, and on average, each with room over what Mesa gave for another renderer's rounding.
    constexpr int kWarpKernelLevels = 8;
    constexpr int kWarpLinearLevels = 64;
    constexpr double kWarpKernelMeanLevels = 0.05;
    constexpr double kWarpLinearMeanLevels = 0.2;
    constexpr double kWarpNearestMeanLevels = 0.25;
    Gl gl;
    if (!gl.ok)
        GTEST_SKIP() << "no OpenGL on this platform";
    const QSize canvas(320, 260);
    FloatingPreview preview;
    preview.below = QImage(canvas, QImage::Format_RGBA8888_Premultiplied);
    preview.below.fill(Qt::transparent);
    preview.box = preview.sourceRect = QRect(60, 50, 120, 90);
    preview.source = shadedAndHard(preview.box.size());
    TiledImage layer(canvas);
    layer.writeImage(preview.source, preview.box.topLeft());
    FloatingLayerRenderer renderer;
    ASSERT_TRUE(renderer.initialize()) << renderer.log().toStdString();
    renderer.load(&preview, preview);
    const QRectF box(preview.box);
    transform::Warp cylinder = transform::Warp::over(preview.box, transform::Quad::of(box), 0.0, 3);
    for (int j = 0; j <= 3; ++j) {
        cylinder.at(1, j) += QPointF(-12, -10 + 4.0 * j);
        cylinder.at(2, j) += QPointF(12, -10 + 4.0 * j);
    }
    transform::Warp curve = transform::Warp::over(preview.box, transform::Quad::of(box), 0.0, 4);
    for (int j = 0; j <= 4; ++j)
        for (int i = 0; i <= 4; ++i)
            curve.at(i, j) += QPointF(0, (i == 1 ? -25 : i == 3 ? 25 : 0));
    // The S-curve laid over a box twice as large: enlarged everywhere, so no mipmap level is read.
    transform::Warp enlarged = transform::Warp::over(preview.box, transform::Quad::of(QRectF(20, 20, 240, 180)), 0.0, 4);
    for (int j = 0; j <= 4; ++j)
        for (int i = 0; i <= 4; ++i)
            enlarged.at(i, j) += QPointF(0, (i == 1 ? -15 : i == 3 ? 15 : 0));
    const struct {
        const char* name;
        const transform::Warp& warp;
        int zoom;
        bool shrinks;  // somewhere, so GL's filtering blends in a mipmap level for Bilinear
    } cases[] = {{"cylinder", cylinder, 1, true},
                 {"S-curve", curve, 1, true},
                 {"S-curve at 300 %", curve, 3, true},
                 {"enlarged S-curve", enlarged, 1, false}};
    for (const transform::Interpolation q :
         {transform::Interpolation::Nearest, transform::Interpolation::Bilinear, transform::Interpolation::Bicubic,
          transform::Interpolation::Lanczos2, transform::Interpolation::Lanczos3})
        for (const auto& k : cases) {
            const QImage gpu =
                drawnBy(gl.f(), canvas, k.zoom, [&](const QMatrix4x4& docToClip) { renderer.drawFloating(docToClip, k.warp, q); });
            const QImage cpu = transform::resample(layer, preview.box, k.warp, q)
                                   .toImage(QRect(QPoint(0, 0), canvas))
                                   .convertToFormat(QImage::Format_RGBA8888_Premultiplied);
            const Difference d = difference(gpu, cpu, k.zoom);
            if (q == transform::Interpolation::Nearest) {
                EXPECT_LE(d.mean, kWarpNearestMeanLevels) << k.name;
                continue;
            }
            const bool linear = q == transform::Interpolation::Bilinear;
            EXPECT_LE(d.most, linear && k.shrinks ? kWarpLinearLevels : kWarpKernelLevels) << int(q) << " " << k.name;
            EXPECT_LE(d.mean, linear ? kWarpLinearMeanLevels : kWarpKernelMeanLevels) << int(q) << " " << k.name;
        }
    renderer.release();
}

// A warp folded over draws without trouble on the GPU.
TEST(FloatingTextures, FoldedWarpDraws) {
    Gl gl;
    if (!gl.ok)
        GTEST_SKIP() << "no OpenGL on this platform";
    const QSize canvas(320, 260);
    FloatingPreview preview;
    preview.below = QImage(canvas, QImage::Format_RGBA8888_Premultiplied);
    preview.below.fill(Qt::transparent);
    preview.box = preview.sourceRect = QRect(60, 50, 120, 90);
    preview.source = shadedAndHard(preview.box.size());
    FloatingLayerRenderer renderer;
    ASSERT_TRUE(renderer.initialize()) << renderer.log().toStdString();
    renderer.load(&preview, preview);
    transform::Warp folded = transform::Warp::over(preview.box, transform::Quad::of(QRectF(preview.box)), 0.0, 3);
    folded.at(1, 1) += QPointF(120, 50);
    const QImage img =
        drawnBy(gl.f(), canvas, 1, [&](const QMatrix4x4& m) { renderer.drawFloating(m, folded, transform::Interpolation::Bicubic); });
    EXPECT_NE(img.pixel(100, 80), 0u);
    renderer.release();
}
