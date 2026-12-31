#pragma once

#include <QPoint>
#include <QPointF>

#include <optional>
#include <vector>

namespace doodlebold {

// px: a pen that stays this near where it landed leaves a dot, for the smoothing (StrokeSmoother::Ends::dotReach) and the walk alike. More
// than a hand drifts as it holds still, and less than it moves to draw.
inline constexpr double kDotReach = 1.5;

// One of the Pixel Pen's tips: the pixels whose middles are within `radius` of `centre`, and the pixel the centre is in.
struct PixelTip {
    QPointF centre;
    double radius = 0.5;
    int width = 1;  // px, whole: the regular tip of that width. 0 for a tip at the pen's exact place

    bool isRegular() const { return width > 0; }
};

// The regular tip this many whole pixels wide, the same pixels wherever in a pixel the pen is: on the middle of the pixel under the pen,
// or, an even width, on the pixel corner nearest the pen.
PixelTip regularTipAt(QPointF pen, int width);
// The tip a pen lays whose width follows pressure: `width` px across, at the pen's exact place, or one pixel where it's thin.
PixelTip exactTipAt(QPointF pen, double width);
// Whether this tip is wide enough to lie further than `finest` px from the next.
bool isSpacedOut(const PixelTip& tip, double finest);

// The line the Pixel Pen's tips make. A line of regular tips goes corner to corner, each step on the pixel nearest the pen: the newest
// tip is held back until the next one is known, and left out where the two either side of it touch. So the line never doubles a step,
// but keeps the pixel of a corner that was drawn. A tip at the pen's exact place is laid as it comes.
class PixelLine {
public:
    void begin() { *this = PixelLine(); }
    // The pen went from the last place `way` further, straight, starting at `tip`: a sharp turn there is a corner to keep. Says whether
    // it is one.
    bool turnTo(QPointF way, const std::optional<PixelTip>& tip);
    // Whether the line is far enough from its last tip for this one, which can lie `finest` px along the longer way from it at the
    // nearest: always, but for wide tips, which lie further apart.
    bool isDue(const PixelTip& tip, double finest) const;
    // The line reaches `tip`. What it lays goes onto `placed`.
    void reach(const PixelTip& tip, std::vector<PixelTip>& placed);
    // The line ends, or breaks off where the pen lays nothing: what's held back is laid.
    void stop(std::vector<PixelTip>& placed);

private:
    void fillUpTo(const PixelTip& tip, std::vector<PixelTip>& placed);
    void step(const PixelTip& tip, std::vector<PixelTip>& placed);
    bool isLeftOut(QPoint next) const;

    std::optional<PixelTip> m_reached;  // the last tip the line reached
    std::optional<PixelTip> m_held;  // the newest regular tip, not laid yet
    std::optional<QPoint> m_laid;  // the pixel of the regular tip laid before it
    std::optional<QPoint> m_corner;  // the pixel of the last corner drawn
    QPointF m_way;  // px: how far and which way the pen last went
};

}
