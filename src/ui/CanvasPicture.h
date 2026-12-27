#pragma once

#include <QImage>
#include <QRect>
#include <QSize>

namespace doodlebold {

class Document;

// A small picture of the canvas as it shows, at most `side` pixels across in its shape, each pixel the average of the canvas area it
// stands for: a tab's icon, and a recovery copy's picture. Made from the picture the projection keeps reduced by 2^level and brings
// up to date a changed tile at a time, at the most reduced level that still has kSamplesPerTabPixel pixels for each of a tab icon's,
// so it costs what changed and a picture of at most about 1000 px, not the canvas's size: scaling the whole picture took 32 ms on
// the main thread at 15000 px. A canvas too small for any level is scaled whole. A tab's icon keeps the size, and within 2 levels
// the look, the whole picture scaled down gives it. Main thread only, as the projection is; null for a canvas too thin to show.
QImage canvasPicture(Document* doc, int side);
// The most reduced level the projection keeps whose picture of the canvas still has `samples` pixels, along its longer
// side, for each of a picture's `side` across; 0 for a canvas too small for any. Half size at most while layer styles show, as the
// canvas itself (CanvasView::reducedLevel): below it they look otherwise, and a change to one is redrawn too close round the paint.
int canvasPictureLevel(const Document& doc, int side, int samples);
// Pixels `part` of a picture of the canvas `size` across, averaged as canvasPicture() averages, from the picture the projection keeps
// reduced by 2^level (at 0, a picture of its own, a pixel a canvas pixel), brought up to date behind the part only: what a part costs
// follows its size, not the canvas's.
QImage canvasPicturePart(Document* doc, const QSize& size, int level, const QRect& part);
}
