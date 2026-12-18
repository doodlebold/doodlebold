#include "ui/color/ColorWheelView.h"

#include "core/color/ColorModels.h"
#include "core/color/ColorState.h"

#include <QMouseEvent>
#include <QPainter>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <tuple>

namespace doodlebold {

namespace {

constexpr double kRingWidth = 0.24;
constexpr double kDiscGap = 0.06;
// The wheel's drawn details, px at 100 % (component metrics): the ring's room inside the widget, the knobs' black outline
// (its width and its reach past the knob) and white ring, how far the hue knob reaches past the ring's width, the disc
// knob's radius, and the reach of a press round the disc and the ring.
constexpr Theme::PxF kRingMargin{8.0};     // component metric, described above
constexpr Theme::PxF kKnobOutline{1.0};    // component metric, described above
constexpr Theme::PxF kKnobOutlineReach{1.5};  // component metric, described above
constexpr Theme::PxF kKnobRing{2.5};       // component metric, described above
constexpr Theme::PxF kHueKnobReach{1.0};   // component metric, described above
constexpr Theme::PxF kDiscKnob{6.0};       // component metric, described above
constexpr Theme::PxF kDiscPressReach{1.0};  // component metric, described above
constexpr Theme::PxF kRingPressReach{2.0};  // component metric, described above

// The square (-1 … 1 each way) into the disc and back, by the elliptical grid mapping: smooth everywhere, the square's edges
// become the rim.
QPointF squareToDisc(double x, double y) {
    return {x * std::sqrt(1.0 - y * y / 2.0), y * std::sqrt(1.0 - x * x / 2.0)};
}
double squareCoordinate(double along, double across) {
    const double common = 2.0 + along * along - across * across, twice = 2.0 * std::numbers::sqrt2 * along;
    return 0.5 * std::sqrt(std::max(0.0, common + twice)) - 0.5 * std::sqrt(std::max(0.0, common - twice));
}
QPointF discToSquare(double u, double v) {
    if (const double r = std::hypot(u, v); r > 1.0)  // outside the disc: the nearest point of the rim
        u /= r, v /= r;
    return {std::clamp(squareCoordinate(u, v), -1.0, 1.0), std::clamp(squareCoordinate(v, u), -1.0, 1.0)};
}

// The wheel's pictures are dithered so that slow shading shows no bands of single 8-bit levels: before rounding, each channel
// gets a fixed threshold from an ordered (Bayer) matrix tiled over the device pixels. Ordered rather than random, so the picture
// is the same on every repaint and never flickers while the hue moves.
// The matrix's side, pixels (as bits): 8 × 8, the textbook size, gives 64 thresholds, so even a gentle slope breaks up finely;
// a larger matrix shows its own pattern sooner than it helps.
constexpr int kDitherBits = 3;
constexpr int kDitherSize = 1 << kDitherBits;
// How far the threshold reaches, in 8-bit levels: one level in all (±½ round the value), the least that hides a step between two
// levels; more would only add noise. The thresholds stay strictly inside ±½, so exact levels (0, 255, a pure hue) never move.
constexpr double kDitherSpan = 1.0;

// The Bayer matrix's rank (0 … 63) at a pixel: the bits of x ^ y and of y, interleaved and reversed (the standard construction).
constexpr int bayerRank(int x, int y) {
    int rank = 0;
    for (int bit = 0; bit < kDitherBits; ++bit) {
        const int diagonal = ((x ^ y) >> bit) & 1, row = (y >> bit) & 1;
        rank |= ((diagonal << 1) | row) << (2 * (kDitherBits - 1 - bit));
    }
    return rank;
}
static_assert(bayerRank(0, 0) == 0 && bayerRank(1, 0) == 32 && bayerRank(2, 0) == 8 && bayerRank(0, 1) == 48 && bayerRank(1, 1) == 16 &&
                  bayerRank(7, 7) == 21,
              "the textbook 8 × 8 matrix's corners");

double ditherThreshold(int x, int y) {
    constexpr int ranks = kDitherSize * kDitherSize;
    return ((bayerRank(x % kDitherSize, y % kDitherSize) + 0.5) / ranks - 0.5) * kDitherSpan;
}

// One premultiplied pixel from unrounded levels, dithered at device pixel (x, y), with `cover` (0 … 1) of it inside the shape.
QRgb ditheredPixel(const color::HsvLevels& levels, int x, int y, double cover) {
    const double threshold = ditherThreshold(x, y);
    const auto level = [threshold](double v) { return std::clamp(int(std::floor(v + 0.5 + threshold)), 0, 255); };
    const int a = int(std::lround(cover * 255));
    return qRgba(level(levels[0]) * a / 255, level(levels[1]) * a / 255, level(levels[2]) * a / 255, a);
}

double hueAt(double angle) {
    return std::fmod(std::fmod(150.0 - angle, 360.0) + 360.0, 360.0);
}
double angleOf(double hue) {
    return 150.0 - hue;
}

}

ColorWheelView::ColorWheelView(ColorState* state, QWidget* parent) : QWidget(parent), m_state(state) {
    setObjectName(QStringLiteral("colorWheel"));
    QSizePolicy policy(QSizePolicy::Preferred, QSizePolicy::Preferred);
    policy.setHeightForWidth(true);
    setSizePolicy(policy);
    connect(state, &ColorState::changed, this, &ColorWheelView::syncFromState);
    syncFromState();
}

QPointF ColorWheelView::centre() const {
    return QRectF(rect()).center();
}

double ColorWheelView::outerRadius() const {
    return std::min(width(), height()) / 2.0 - kRingMargin;
}

double ColorWheelView::innerRadius() const {
    return outerRadius() * (1.0 - kRingWidth);
}

double ColorWheelView::discRadius() const {
    return innerRadius() - outerRadius() * kDiscGap;
}

QPointF ColorWheelView::discPoint(double chroma, double value) const {
    const QPointF d = squareToDisc(2.0 * chroma - 1.0, 1.0 - 2.0 * value);
    return centre() + d * discRadius();
}

std::pair<double, double> ColorWheelView::chromaValueAt(const QPointF& pos) const {
    const QPointF d = (pos - centre()) / discRadius();
    const QPointF sq = discToSquare(d.x(), d.y());
    return {(sq.x() + 1.0) / 2.0, (1.0 - sq.y()) / 2.0};
}

QColor ColorWheelView::discColor(double hue, double chroma, double value) {
    return color::fromHsv(hue, value > 0.0 ? std::min(1.0, chroma / value) : 0.0, value);
}

QPointF ColorWheelView::ringPoint(double hue) const {
    const double a = angleOf(hue) * std::numbers::pi / 180.0;
    const double r = (outerRadius() + innerRadius()) / 2.0;
    return centre() + QPointF(r * std::cos(a), -r * std::sin(a));
}

void ColorWheelView::syncFromState() {
    if (!m_state)
        return;
    const QColor c = m_state->color();
    if (c != m_shown) {
        m_v = color::value(c);
        m_chroma = color::hsvSaturation(c) * m_v;
        m_shown = c;
    }
    update();
}

void ColorWheelView::resizeEvent(QResizeEvent* e) {
    m_ring = QImage();
    QWidget::resizeEvent(e);
}

QImage ColorWheelView::discImage(double hue, QSize size, QPointF centre, double radius, qreal dpr) {
    QImage img(size, QImage::Format_ARGB32_Premultiplied);
    img.setDevicePixelRatio(dpr);
    img.fill(Qt::transparent);
    // Only the disc's square: the rest of the image stays clear.
    const int left = std::max(0, int(std::floor(centre.x() - radius - 1.0)));
    const int right = std::min(img.width(), int(std::ceil(centre.x() + radius + 1.0)));
    const int top = std::max(0, int(std::floor(centre.y() - radius - 1.0)));
    const int bottom = std::min(img.height(), int(std::ceil(centre.y() + radius + 1.0)));
    for (int y = top; y < bottom; ++y) {
        auto* line = reinterpret_cast<QRgb*>(img.scanLine(y));
        for (int x = left; x < right; ++x) {
            const double dx = x + 0.5 - centre.x(), dy = y + 0.5 - centre.y();
            const double cover = std::clamp(radius - std::hypot(dx, dy) + 0.5, 0.0, 1.0);
            if (cover <= 0.0)
                continue;
            const QPointF sq = discToSquare(dx / radius, dy / radius);
            const double chroma = (sq.x() + 1.0) / 2.0, value = (1.0 - sq.y()) / 2.0;
            const double saturation = value > 0.0 ? std::min(1.0, chroma / value) : 0.0;  // as discColor
            line[x] = ditheredPixel(color::hsvLevels(hue, saturation, value), x, y, cover);
        }
    }
    return img;
}

void ColorWheelView::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    const QPointF c = centre();
    const double outer = outerRadius(), inner = innerRadius();
    const qreal dpr = devicePixelRatioF();
    if (m_ring.size() != size() * dpr || m_ringFor != std::pair(outer, inner)) {
        m_ringFor = {outer, inner};
        m_ring = QImage(size() * dpr, QImage::Format_ARGB32_Premultiplied);
        m_ring.setDevicePixelRatio(dpr);
        m_ring.fill(Qt::transparent);
        const QPointF cd = c * dpr;
        const double outerD = outer * dpr, innerD = inner * dpr;
        for (int y = 0; y < m_ring.height(); ++y) {
            auto* line = reinterpret_cast<QRgb*>(m_ring.scanLine(y));
            for (int x = 0; x < m_ring.width(); ++x) {
                const double dx = x + 0.5 - cd.x(), dy = y + 0.5 - cd.y();
                const double r = std::hypot(dx, dy);
                const double cover = std::clamp(r - innerD + 0.5, 0.0, 1.0) * std::clamp(outerD - r + 0.5, 0.0, 1.0);
                if (cover <= 0.0)
                    continue;
                const double angle = std::atan2(-dy, dx) * 180.0 / std::numbers::pi;
                line[x] = ditheredPixel(color::hsvLevels(hueAt(angle), 1.0, 1.0), x, y, cover);
            }
        }
    }
    p.drawImage(QPointF(0, 0), m_ring);

    // Laid out as the ring, whole device pixels from the widget's corner: drawn at a fractional place it would be resampled,
    // which blurs the dither away.
    const double hue = m_state ? m_state->hue() : 0.0;
    if (const std::tuple key(hue, discRadius(), dpr); m_disc.size() != m_ring.size() || m_discFor != key) {
        m_discFor = key;
        m_disc = discImage(hue, m_ring.size(), c * dpr, discRadius() * dpr, dpr);
    }
    p.drawImage(QPointF(0, 0), m_disc);

    // The knobs sit on the user's colours, so they are black and white in every theme (as the canvas's marching ants are).
    const auto knob = [&p](const QPointF& at, double radius, const QColor& fill) {
        p.setPen(QPen(QColor(0, 0, 0, 120), kKnobOutline));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(at, radius + kKnobOutlineReach, radius + kKnobOutlineReach);
        p.setPen(QPen(Qt::white, kKnobRing));
        p.setBrush(fill);
        p.drawEllipse(at, radius, radius);
    };
    knob(ringPoint(hue), (outer - inner) / 2.0 + kHueKnobReach, color::fromHsv(hue, 1.0, 1.0));
    knob(discPoint(m_chroma, m_v), kDiscKnob, discColor(hue, m_chroma, m_v));
}

void ColorWheelView::mousePressEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton) {
        QWidget::mousePressEvent(e);
        return;
    }
    const QPointF pos = e->position();
    const QPointF d = pos - centre();
    const double r = std::hypot(d.x(), d.y());
    if (r <= discRadius() + kDiscPressReach)
        m_drag = Drag::Disc;
    else if (r >= innerRadius() - kRingPressReach && r <= outerRadius() + kRingPressReach)
        m_drag = Drag::Ring;
    else
        return;
    pick(pos);
}

void ColorWheelView::mouseMoveEvent(QMouseEvent* e) {
    if (m_drag != Drag::None)
        pick(e->position());
}

void ColorWheelView::mouseReleaseEvent(QMouseEvent* e) {
    if (m_drag != Drag::None && e->button() == Qt::LeftButton)
        m_drag = Drag::None;
}

void ColorWheelView::pick(const QPointF& pos) {
    if (!m_state)
        return;
    double hue = m_state->hue();
    if (m_drag == Drag::Ring) {
        const QPointF d = pos - centre();
        hue = hueAt(std::atan2(-d.y(), d.x()) * 180.0 / std::numbers::pi);
    } else {
        std::tie(m_chroma, m_v) = chromaValueAt(pos);
    }
    m_shown = discColor(hue, m_chroma, m_v);
    m_state->setColor(m_shown, hue);
    update();
}

}
