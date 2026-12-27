#pragma once

#include "core/document/FloatingPreview.h"
#include "core/transform/Resample.h"
#include "core/transform/Warp.h"

#include <QMatrix4x4>
#include <QOpenGLBuffer>
#include <QOpenGLFunctions>
#include <QOpenGLShaderProgram>

#include <memory>
#include <QOpenGLVertexArrayObject>
#include <QSize>

namespace doodlebold {

// The fragment shader inverts the same bilinear map as the CPU resampler (core/transform/Resample.cpp,
// QuadMap::inverse), or for a warp takes the place from the warp's mesh and refines it on the surface as the CPU does. It reads
// the source in the Dragging quality: Nearest as the texel under each place, the quad's edge anti-aliased over one screen pixel; Bilinear through GL's own filtering; Bicubic and Lanczos weighed with the CPU's own kernel
// tables, the shrink taken partly by the mipmap levels. The layer's blend mode is approximated as Normal. All functions need the
// canvas' GL context to be current.
class FloatingLayerRenderer : protected QOpenGLFunctions {
public:
    FloatingLayerRenderer() = default;
    ~FloatingLayerRenderer();

    bool initialize();
    bool isReady() const { return m_ready; }
    const QString& log() const { return m_log; }
    // Frees all GL objects (the context may be gone: pass false to only forget them).
    void release(bool glAlive = true);

    void load(const void* owner, const FloatingPreview& preview);
    void unload();
    bool isLoadedFor(const void* owner) const { return m_owner == owner && m_owner != nullptr; }

    GLuint belowTexture() const { return m_below; }
    GLuint aboveTexture() const { return m_above; }
    GLuint sourceTexture() const { return m_source; }
    // Whether textures get all their levels' room up front (glTexStorage2D), which this context has.
    bool usesTexStorage() const { return m_texStorage; }
    // Renderers initialized after this make their textures without glTexStorage2D unless `allowed`, as a context without it does.
    static void setTexStorageForTesting(bool allowed);

    void drawFloating(const QMatrix4x4& docToClip, const transform::Quad& quad, double perspective, transform::Interpolation quality);
    // A warp: its mesh drawn piece by piece, a later piece over an earlier one where they overlap.
    void drawFloating(const QMatrix4x4& docToClip, const transform::Warp& warp, transform::Interpolation quality);

private:
    // Where the shader finds a quality's kernel: its row in m_kernels, its radius and samples per source pixel.
    struct KernelRow {
        int row = 0;
        double radius = 0.0;
        int perSourcePixel = 0;
    };
    static KernelRow kernelRow(transform::Interpolation quality);
    // Binds the program, the source and the kernels, and sets what every draw shares; endDraw puts the second unit back.
    // `square` is the rectangle of the document whose unit square the draw maps places to.
    void beginDraw(const QMatrix4x4& docToClip, transform::Interpolation quality, const QRectF& square);
    void endDraw();
    void uploadKernels();
    // A texture `size` in size with all its levels, holding `image` at `at` and nothing (transparent) round it.
    static GLuint upload(QOpenGLFunctions& gl, const QImage& image, bool storage, const QSize& size, const QPoint& at);

    bool m_ready = false;
    bool m_texStorage = false;
    QString m_log;
    std::unique_ptr<QOpenGLShaderProgram> m_program;
    QOpenGLVertexArrayObject m_vao;
    QOpenGLVertexArrayObject m_meshVao;  // a warp's mesh: its triangles' corners in m_mesh
    QOpenGLBuffer m_mesh{QOpenGLBuffer::VertexBuffer};
    const void* m_owner = nullptr;
    GLuint m_below = 0;
    GLuint m_above = 0;
    GLuint m_source = 0;
    GLuint m_kernels = 0;  // the smooth qualities' kernels, one row each (R32F)
    QSize m_docSize;
    QRect m_box;
    QRect m_shown;  // what the source covers: the box and what the styles draw round it
    double m_opacity = 1.0;
};

}
