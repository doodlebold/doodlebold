#pragma once

#include "core/brush/BrushSettings.h"
#include "core/input/InputSample.h"

#include <QLineF>
#include <QPointF>

#include <vector>

class QPainter;

namespace doodlebold {

// The ring round the pointer, as wide as the brush paints: its radius in screen pixels at `zoom`, and the ring itself.
double brushRingRadius(const BrushSettings& settings, double zoom);
void paintBrushRing(QPainter& painter, const QPointF& at, double radius);

// The line a held Shift shows before it's painted: thin, from the last stroke's end (line.p1) to the ring round the pointer (line.p2),
// with an edge either side as far out as the ring.
void paintShiftLinePreview(QPainter& painter, const QLineF& line, double ringRadius);

// The straight stroke a tap or click with Shift paints, at full pressure all along whatever pressed: a mouse's samples, which no tool
// tapers or thins by pressure.
std::vector<InputSample> shiftLineSamples(const QPointF& from, const QPointF& to);

}
