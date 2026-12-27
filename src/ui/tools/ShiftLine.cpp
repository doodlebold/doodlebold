#include "ui/tools/ShiftLine.h"

#include "core/paint/QuickShape.h"

#include <QPainter>

#include <algorithm>
#include <cmath>

namespace doodlebold {

namespace {

// Everything here is in screen pixels at any UI size, as the canvas is.
constexpr double kLeastRingRadius = 1.5;  // px: a finer brush's ring would close to a dot
constexpr double kPenWidth = 1.0;         // px: the ring's two circles and the line's strokes
// px: the dark circle lies this far outside the brush's edge and the light one this far inside, so the two touch along the edge and
// one of them shows on any picture.
constexpr double kBesideEdge = kPenWidth / 2.0;
constexpr int kDarkAlpha = 160;   // of 255: the ring's dark circle
constexpr int kLightAlpha = 200;  // and its light one
constexpr int kMiddleAlpha = 220;  // of 255: the Shift line's middle, darker than its edges so it reads as the line (the approved mock)

QPen darkPen(int alpha = kDarkAlpha) {
    return QPen(QColor(0, 0, 0, alpha), kPenWidth, Qt::SolidLine, Qt::FlatCap);
}

QPen lightPen() {
    return QPen(QColor(255, 255, 255, kLightAlpha), kPenWidth, Qt::SolidLine, Qt::FlatCap);
}

}

double brushRingRadius(const BrushSettings& settings, double zoom) {
    return std::max(kLeastRingRadius, settings.clamped().sizePx() * zoom / 2.0);
}

void paintBrushRing(QPainter& painter, const QPointF& at, double radius) {
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(darkPen());
    painter.drawEllipse(at, radius + kBesideEdge, radius + kBesideEdge);
    painter.setPen(lightPen());
    painter.drawEllipse(at, radius - kBesideEdge, radius - kBesideEdge);
}

void paintShiftLinePreview(QPainter& painter, const QLineF& line, double ringRadius) {
    const double length = line.length();
    if (length < kPenWidth)
        return;  // on the last point itself: the ring alone, with no way to draw a line
    const QPointF along = (line.p2() - line.p1()) / length;
    const QPointF across(-along.y(), along.x());
    const auto stroke = [&](const QPen& pen, double aside, double shortBy) {
        painter.setPen(pen);
        painter.drawLine(line.p1() + across * aside, line.p2() + across * aside - along * shortBy);
    };
    painter.setRenderHint(QPainter::Antialiasing);
    for (const double side : {-1.0, 1.0}) {
        stroke(lightPen(), side * (ringRadius - kBesideEdge), 0.0);
        stroke(darkPen(), side * (ringRadius + kBesideEdge), 0.0);
    }
    if (length <= ringRadius)
        return;
    stroke(lightPen(), -kBesideEdge, ringRadius);
    stroke(darkPen(kMiddleAlpha), kBesideEdge, ringRadius);
}

std::vector<InputSample> shiftLineSamples(const QPointF& from, const QPointF& to) {
    InputSample sample;
    sample.pos = from;
    sample.kind = PointerKind::Mouse;
    std::vector<InputSample> samples{sample};
    const int steps = std::clamp(static_cast<int>(QLineF(from, to).length() / kStraightSampleSpacing), 1, kMostLineSamples);
    for (int i = 1; i <= steps; ++i) {
        sample.pos = i == steps ? to : from + (to - from) * (static_cast<double>(i) / steps);
        samples.push_back(sample);
    }
    return samples;
}

}
