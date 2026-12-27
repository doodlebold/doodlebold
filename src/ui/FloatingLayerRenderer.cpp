#include "ui/FloatingLayerRenderer.h"

#include "core/view/MipmapChain.h"

#include <QLineF>
#include <QMargins>
#include <QMatrix3x3>
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QPolygonF>
#include <QTransform>
#include <QVector2D>
#include <QVector4D>

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>
#include <vector>

namespace doodlebold {

namespace {

// The OpenGL version glTexStorage2D is core from; older contexts may have it as GL_ARB_texture_storage.
constexpr std::pair<int, int> kTexStorageVersion{4, 2};

bool s_noTexStorageForTesting = false;

// Level 0 of texture `tex` made transparent, through a framebuffer of its own. This runs inside the canvas's painting, where glClear
// would obey whatever scissor test and colour mask the painting left on, so those are set for the clear and put back after, with
// the clear colour and the framebuffers that were bound.
void clearToTransparent(QOpenGLFunctions& gl, GLuint tex) {
    GLint draw = 0, read = 0;
    gl.glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
    gl.glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
    GLfloat colour[4] = {};
    gl.glGetFloatv(GL_COLOR_CLEAR_VALUE, colour);
    GLboolean mask[4] = {};
    gl.glGetBooleanv(GL_COLOR_WRITEMASK, mask);
    const bool scissor = gl.glIsEnabled(GL_SCISSOR_TEST);
    GLuint frame = 0;
    gl.glGenFramebuffers(1, &frame);
    gl.glBindFramebuffer(GL_FRAMEBUFFER, frame);
    gl.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    gl.glDisable(GL_SCISSOR_TEST);
    gl.glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl.glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    gl.glClear(GL_COLOR_BUFFER_BIT);
    gl.glClearColor(colour[0], colour[1], colour[2], colour[3]);
    gl.glColorMask(mask[0], mask[1], mask[2], mask[3]);
    if (scissor)
        gl.glEnable(GL_SCISSOR_TEST);
    gl.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(draw));
    gl.glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(read));
    gl.glDeleteFramebuffers(1, &frame);
}

// A quad covers the rectangle `bounds` with a strip of four corners made from their numbers; a warp's mesh brings its triangles'
// corners, each with the place in the unit square it reads.
const char* kVertexShader = R"(#version 330 core
uniform mat4 docToClip;
uniform vec4 bounds;  // x0, y0, x1, y1 of the rectangle to cover, in document space
uniform bool meshed;
layout(location = 0) in vec2 meshPlace;
layout(location = 1) in vec2 meshAt;
out vec2 docPos;
out vec2 meshUv;
void main() {
    if (meshed) {
        docPos = meshPlace;
        meshUv = meshAt;
    } else {
        vec2 t = vec2(gl_VertexID & 1, gl_VertexID >> 1);
        docPos = mix(bounds.xy, bounds.zw, t);
        meshUv = vec2(0.0);
    }
    gl_Position = docToClip * vec4(docPos, 0.0, 1.0);
})";

// How many destination pixels across a warp's mesh pieces are, at most, in the preview. Each fragment's place is refined on the
// surface, and one whose place falls past the box's edge is drawn as the edge there, so the pieces only need to start it near and
// reach past the curved outline, which a piece's straight side strays from by L² / 8R: half a pixel where the outline turns
// through a right angle over 100 pixels. With 32, Nearest's and Bilinear's edges came out up to 241 and 114 levels off at an
// S-curve's tight bends, where the ring didn't reach the curve (16: 123 and 55, as at any edge); the kernel qualities were the same
// either way. 16 keeps a 3000 px warp's mesh to about 35 000 pieces, 3.4 MB a drag step.
constexpr double kPreviewPieceSpan = 16.0;
// Cells a warp's grid gets past each side of the box, for what the styles draw there (carriedPast). One: the default grid's cell is a
// third of the box, more than styles reach at ordinary sizes, and every one more makes the shader's array of points longer. What
// reaches farther is cut off there until the drag pauses.
constexpr int kStyledCells = 1;
// The most points a warp's grid has with those cells, the length of the shader's array of them.
constexpr int kMostWarpSide = transform::Warp::kMostCells + 2 * kStyledCells + 1;
constexpr int kMostWarpPoints = kMostWarpSide * kMostWarpSide;

// The kernels the shader weighs with, one row each in the kernel texture, as Resample.cpp's tables. Bilinear has none: the texture
// unit's own filtering is bilinear.
constexpr std::array<transform::Interpolation, 3> kKernelRows{transform::Interpolation::Bicubic, transform::Interpolation::Lanczos2,
                                                              transform::Interpolation::Lanczos3};

// How the fragment shader reads the source for each quality: its `quality` uniform.
enum class ShaderReads {
    Nearest = 0,  // the texel under the place, the quad's edge anti-aliased over a screen pixel
    Linear = 1,   // the texture unit's bilinear filtering, and its mipmaps when shrinking
    Kernel = 2    // a kernel from the kernel texture, on the mipmap level the shrink calls for
};

// X(u, v) = a + u e + v f + u v g maps the unit square onto the quad. Inverted per fragment like QuadMap::inverse.
// The smooth qualities read nothing past the source box (the border is transparent), so the edge fades over the kernel's reach as
// the CPU result's does. A kernel is widened by the shrink as on the CPU, but in two parts: the mipmap level, each a half the size
// of the one before, takes the powers of two, and the kernel is widened by what is left over (1 to 2 times), so that a fragment
// reads at most (2 × 3 × 2)² texels in Lanczos 3.
const char* kFragmentShader = R"(#version 330 core
in vec2 docPos;
in vec2 meshUv;
uniform bool meshed;
uniform vec2 warpPoints[kMostWarpPoints];  // the warp's grid, row by row
uniform int warpCells;
uniform vec2 warpPiece;  // a mesh piece's side in the unit square
uniform float warpTension;  // transform::kWarpTension
uniform int newtonSteps;    // transform::kWarpNewtonSteps
uniform sampler2D source;
uniform vec2 shownFrom;  // where the source starts in the unit square, and its size there: past the square with styles round the box
uniform vec2 shownSize;
uniform int quality;  // ShaderReads
const int kReadsNearest = 0, kReadsLinear = 1;
uniform sampler2D kernels;
uniform int kernelRow;
uniform float kernelRadius;
uniform float kernelSamples;
uniform int topLevel;
uniform float outlineBand;  // transform::outlineBand: how far past the box's outline the picture may reach
uniform vec2 a;
uniform vec2 e;
uniform vec2 f;
uniform vec2 g;
uniform mat3 projective;
uniform float perspective;
uniform vec2 docSize;
uniform float opacity;
out vec4 color;

float cross2(vec2 p, vec2 q) { return p.x * q.y - p.y * q.x; }

bool inverseMap(vec2 p, out vec2 uv) {
    vec2 h = p - a;
    float k2 = cross2(g, f);
    float k1 = cross2(e, f) + cross2(h, g);
    float k0 = cross2(h, e);
    float scale = max(1e-6, length(e) * length(f));
    float roots[2];
    int n = 0;
    if (abs(k2) < 1e-5 * scale) {  // a parallelogram: linear
        if (abs(k1) < 1e-8 * scale)
            return false;
        roots[0] = -k0 / k1;
        n = 1;
    } else {
        float disc = k1 * k1 - 4.0 * k0 * k2;
        if (disc < 0.0)
            return false;
        float q = -0.5 * (k1 + (k1 >= 0.0 ? 1.0 : -1.0) * sqrt(disc));  // no cancellation
        roots[0] = q / k2;
        roots[1] = abs(q) > 1e-20 ? k0 / q : roots[0];
        n = 2;
    }
    float best = 1e30;
    bool found = false;
    uv = vec2(0.5);
    for (int i = 0; i < n; ++i) {
        float v = roots[i];
        vec2 d = e + g * v;
        if (max(abs(d.x), abs(d.y)) < 1e-6)
            continue;
        float u = abs(d.x) >= abs(d.y) ? (h.x - f.x * v) / d.x : (h.y - f.y * v) / d.y;
        float outside = max(0.0, max(-u, u - 1.0)) + max(0.0, max(-v, v - 1.0));
        if (outside < best) {
            best = outside;
            uv = vec2(u, v);
            found = true;
        }
    }
    if (!found)
        return false;
    if (perspective > 0.0) {
        vec3 t = projective * vec3(p, 1.0);
        uv += (t.xy / t.z - uv) * perspective;
    }
    return true;
}

// The kernel at distance t, read as Resample.cpp reads its table.
float weight(float t) {
    t = abs(t);
    if (t >= kernelRadius)
        return 0.0;
    float place = t * kernelSamples;
    int i = int(place);
    float from = texelFetch(kernels, ivec2(i, kernelRow), 0).r, to = texelFetch(kernels, ivec2(i + 1, kernelRow), 0).r;
    return mix(from, to, place - float(i));
}

// The most taps one axis reads: the widest kernel's reach both ways at the most left over after the level, and its two ends.
const int kMostTaps = 14;

// The source weighed round `uv` by the kernel, `step` texels of level 0 apart per screen pixel along each axis.
vec4 weighed(vec2 uv, vec2 step) {
    int level = int(min(floor(log2(max(max(step.x, step.y), 1.0))), float(topLevel)));
    ivec2 size = textureSize(source, level);
    vec2 widen = max(step * vec2(size) / vec2(textureSize(source, 0)), vec2(1.0));
    vec2 centre = uv * vec2(size) - 0.5;  // in texel numbers: texel i's centre is at i
    ivec2 lo = ivec2(ceil(centre - kernelRadius * widen)), hi = ivec2(floor(centre + kernelRadius * widen));
    hi = min(hi, lo + kMostTaps - 1);
    float across[kMostTaps];
    float allAcross = 0.0;
    for (int x = lo.x; x <= hi.x; ++x) {
        across[x - lo.x] = weight((float(x) - centre.x) / widen.x);
        allAcross += across[x - lo.x];
    }
    vec4 sum = vec4(0.0);
    float allDown = 0.0;
    for (int y = lo.y; y <= hi.y; ++y) {
        float down = weight((float(y) - centre.y) / widen.y);
        allDown += down;
        if (y < 0 || y >= size.y)
            continue;  // past the box: transparent
        vec4 row = vec4(0.0);
        for (int x = max(lo.x, 0); x <= min(hi.x, size.x - 1); ++x)
            row += across[x - lo.x] * texelFetch(source, ivec2(x, y), level);
        sum += down * row;
    }
    float total = allAcross * allDown;
    vec4 c = total > 0.0 ? sum / total : vec4(0.0);
    c.a = clamp(c.a, 0.0, 1.0);
    c.rgb = clamp(c.rgb, vec3(0.0), vec3(c.a));  // premultiplied: the negative lobes mustn't lift a colour past its alpha
    return c;
}

// How far p lies outside the box's outline, its corners a, a + e, a + e + f + g, a + f; less than 0 inside. Inside by the
// crossing number, so a box that isn't convex is followed too.
float outsideOutline(vec2 p) {
    vec2 corner[4] = vec2[4](a, a + e, a + e + f + g, a + f);
    bool inside = false;
    float least = 1e30;
    for (int i = 0; i < 4; ++i) {
        vec2 from = corner[i], to = corner[(i + 1) % 4], side = to - from;
        if ((from.y > p.y) != (to.y > p.y) && p.x < from.x + (p.y - from.y) * side.x / side.y)
            inside = !inside;
        float t = clamp(dot(p - from, side) / max(dot(side, side), 1e-12), 0.0, 1.0);
        least = min(least, length(p - from - side * t));
    }
    return inside ? -least : least;
}

// A warp's grid point, the grid widened by one point each way, the missing one its neighbour reflected through the end, first
// along the row and then down, as transform::WarpSurface does.
vec2 rowPoint(int i, int j) {
    int n = warpCells, side = warpCells + 1;
    if (i < 0)
        return 2.0 * warpPoints[j * side] - warpPoints[j * side + 1];
    if (i > n)
        return 2.0 * warpPoints[j * side + n] - warpPoints[j * side + n - 1];
    return warpPoints[j * side + i];
}
vec2 gridPoint(int i, int j) {
    if (j < 0)
        return 2.0 * rowPoint(i, 0) - rowPoint(i, 1);
    if (j > warpCells)
        return 2.0 * rowPoint(i, warpCells) - rowPoint(i, warpCells - 1);
    return rowPoint(i, j);
}
// The cardinal spline's weights at t, for the points before, at the start of, at the end of and after a cell, and their slopes,
// as transform::WarpSurface weighs them.
vec4 crWeights(float t) {
    float k = warpTension, t2 = t * t, t3 = t2 * t;
    return vec4(-k * t + 2.0 * k * t2 - k * t3, 1.0 + (k - 3.0) * t2 + (2.0 - k) * t3, k * t + (3.0 - 2.0 * k) * t2 + (k - 2.0) * t3,
                -k * t2 + k * t3);
}
vec4 crSlopes(float t) {
    float k = warpTension, t2 = t * t;
    return vec4(-k + 4.0 * k * t - 3.0 * k * t2, 2.0 * (k - 3.0) * t + 3.0 * (2.0 - k) * t2,
                k + 2.0 * (3.0 - 2.0 * k) * t + 3.0 * (k - 2.0) * t2, -2.0 * k * t + 3.0 * k * t2);
}
// The warp's surface at uv, and its slopes along u and v.
void surfaceAt(vec2 uv, out vec2 place, out vec2 alongU, out vec2 alongV) {
    vec2 x = uv * float(warpCells);
    ivec2 c = clamp(ivec2(floor(x)), ivec2(0), ivec2(warpCells - 1));
    vec2 t = x - vec2(c);
    vec4 wu = crWeights(t.x), wv = crWeights(t.y), du = crSlopes(t.x), dv = crSlopes(t.y);
    place = alongU = alongV = vec2(0.0);
    for (int b = 0; b < 4; ++b) {
        vec2 row = vec2(0.0), rowU = vec2(0.0);
        for (int a = 0; a < 4; ++a) {
            vec2 p = gridPoint(c.x - 1 + a, c.y - 1 + b);
            row += wu[a] * p;
            rowU += du[a] * p;
        }
        place += wv[b] * row;
        alongU += wv[b] * rowU;
        alongV += dv[b] * row;
    }
    alongU *= float(warpCells);
    alongV *= float(warpCells);
}
// The mesh's place for p refined on the surface by Newton's method, as the CPU does (kept only when it stays within a piece). Also
// in the ring past the box's edge, where the surface carries on as its edge cells' curves do: a piece's straight side misses the
// curved outline, and the refined place says whether p lies inside it.
vec2 onSurface(vec2 start, vec2 p) {
    vec2 uv = start;
    for (int k = 0; k < newtonSteps; ++k) {
        vec2 at, su, sv;
        surfaceAt(uv, at, su, sv);
        float det = cross2(su, sv);
        if (det == 0.0)
            return start;
        vec2 miss = at - p;
        uv -= vec2(cross2(miss, sv), cross2(su, miss)) / det;
    }
    return all(lessThanEqual(abs(uv - start), warpPiece)) ? uv : start;
}

// Document pixels per screen pixel at or below which the view shows the canvas magnified, each document pixel a block: 1, and a
// thousandth over for the rounding of the derivatives at 100 %.
const float kMagnified = 1.001;

void main() {
    vec2 place;  // in the unit square
    float cov = 1.0;
    if (meshed) {
        place = onSurface(meshUv, docPos);
    } else if (!inverseMap(docPos, place)) {
        place = vec2(0.5);
        cov = 0.0;
    }
    vec2 uv = (place - shownFrom) / shownSize;  // in the source
    // Derivatives first, while every fragment of a quad runs the same code.
    vec2 fw = max(fwidth(uv), vec2(1e-6));
    vec2 du = dFdx(uv), dv = dFdy(uv);
    float docPerScreen = max(length(dFdx(docPos)), length(dFdy(docPos)));
    if (docPos.x < 0.0 || docPos.y < 0.0 || docPos.x > docSize.x || docPos.y > docSize.y)
        cov = 0.0;  // results are clipped to the canvas
    if (!meshed)  // a warp's mesh is its outline
        cov *= clamp((outlineBand - outsideOutline(docPos)) / max(docPerScreen, 1e-6) + 0.5, 0.0, 1.0);  // and to the box, over a screen pixel
    vec4 c;
    if (quality == kReadsNearest) {
        vec2 edge = clamp(min(uv, 1.0 - uv) / fw + 0.5, 0.0, 1.0);  // anti-aliased border of the quad
        cov *= edge.x * edge.y;
        c = textureGrad(source, clamp(uv, 0.0, 1.0), du, dv);
    } else {
        // Magnified, the canvas shows the result's pixels as blocks: each fragment takes its document pixel's value, worked out at
        // that pixel's centre with the steps of a document pixel, so the picture doesn't change look when the drag ends.
        if (docPerScreen <= kMagnified) {
            du /= docPerScreen, dv /= docPerScreen;
            if (meshed)
                place = onSurface(place, floor(docPos) + 0.5);
            else if (!inverseMap(floor(docPos) + 0.5, place))
                cov = 0.0;
            uv = (place - shownFrom) / shownSize;
        }
        vec2 step = vec2(length(vec2(du.x, dv.x)), length(vec2(du.y, dv.y))) * vec2(textureSize(source, 0));
        c = quality == kReadsLinear ? textureGrad(source, uv, du, dv) : weighed(uv, step);
    }
    color = c * (cov * opacity);
})";

// The warp with kStyledCells more on each side, their points carried straight on from the grid's end. The surface over the box stays the
// very same: past its ends WarpSurface takes a missing point to be exactly there.
transform::Warp carriedPast(const transform::Warp& warp) {
    const int n = warp.cells;
    transform::Warp out;
    out.cells = n + 2 * kStyledCells;
    const auto along = [n](int i, const auto& pointAt) -> QPointF {
        if (i < 0)
            return pointAt(0) + double(-i) * (pointAt(0) - pointAt(1));
        if (i > n)
            return pointAt(n) + double(i - n) * (pointAt(n) - pointAt(n - 1));
        return pointAt(i);
    };
    for (int j = -kStyledCells; j <= n + kStyledCells; ++j)
        for (int i = -kStyledCells; i <= n + kStyledCells; ++i)
            out.point.push_back(along(j, [&](int row) { return along(i, [&](int column) { return warp.at(column, row); }); }));
    return out;
}

// How far past the quad's outline what lies `reach` past the box lands, in destination pixels: by its longest sides' scale.
double landedReach(const QRect& box, const transform::Quad& quad, const QMargins& reach) {
    const auto side = [&](std::size_t i) { return QLineF(quad.corner[i], quad.corner[(i + 1) % quad.corner.size()]).length(); };
    return std::max(reach.left(), reach.right()) * std::max(side(0), side(2)) / box.width() +
           std::max(reach.top(), reach.bottom()) * std::max(side(1), side(3)) / box.height();
}
}

FloatingLayerRenderer::~FloatingLayerRenderer() = default;

bool FloatingLayerRenderer::initialize() {
    if (m_ready)
        return true;
    initializeOpenGLFunctions();
    m_program = std::make_unique<QOpenGLShaderProgram>();
    const QByteArray fragment = QByteArray(kFragmentShader).replace("kMostWarpPoints", QByteArray::number(kMostWarpPoints));
    if (!m_program->addShaderFromSourceCode(QOpenGLShader::Vertex, kVertexShader) ||
        !m_program->addShaderFromSourceCode(QOpenGLShader::Fragment, fragment) || !m_program->link()) {
        m_log = m_program->log();
        m_program.reset();
        return false;
    }
    m_vao.create();
    m_meshVao.create();
    m_mesh.create();
    m_mesh.setUsagePattern(QOpenGLBuffer::StreamDraw);  // made again at every drag step
    const QOpenGLContext* context = QOpenGLContext::currentContext();
    m_texStorage = !s_noTexStorageForTesting &&
                   (context->format().version() >= kTexStorageVersion || context->hasExtension("GL_ARB_texture_storage"));
    uploadKernels();
    m_ready = true;
    return true;
}

void FloatingLayerRenderer::uploadKernels() {
    std::size_t length = 0;
    for (const transform::Interpolation q : kKernelRows)
        length = std::max(length, transform::kernelSamples(q).samples->size());
    std::vector<float> rows(length * kKernelRows.size(), 0.0f);
    for (std::size_t r = 0; r < kKernelRows.size(); ++r) {
        const std::vector<double>& samples = *transform::kernelSamples(kKernelRows[r]).samples;
        std::ranges::transform(samples, rows.begin() + std::ptrdiff_t(r * length), [](double v) { return float(v); });
    }
    // Made while the canvas sets itself up, which carries on with the texture it had bound: that is put back after.
    GLint bound = 0, alignment = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
    glGenTextures(1, &m_kernels);
    glBindTexture(GL_TEXTURE_2D, m_kernels);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R32F, GLsizei(length), GLsizei(kKernelRows.size()), 0, GL_RED, GL_FLOAT, rows.data());
    glPixelStorei(GL_UNPACK_ALIGNMENT, alignment);
    glBindTexture(GL_TEXTURE_2D, GLuint(bound));
}

void FloatingLayerRenderer::release(bool glAlive) {
    if (glAlive)
        unload();
    m_owner = nullptr;
    m_below = m_above = m_source = 0;
    if (glAlive && m_kernels)
        glDeleteTextures(1, &m_kernels);
    m_kernels = 0;
    if (glAlive && m_ready) {
        m_vao.destroy();
        m_meshVao.destroy();
        m_mesh.destroy();
    }
    m_program.reset();  // Qt's resource guard frees the program in its own context, or not at all once that is gone
    m_ready = false;
}

GLuint FloatingLayerRenderer::upload(QOpenGLFunctions& gl, const QImage& image, bool storage, const QSize& size, const QPoint& at) {
    if (image.isNull())
        return 0;
    GLuint tex = 0;
    gl.glGenTextures(1, &tex);
    gl.glBindTexture(GL_TEXTURE_2D, tex);
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gl.glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    gl.glPixelStorei(GL_UNPACK_ROW_LENGTH, static_cast<GLint>(image.bytesPerLine() / 4));
    const bool whole = at.isNull() && image.size() == size;
    if (storage) {
        // Room for every level at once. Without it glGenerateMipmap first makes room for the levels one by one, which took 25 ms
        // for 3000 x 3000 on an RTX 4070 SUPER, against 0.2 ms with it; the levels read back are the same either way.
        QOpenGLContext::currentContext()->extraFunctions()->glTexStorage2D(GL_TEXTURE_2D, MipmapChain::levelsAfter(size) + 1, GL_RGBA8,
                                                                           size.width(), size.height());
    } else
        gl.glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, size.width(), size.height(), 0, GL_RGBA, GL_UNSIGNED_BYTE,
                        whole ? image.constBits() : nullptr);
    if (!whole)
        clearToTransparent(gl, tex);
    if (storage || !whole)
        gl.glTexSubImage2D(GL_TEXTURE_2D, 0, at.x(), at.y(), image.width(), image.height(), GL_RGBA, GL_UNSIGNED_BYTE, image.constBits());
    gl.glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    gl.glGenerateMipmap(GL_TEXTURE_2D);  // zoomed-out views and shrinking transforms read the smaller levels
    return tex;
}

void FloatingLayerRenderer::setTexStorageForTesting(bool allowed) {
    s_noTexStorageForTesting = !allowed;
}

void FloatingLayerRenderer::load(const void* owner, const FloatingPreview& preview) {
    unload();
    m_owner = owner;
    m_docSize = preview.below.size();
    m_box = preview.box;
    m_shown = preview.shown();
    m_opacity = preview.opacity;
    m_below = upload(*this, preview.below, m_texStorage, preview.below.size(), QPoint());
    m_above = upload(*this, preview.above, m_texStorage, preview.above.size(), QPoint());
    // The size of all it shows, with the pixels' own rectangle in it, so the shader samples it as the whole.
    m_source = upload(*this, preview.source, m_texStorage, m_shown.size(), preview.sourceRect.topLeft() - m_shown.topLeft());
}

void FloatingLayerRenderer::unload() {
    for (GLuint* t : {&m_below, &m_above, &m_source}) {
        if (*t)
            glDeleteTextures(1, t);
        *t = 0;
    }
    m_owner = nullptr;
}

void FloatingLayerRenderer::drawFloating(const QMatrix4x4& docToClip, const transform::Quad& quad, double perspective,
                                         transform::Interpolation quality) {
    if (!m_ready || !m_source || m_opacity <= 0.0)
        return;
    using transform::Quad;
    const QPointF a = quad.corner[0], e = quad.corner[1] - quad.corner[0], f = quad.corner[3] - quad.corner[0];
    const QPointF g = quad.corner[0] - quad.corner[1] + quad.corner[2] - quad.corner[3];
    perspective = transform::perspectiveFor(quad, perspective);  // 0 for a box that isn't convex, as on the CPU
    QTransform projective;
    if (perspective > 0.0 &&
        !QTransform::quadToSquare(QPolygonF({quad.corner[0], quad.corner[1], quad.corner[2], quad.corner[3]}), projective))
        perspective = 0.0;

    double x0 = a.x(), x1 = a.x(), y0 = a.y(), y1 = a.y();
    for (const QPointF& p : quad.corner) {
        x0 = std::min(x0, p.x()), x1 = std::max(x1, p.x());
        y0 = std::min(y0, p.y()), y1 = std::max(y1, p.y());
    }
    if (quality != transform::Interpolation::Nearest) {  // and the smooth qualities' soft edge past the quad
        const QRect reach = transform::landingBounds(m_box, quad, quality, perspective);
        x0 = std::min<double>(x0, reach.left()), x1 = std::max<double>(x1, reach.right() + 1);
        y0 = std::min<double>(y0, reach.top()), y1 = std::max<double>(y1, reach.bottom() + 1);
    }
    // A box that isn't convex folds past its outline, so what the styles draw there waits for the drag's pause.
    const QMargins reach(m_box.left() - m_shown.left(), m_box.top() - m_shown.top(), m_shown.right() - m_box.right(),
                         m_shown.bottom() - m_box.bottom());
    const double past = transform::isConvex(quad) ? landedReach(m_box, quad, reach) : 0.0;
    x0 -= past, y0 -= past, x1 += past, y1 += past;
    x0 = std::max(0.0, std::floor(x0) - 2), y0 = std::max(0.0, std::floor(y0) - 2);
    x1 = std::min<double>(m_docSize.width(), std::ceil(x1) + 2), y1 = std::min<double>(m_docSize.height(), std::ceil(y1) + 2);
    if (x1 <= x0 || y1 <= y0)
        return;

    const QMatrix3x3 proj = [&] {
        const float v[9] = {float(projective.m11()), float(projective.m21()), float(projective.m31()),
                            float(projective.m12()), float(projective.m22()), float(projective.m32()),
                            float(projective.m13()), float(projective.m23()), float(projective.m33())};
        return QMatrix3x3(v);
    }();

    beginDraw(docToClip, quality, m_box);
    m_program->setUniformValue("meshed", false);
    m_program->setUniformValue("bounds", QVector4D(float(x0), float(y0), float(x1), float(y1)));
    m_program->setUniformValue("outlineBand", float(transform::outlineBand(m_box, quad, quality) + past));
    m_program->setUniformValue("a", QVector2D(float(a.x()), float(a.y())));
    m_program->setUniformValue("e", QVector2D(float(e.x()), float(e.y())));
    m_program->setUniformValue("f", QVector2D(float(f.x()), float(f.y())));
    m_program->setUniformValue("g", QVector2D(float(g.x()), float(g.y())));
    m_program->setUniformValue("projective", proj);
    m_program->setUniformValue("perspective", float(perspective));
    m_vao.bind();
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    m_vao.release();
    endDraw();
}

void FloatingLayerRenderer::drawFloating(const QMatrix4x4& docToClip, const transform::Warp& boxed, transform::Interpolation quality) {
    if (!m_ready || !m_source || m_opacity <= 0.0)
        return;
    const bool styledPast = m_shown != m_box;
    const transform::Warp warp = styledPast ? carriedPast(boxed) : boxed;
    QRectF square = m_box;
    if (styledPast) {
        const double across = square.width() * kStyledCells / boxed.cells, down = square.height() * kStyledCells / boxed.cells;
        square.adjust(-across, -down, across, down);
    }
    const transform::WarpTriangles mesh = transform::warpTriangles(square.toAlignedRect(), warp, quality, kPreviewPieceSpan);
    std::vector<QVector2D> points;
    for (const QPointF& p : warp.point)
        points.emplace_back(float(p.x()), float(p.y()));
    beginDraw(docToClip, quality, square);
    m_program->setUniformValue("meshed", true);
    m_program->setUniformValueArray("warpPoints", points.data(), int(points.size()));
    m_program->setUniformValue("warpCells", warp.cells);
    m_program->setUniformValue("warpPiece", QVector2D(float(mesh.piece), float(mesh.piece)));
    m_program->setUniformValue("warpTension", float(transform::kWarpTension));
    m_program->setUniformValue("newtonSteps", transform::kWarpNewtonSteps);
    m_meshVao.bind();
    m_mesh.bind();
    m_mesh.allocate(mesh.corners.data(), int(mesh.corners.size() * sizeof(mesh.corners[0])));
    constexpr GLsizei kStride = sizeof(std::array<float, 4>);  // a corner: its place, then where it reads
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, kStride, nullptr);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, kStride, reinterpret_cast<const void*>(2 * sizeof(float)));
    glDrawArrays(GL_TRIANGLES, 0, GLsizei(mesh.corners.size()));
    m_mesh.release();
    m_meshVao.release();
    endDraw();
}

void FloatingLayerRenderer::beginDraw(const QMatrix4x4& docToClip, transform::Interpolation quality, const QRectF& square) {
    const ShaderReads reads = quality == transform::Interpolation::Nearest    ? ShaderReads::Nearest
                              : quality == transform::Interpolation::Bilinear ? ShaderReads::Linear
                                                                              : ShaderReads::Kernel;
    const KernelRow row = kernelRow(quality);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, m_kernels);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, m_source);
    const bool linear = reads == ShaderReads::Linear;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, linear ? GL_LINEAR : GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, linear ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST);
    // Nearest clamps the place it reads and draws its own edge; the smooth qualities read the transparent border past the box.
    const GLint wrap = reads == ShaderReads::Nearest ? GL_CLAMP_TO_EDGE : GL_CLAMP_TO_BORDER;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    m_program->bind();
    m_program->setUniformValue("docToClip", docToClip);
    m_program->setUniformValue("source", 0);
    m_program->setUniformValue("quality", int(reads));
    m_program->setUniformValue("kernels", 1);
    m_program->setUniformValue("kernelRow", row.row);
    m_program->setUniformValue("kernelRadius", float(row.radius));
    m_program->setUniformValue("kernelSamples", float(row.perSourcePixel));
    m_program->setUniformValue("topLevel", MipmapChain::levelsAfter(m_shown.size()));
    const QRectF shown = m_shown;
    m_program->setUniformValue("shownFrom", QVector2D(float((shown.left() - square.left()) / square.width()),
                                                      float((shown.top() - square.top()) / square.height())));
    m_program->setUniformValue("shownSize", QVector2D(float(shown.width() / square.width()), float(shown.height() / square.height())));
    m_program->setUniformValue("docSize", QVector2D(float(m_docSize.width()), float(m_docSize.height())));
    m_program->setUniformValue("opacity", float(m_opacity));
}

void FloatingLayerRenderer::endDraw() {
    m_program->release();
    glActiveTexture(GL_TEXTURE1);  // the canvas's own drawing uses the first unit alone
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
}

FloatingLayerRenderer::KernelRow FloatingLayerRenderer::kernelRow(transform::Interpolation quality) {
    for (std::size_t r = 0; r < kKernelRows.size(); ++r)
        if (kKernelRows[r] == quality) {
            const transform::KernelSamples k = transform::kernelSamples(quality);
            return {int(r), k.radius, k.perSourcePixel};
        }
    return {};  // Nearest and Bilinear: the shader reads no kernel
}
}
