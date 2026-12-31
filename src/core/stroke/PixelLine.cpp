// The Pixel Pen's line. docs/brush-engine/pixel-line.md explains the named values.
#include "core/stroke/PixelLine.h"

#include "core/util/Maths.h"

#include <algorithm>
#include <cmath>

namespace doodlebold {

namespace {

// px: from a pixel's top left corner to its middle.
constexpr double kToMiddle = 0.5;
// px: a pressed width under this is the regular one-pixel tip, so a light touch leaves a clean line of single pixels. Halfway to 2 px.
constexpr double kOnePixelUnder = 1.5;
// px: an exact tip lies this far right of the pen and this far down, so of two pixels whose middles are both on its rim it takes the right
// or lower one alone. Without it a line along pixel middles could come out a pixel too wide.
constexpr double kRimLean = 0.01;
// px: an exact tip's rim is this much further out, so the dip between two tips an eighth of a pixel apart leaves out no pixel on the rim.
constexpr double kRimSpare = 0.008;
// px: the widest radius whose tips lie as close as they can, for widths up to 20 px, the widest compared with the reference pixel by pixel.
constexpr double kCloseRadius = 10.5;
// Times the finest step: tips are spaced out only where they can lie this far apart. They go at whole steps, so under two of them the next
// tip is one step on whatever the spacing.
constexpr double kLeastStepsApart = 2.0;
// px: tips further apart than one pixel and this leave a gap in the line. Half a pixel is the most the nearest pixel can be off by, and the
// hundredth keeps an exact half from counting.
constexpr double kGapSpare = 0.51;
// px: a corner is between two straight runs of at least this length each, so a trembling pen's own small turns are none.
constexpr double kCornerRun = 0.75;
// The cosine of the least turn that is a corner, 60 degrees: a drawn square's and a zigzag's are, a small circle's pixels aren't.
constexpr double kCornerCosine = 0.5;

QPoint pixelOf(QPointF centre) {
    return QPoint(static_cast<int>(std::floor(centre.x())), static_cast<int>(std::floor(centre.y())));
}

double longerSideOf(QPointF way) {
    return std::max(std::abs(way.x()), std::abs(way.y()));
}

// px along the longer way: how far apart tips of this radius may lie. The dip between two of them at the rim is their distance squared
// over 8 radii, and on a slope of 45 degrees they lie a root of 2 further apart than along the longer way. So this keeps every dip
// within kRimSpare, too little to see.
double spacingOf(double radius) {
    return 2.0 * std::sqrt(radius * kRimSpare);
}

}

PixelTip regularTipAt(QPointF pen, int width) {
    const QPointF centre = width % 2 == 0 ? QPointF(std::floor(pen.x() + kToMiddle), std::floor(pen.y() + kToMiddle))
                                          : QPointF(std::floor(pen.x()) + kToMiddle, std::floor(pen.y()) + kToMiddle);
    return {centre, width / 2.0, width};
}

PixelTip exactTipAt(QPointF pen, double width) {
    if (width < kOnePixelUnder)
        return regularTipAt(pen, 1);
    return {pen + QPointF(kRimLean, kRimLean), width / 2.0 + kRimSpare, 0};
}

bool isSpacedOut(const PixelTip& tip, double finest) {
    return tip.radius > kCloseRadius && spacingOf(tip.radius) >= kLeastStepsApart * finest;
}

bool PixelLine::turnTo(QPointF way, const std::optional<PixelTip>& tip) {
    const double before = maths::hypot(m_way.x(), m_way.y()), now = maths::hypot(way.x(), way.y());
    const bool isCorner =
        tip && before >= kCornerRun && now >= kCornerRun && QPointF::dotProduct(m_way, way) <= kCornerCosine * before * now;
    if (isCorner)
        m_corner = pixelOf(tip->centre);
    m_way = way;
    return isCorner;
}

bool PixelLine::isDue(const PixelTip& tip, double finest) const {
    return !m_reached || !isSpacedOut(tip, finest) || longerSideOf(tip.centre - m_reached->centre) > spacingOf(tip.radius) - finest;
}

void PixelLine::reach(const PixelTip& tip, std::vector<PixelTip>& placed) {
    fillUpTo(tip, placed);
    step(tip, placed);
}

// Where the longer way turns between two samples, the line ends, or a fine line widens at once, a pixel can be passed by: the line goes
// on through the ones between, a pixel wide where the next tip is at the pen's exact place.
void PixelLine::fillUpTo(const PixelTip& tip, std::vector<PixelTip>& placed) {
    if (!m_reached)
        return;
    const QPointF from = m_reached->centre, way = tip.centre - from;
    const double apart = isSpacedOut(tip, 1.0) ? spacingOf(tip.radius) : 1.0;
    const int steps = static_cast<int>(std::ceil((longerSideOf(way) - kGapSpare) / apart));
    for (int i = 1; i < steps; ++i)
        step(regularTipAt(from + way * (static_cast<double>(i) / steps), std::max(tip.width, 1)), placed);
}

void PixelLine::step(const PixelTip& tip, std::vector<PixelTip>& placed) {
    if (!tip.isRegular()) {
        stop(placed);
        placed.push_back(tip);
        m_reached = tip;
        return;
    }
    m_reached = tip;
    const QPoint pixel = pixelOf(tip.centre);
    if (m_held && pixelOf(m_held->centre) == pixel)
        return;
    if (m_held && !isLeftOut(pixel)) {
        placed.push_back(*m_held);
        m_laid = pixelOf(m_held->centre);
    }
    m_held = tip;
}

// Whether the held tip goes, now that the line steps on to `next`: that one touches the one before it, or is it again.
bool PixelLine::isLeftOut(QPoint next) const {
    if (!m_laid || m_corner == pixelOf(m_held->centre))
        return false;
    const QPoint apart = next - *m_laid;
    return std::max(std::abs(apart.x()), std::abs(apart.y())) <= 1;
}

void PixelLine::stop(std::vector<PixelTip>& placed) {
    if (m_held)
        placed.push_back(*m_held);
    m_held.reset();
    m_laid.reset();
    m_reached.reset();
}

}
