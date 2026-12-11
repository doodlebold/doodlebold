#pragma once

#include "core/effects/EffectRender.h"
#include "core/raster/TiledImage.h"

#include <QPoint>
#include <QRect>

#include <cmath>
#include <vector>

namespace doodlebold {

// A premultiplied pixel, each channel 0 … 1.
struct Px {
    float r = 0, g = 0, b = 0, a = 0;

    Px& operator+=(const Px& o) {
        r += o.r;
        g += o.g;
        b += o.b;
        a += o.a;
        return *this;
    }
    Px operator*(float w) const { return {r * w, g * w, b * w, a * w}; }
};

inline constexpr int kTilePixels = Tile::kSize * Tile::kSize;

// At a point where pixel (i, j) has its centre at (i + 0.5, j + 0.5): the four pixels round it, mixed by how near it is to each.
// TileGrid and NearPixels both mix with this, so both give the same value to the last bit.
template <typename PixelAt> Px bilinearOf(const PixelAt& pixel, float x, float y) {
    const float fx = x - 0.5f, fy = y - 0.5f;
    const int x0 = static_cast<int>(std::floor(fx)), y0 = static_cast<int>(std::floor(fy));
    const float wx = fx - static_cast<float>(x0), wy = fy - static_cast<float>(y0);
    Px out = pixel(x0, y0) * ((1 - wx) * (1 - wy));
    out += pixel(x0 + 1, y0) * (wx * (1 - wy));
    out += pixel(x0, y0 + 1) * ((1 - wx) * wy);
    out += pixel(x0 + 1, y0 + 1) * (wx * wy);
    return out;
}

// The layer's tiles in a flat table over the canvas and the margin round it (TiledImage::nearArea()), so reading a pixel there
// costs no hash lookup; a tile farther out is looked up in the layer. With `edges`, a pixel outside it reads as the nearest one
// inside (the canvas's border carries on outwards).
class TileGrid {
public:
    explicit TileGrid(const TiledImage& image, const QRect& edges = {});

    const Tile* tile(int tx, int ty) const;
    Px pixel(int x, int y) const;
    // At a point where pixel (i, j) has its centre at (i + 0.5, j + 0.5); between centres it mixes the four around.
    Px bilinear(float x, float y) const;
    // The pixels of r, row by row, 4 floats each.
    void read(const QRect& r, float* out) const;

private:
    void readRun(int y, int x0, int n, float* out) const;
    void readInside(int y, int x0, int n, float* out) const;

    const TiledImage* m_image;
    QRect m_edges;
    int m_tx0 = 0, m_ty0 = 0, m_cols = 0, m_rows = 0;
    std::vector<const Tile*> m_tiles;
};

// A rectangle of the grid's pixels read once, for an effect that samples round each pixel many times: a sample then reads a
// flat table instead of finding its tile four times. Its bilinear() is the grid's at any point whose four pixels lie inside.
class NearPixels {
public:
    NearPixels(const TileGrid& grid, const QRect& r);

    Px bilinear(float x, float y) const {
        return bilinearOf([this](int px, int py) { return pixel(px, py); }, x, y);
    }

private:
    Px pixel(int x, int y) const {
        Q_ASSERT(m_rect.contains(x, y));
        const float* p = m_px.data() + (static_cast<std::ptrdiff_t>(y - m_rect.top()) * m_rect.width() + (x - m_rect.left())) * 4;
        return {p[0], p[1], p[2], p[3]};
    }

    QRect m_rect;
    std::vector<float> m_px;
};

// A Gaussian blur of the layer, read a tile at a time. Up to kDirectSigma it convolves each tile's own neighbourhood; above,
// it blurs a picture reduced k times once and enlarges it again for each tile, so a wide blur costs about as much as a
// narrow one.
class BlurField {
public:
    static constexpr double kDirectSigma = 12;

    // sigma in pixels.
    BlurField(const TileGrid& grid, double sigma);

    // How far from a pixel the blur reads.
    int reach() const { return m_reach; }
    // Where tile() will be asked for; then prepare() once.
    void setArea(const QRect& area);
    void prepare(const ParallelRun& parallel);
    // The blurred tile, kTilePixels pixels of 4 floats.
    void tile(TileCoord c, float* out) const;

private:
    void directTile(TileCoord c, float* out) const;
    void reducedTile(TileCoord c, float* out) const;
    void reduceRow(int row);
    void blurReducedRow(int row);
    void blurReducedColumn(int column);

    const TileGrid& m_grid;
    double m_sigma;
    int m_reach = 0;
    std::vector<float> m_kernel;  // 2·radius + 1 weights, for the direct blur or the reduced picture's
    int m_factor = 1;             // k: one reduced pixel is k × k of the layer's
    QPoint m_origin;              // the layer pixel where the reduced picture starts
    int m_width = 0, m_height = 0;
    std::vector<float> m_reduced;
};

std::vector<float> gaussianKernel(double sigma);

// out[i] = Σ kernel[j] · in[i + j] for n pixels of 4 floats; `in` holds n + kernel.size() - 1 pixels. Strides in pixels.
void convolve(const float* in, int inStride, float* out, int outStride, int n, const std::vector<float>& kernel);

}
