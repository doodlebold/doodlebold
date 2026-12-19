#include "core/transform/Warp.h"

#include <algorithm>
#include <cmath>

namespace doodlebold::transform {

namespace {

// The cardinal spline's tension τ: a point's slope is τ times the step from the point before it to the point after. ½ makes it
// Catmull-Rom's, the one value for which evenly spaced points give a straight line at an even pace, so a fresh grid is the box
// itself; others bow a straight row of points (less) or overshoot (more).
constexpr double kTension = 0.5;

// The cardinal spline's four weights at t in [0, 1], for the points before, at the start of, at the end of and after a cell; and
// their slopes along t.
std::array<double, 4> weights(double t) {
    const double t2 = t * t, t3 = t2 * t;
    return {-kTension * t + 2.0 * kTension * t2 - kTension * t3, 1.0 + (kTension - 3.0) * t2 + (2.0 - kTension) * t3,
            kTension * t + (3.0 - 2.0 * kTension) * t2 + (kTension - 2.0) * t3, -kTension * t2 + kTension * t3};
}

std::array<double, 4> slopes(double t) {
    const double t2 = t * t;
    return {-kTension + 4.0 * kTension * t - 3.0 * kTension * t2, 2.0 * (kTension - 3.0) * t + 3.0 * (2.0 - kTension) * t2,
            kTension + 2.0 * (3.0 - 2.0 * kTension) * t + 3.0 * (kTension - 2.0) * t2, -2.0 * kTension * t + 3.0 * kTension * t2};
}

// The cell a place along one side falls in, of `cells`, and how far into it (0 at its start, 1 at its end).
int cellOf(double s, int cells, double& t) {
    const double x = s * cells;
    const int c = std::clamp(static_cast<int>(std::floor(x)), 0, cells - 1);
    t = x - c;
    return c;
}

// Places sampled along each side of a cell to measure how far across it is on the screen: its sides bow between the points, and
// four straight steps along each follow a cubic's bow closely enough to size the mesh's pieces by.
constexpr int kSpanSteps = 4;
// The most pieces along each side of the mesh, whatever the box's size: 512 keeps a mesh to about a quarter of a million pieces
// (4 MB of places). A box over 4000 pixels across at one cell then has pieces of more than 8 pixels, which still follow the curve:
// the pixels' places are refined on the surface itself.
constexpr int kMostPieces = 512;

double length(const QPointF& p) {
    return std::sqrt(p.x() * p.x() + p.y() * p.y());
}

}

Warp Warp::over(const QRect& box, const Quad& quad, double perspective, int cells) {
    Warp w;
    w.cells = std::clamp(cells, kFewestCells, kMostCells);
    const auto land = transform::pointLanding(box, quad, perspective);
    w.point.reserve(static_cast<std::size_t>(w.side() * w.side()));
    for (int j = 0; j <= w.cells; ++j)
        for (int i = 0; i <= w.cells; ++i)
            w.point.push_back(
                land(QPointF(box.left() + double(box.width()) * i / w.cells, box.top() + double(box.height()) * j / w.cells)));
    return w;
}

Quad Warp::corners() const {
    return {{at(0, 0), at(cells, 0), at(cells, cells), at(0, cells)}};
}

WarpSurface::WarpSurface(const Warp& warp) : m_cells(warp.cells) {
    const int n = m_cells, side = n + 3;
    m_widened.assign(static_cast<std::size_t>(side * side), QPointF());
    const auto put = [&](int i, int j) -> QPointF& { return m_widened[static_cast<std::size_t>((j + 1) * side + (i + 1))]; };
    for (int j = 0; j <= n; ++j) {
        for (int i = 0; i <= n; ++i)
            put(i, j) = warp.at(i, j);
        put(-1, j) = 2.0 * warp.at(0, j) - warp.at(1, j);
        put(n + 1, j) = 2.0 * warp.at(n, j) - warp.at(n - 1, j);
    }
    for (int i = -1; i <= n + 1; ++i) {
        put(i, -1) = 2.0 * put(i, 0) - put(i, 1);
        put(i, n + 1) = 2.0 * put(i, n) - put(i, n - 1);
    }
}

void WarpSurface::sum(double u, double v, bool withSlopes, QPointF& place, QPointF& alongU, QPointF& alongV) const {
    double s, t;
    const int ci = cellOf(u, m_cells, s), cj = cellOf(v, m_cells, t);
    const std::array<double, 4> wu = weights(s), wv = weights(t);
    std::array<QPointF, 4> rows;   // each row's curve at u
    std::array<QPointF, 4> rowsU;  // and its slope along u
    const std::array<double, 4> du = withSlopes ? slopes(s) : std::array<double, 4>{};
    for (int b = 0; b < 4; ++b) {
        QPointF r, ru;
        for (int a = 0; a < 4; ++a) {
            const QPointF& p = widened(ci - 1 + a, cj - 1 + b);
            r += wu[static_cast<std::size_t>(a)] * p;
            if (withSlopes)
                ru += du[static_cast<std::size_t>(a)] * p;
        }
        rows[static_cast<std::size_t>(b)] = r;
        rowsU[static_cast<std::size_t>(b)] = ru;
    }
    place = QPointF();
    for (int b = 0; b < 4; ++b)
        place += wv[static_cast<std::size_t>(b)] * rows[static_cast<std::size_t>(b)];
    if (!withSlopes)
        return;
    const std::array<double, 4> dv = slopes(t);
    alongU = alongV = QPointF();
    for (int b = 0; b < 4; ++b) {
        alongU += wv[static_cast<std::size_t>(b)] * rowsU[static_cast<std::size_t>(b)];
        alongV += dv[static_cast<std::size_t>(b)] * rows[static_cast<std::size_t>(b)];
    }
    alongU *= m_cells;  // per unit of the square, not of a cell
    alongV *= m_cells;
}

QPointF WarpSurface::at(double u, double v) const {
    QPointF place, unusedU, unusedV;
    sum(u, v, false, place, unusedU, unusedV);
    return place;
}

void WarpSurface::at(double u, double v, QPointF& place, QPointF& alongU, QPointF& alongV) const {
    sum(u, v, true, place, alongU, alongV);
}

WarpMesh WarpMesh::of(const WarpSurface& surface, double mostSpan) {
    const int n = surface.cells(), probes = n * kSpanSteps;
    std::vector<QPointF> probe(static_cast<std::size_t>((probes + 1) * (probes + 1)));
    for (int j = 0; j <= probes; ++j)
        for (int i = 0; i <= probes; ++i)
            probe[static_cast<std::size_t>(j * (probes + 1) + i)] = surface.at(double(i) / probes, double(j) / probes);
    const auto at = [&](int i, int j) { return probe[static_cast<std::size_t>(j * (probes + 1) + i)]; };
    // The longest side of any cell, along the probes' lines through it.
    double longest = 0.0;
    for (int cj = 0; cj < n; ++cj)
        for (int ci = 0; ci < n; ++ci)
            for (int line = 0; line <= kSpanSteps; ++line) {
                double across = 0.0, down = 0.0;
                for (int k = 0; k < kSpanSteps; ++k) {
                    const int i = ci * kSpanSteps, j = cj * kSpanSteps;
                    across += length(at(i + k + 1, j + line) - at(i + k, j + line));
                    down += length(at(i + line, j + k + 1) - at(i + line, j + k));
                }
                longest = std::max({longest, across, down});
            }
    const int perCell = std::clamp(static_cast<int>(std::ceil(longest / mostSpan)), 1, std::max(1, kMostPieces / n));
    WarpMesh mesh;
    mesh.across = n * perCell;
    mesh.vertex.reserve(static_cast<std::size_t>((mesh.across + 1) * (mesh.across + 1)));
    for (int b = 0; b <= mesh.across; ++b)
        for (int a = 0; a <= mesh.across; ++a)
            mesh.vertex.push_back(surface.at(double(a) / mesh.across, double(b) / mesh.across));
    return mesh;
}

QPolygonF WarpMesh::outline() const {
    QPolygonF out;
    for (int a = 0; a < across; ++a)
        out << at(a, 0);
    for (int b = 0; b < across; ++b)
        out << at(across, b);
    for (int a = across; a > 0; --a)
        out << at(a, across);
    for (int b = across; b > 0; --b)
        out << at(0, b);
    return out;
}

std::function<QPointF(const QPointF&)> pointLanding(const QRect& sourceRect, const Warp& warp) {
    return [surface = WarpSurface(warp), origin = QPointF(sourceRect.topLeft()), w = double(sourceRect.width()),
            h = double(sourceRect.height())](const QPointF& p) { return surface.at((p.x() - origin.x()) / w, (p.y() - origin.y()) / h); };
}

}
