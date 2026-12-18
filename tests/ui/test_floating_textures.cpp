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
    preview.box = QRect(QPoint(40, 30), preview.source.size());
    renderer.load(&preview, preview);
    expectSameLevels(levels(gl.f(), renderer.belowTexture(), canvas), levelsAsBefore(gl.f(), preview.below), "below");
    expectSameLevels(levels(gl.f(), renderer.aboveTexture(), canvas), levelsAsBefore(gl.f(), preview.above), "above");
    expectSameLevels(levels(gl.f(), renderer.sourceTexture(), preview.source.size()), levelsAsBefore(gl.f(), preview.source), "source");
    renderer.release();
}
