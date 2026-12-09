#pragma once

#include <QImage>

namespace doodlebold {

class Document;

// A small picture of the canvas as it shows, at most `side` pixels across in its shape, each pixel the average of the canvas area it
// stands for: a tab's icon, and a recovery copy's picture. Made from the picture the projection keeps reduced by 2^level and brings
// up to date a changed tile at a time, at the most reduced level that still has kSamplesPerTabPixel pixels for each of a tab icon's,
// so it costs what changed and a picture of at most about 1000 px, not the canvas's size: scaling the whole picture took 32 ms on
// the main thread at 15000 px. A canvas too small for any level is scaled whole. A tab's icon keeps the size, and within 2 levels
// the look, the whole picture scaled down gives it. Main thread only, as the projection is; null for a canvas too thin to show.
QImage canvasPicture(Document* doc, int side);
}
