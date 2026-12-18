#include "core/document/FloatingPreview.h"
#include "core/view/MipmapChain.h"
#include "platform/Platform.h"
#include "ui/FloatingLayerRenderer.h"

#include <QImage>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QRandomGenerator>

#include <gtest/gtest.h>

#include <cstring>
#include <memory>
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
