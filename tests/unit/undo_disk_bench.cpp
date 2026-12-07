// How fast undo steps go to disk and come back (UndoDisk), on real stroke tiles. Not a test: run by hand, alone.
//
//   doodlebold_undo_disk_bench <folder>
//
// It prints how fast the tiles of a few large strokes are packed and unpacked (MB/s of pixels) and what share of their size they
// pack to; then, on an 8000 × 8000 canvas covered with those tiles, how long a step changing every tile (as an effect over the
// whole layer does) takes to be written, and to be undone and redone from disk. The undo files go in a run folder under <folder>,
// which should be on the disk the program would use, not one in RAM such as /tmp often is. Last, it paints large strokes one after
// another as fast as the engine goes, with Disk only, and prints how far the writer falls behind.

#include "core/document/Document.h"
#include "core/document/UndoDisk.h"
#include "core/document/UndoTileCodec.h"
#include "core/paint/StrokeController.h"

#include <QCoreApplication>
#include <QElapsedTimer>

#include <algorithm>
#include <cstdio>
#include <vector>

using namespace doodlebold;

namespace {

constexpr int kStrokeCanvas = 3000;  // px a side: a canvas large brushes are painted on
constexpr int kStrokeSize = 3000;    // the brushes' size, in tenths of a pixel: 300 px
constexpr int kStrokes = 6;
constexpr double kBytesPerMB = 1024.0 * 1024.0;
constexpr double kMsPerSecond = 1000.0;
constexpr int kLargeCanvas = 8000;   // px a side
constexpr Channel kFillValue = 40000;  // what the whole-canvas step leaves in every channel
constexpr int kFastStrokes = 6;

InputSample at(double x, double y, double pressure) {
    InputSample s;
    s.pos = QPointF(x, y);
    s.pressure = pressure;
    return s;
}

// Strokes of the Brush and the Marker across the canvas, each in its own colour and over the ones before.
void paintStrokes(Document& doc) {
    const ToolType tools[] = {ToolType::Brush, ToolType::Marker, ToolType::WaterColor};
    for (int i = 0; i < kStrokes; ++i) {
        StrokeController stroke(&doc);
        BrushSettings st = defaultSettings(tools[i % std::size(tools)]);
        st.size = kStrokeSize;
        const QColor colour = QColor::fromHsv((i * 67) % 360, 200, 120 + i * 20);
        const double y = kStrokeCanvas * (i + 1) / double(kStrokes + 1);
        if (!stroke.begin(at(100, y, 0.3), colour, st))
            continue;
        for (int x = 100; x < kStrokeCanvas - 100; x += 20)
            stroke.add(at(x, y + (x % 400 - 200), 0.3 + 0.7 * x / kStrokeCanvas));
        stroke.finish();
    }
}

std::vector<TilePtr> strokeTiles() {
    Document doc(QSize(kStrokeCanvas, kStrokeCanvas), Qt::white);
    paintStrokes(doc);
    std::vector<TilePtr> tiles;
    for (const auto& [coord, tile] : doc.currentLayer()->pixels.tiles())
        if (tile)
            tiles.push_back(tile);
    return tiles;
}

void measurePacking(const std::vector<TilePtr>& strokes) {
    std::vector<const Tile*> tiles;
    for (const TilePtr& t : strokes)
        tiles.push_back(t.get());
    undo_codec::TilePacker packer;
    std::vector<std::vector<std::uint8_t>> packed;
    packed.reserve(tiles.size());
    QElapsedTimer timer;
    timer.start();
    for (const Tile* t : tiles)
        packed.push_back(packer.pack(*t));
    const double packMs = double(timer.nsecsElapsed()) / 1e6;
    std::size_t packedBytes = 0;
    for (const auto& p : packed)
        packedBytes += p.size();
    Tile back;
    timer.restart();
    bool same = true;
    for (std::size_t i = 0; i < tiles.size(); ++i)
        same = undo_codec::unpack(packed[i].data(), packed[i].size(), back) && back.px == tiles[i]->px && same;
    const double unpackMs = double(timer.nsecsElapsed()) / 1e6;
    const double mb = double(tiles.size() * sizeof(Tile)) / kBytesPerMB;
    std::printf("stroke tiles: %zu (%.1f MB)\n", tiles.size(), mb);
    std::printf("pack:   %.0f MB/s, to %.1f%% of their size\n", mb / packMs * kMsPerSecond,
                100.0 * double(packedBytes) / double(tiles.size() * sizeof(Tile)));
    std::printf("unpack: %.0f MB/s, %s\n", mb / unpackMs * kMsPerSecond, same ? "identical" : "DIFFERENT");
}

double msSince(const QElapsedTimer& timer) {
    return double(timer.nsecsElapsed()) / 1e6;
}

void measureLargeStep(const std::vector<TilePtr>& strokes, const QString& folder) {
    auto disk = std::make_shared<UndoDisk>(folder);
    if (!disk->isOpen()) {
        std::printf("no undo folder in %s\n", qPrintable(folder));
        return;
    }
    Document::setUndoDisk(disk);
    Document::setUndoPlace(AppOptions::UndoPlace::DiskOnly);
    {
        Document doc(QSize(kLargeCanvas, kLargeCanvas), Qt::white);
        const LayerId layer = doc.currentLayerId();
        TiledImage* pixels = doc.paintTarget(layer).value();
        std::size_t next = 0;
        for (int ty = 0; ty < pixels->tilesY(); ++ty)
            for (int tx = 0; tx < pixels->tilesX(); ++tx)
                pixels->setTile(tx, ty, std::make_shared<Tile>(*strokes[next++ % strokes.size()]));  // each a tile of its own
        const TileMap before = pixels->tiles();
        for (const auto& [coord, tile] : before)
            pixels->writableTile(coord.x, coord.y)->px.fill(kFillValue);
        doc.commitPixelEdit(layer, before, QStringLiteral("Whole canvas"));
        const double stepMB = double(before.size() * sizeof(Tile)) / kBytesPerMB;

        QElapsedTimer timer;
        timer.start();
        doc.commitPixelEdit(layer, {{TileCoord{0, 0}, pixels->tileShared(0, 0)}}, QStringLiteral("Small"));  // sends it to disk
        const double pushMs = msSince(timer);
        disk->waitForWrites();
        const double writeMs = msSince(timer);
        std::printf("whole-canvas step: %zu tiles before it (%.0f MB), its file %.0f MB\n", before.size(), stepMB,
                    double(disk->bytesOnDisk()) / kBytesPerMB);
        std::printf("  sent to disk in %.1f ms on the painting thread; written in %.0f ms (%.0f MB/s)\n", pushMs, writeMs,
                    stepMB / writeMs * kMsPerSecond);
        (void)doc.undo();  // the small step, in RAM
        timer.restart();
        const bool undone = bool(doc.undo());
        const double undoMs = msSince(timer);
        const bool same = doc.currentLayer()->pixels.tile(1, 1)->px == strokes[(pixels->tilesX() + 1) % strokes.size()]->px;
        timer.restart();
        const bool redone = bool(doc.redo());
        const double redoMs = msSince(timer);
        std::printf("  undo from disk %.0f ms (%s, %s); redo %.0f ms (%s)\n", undoMs, undone ? "done" : "REFUSED",
                    same ? "pixels as before" : "PIXELS DIFFER", redoMs, redone ? "done" : "REFUSED");
    }
    Document::setUndoDisk(nullptr);
    Document::setUndoPlace(AppOptions::UndoPlace::RamOnly);
}

// Each stroke as soon as the last ends: faster than a hand paints them.
void measureFastStrokes(const QString& folder) {
    auto disk = std::make_shared<UndoDisk>(folder);
    Document::setUndoDisk(disk);
    Document::setUndoPlace(AppOptions::UndoPlace::DiskOnly);
    {
        Document doc(QSize(kStrokeCanvas, kStrokeCanvas), Qt::white);
        QElapsedTimer timer;
        timer.start();
        std::int64_t mostWaiting = 0;
        for (int i = 0; i < kFastStrokes; ++i) {
            paintStrokes(doc);
            mostWaiting = std::max(mostWaiting, disk->bytesWaiting());
        }
        const double paintMs = msSince(timer);
        disk->waitForWrites();
        const double allMs = msSince(timer);
        int undone = 0;
        while (doc.undoStack()->canUndo() && doc.undo())
            ++undone;
        std::printf("%d strokes of 300 px back to back: painted in %.0f ms, all written %.0f ms later; at most %.0f MB waiting; "
                    "files %.0f MB; %d of %d steps undone\n",
                    kFastStrokes * kStrokes, paintMs, allMs - paintMs, double(mostWaiting) / kBytesPerMB,
                    double(disk->bytesOnDisk()) / kBytesPerMB, undone, std::min(kFastStrokes * kStrokes, Document::undoSteps()));
    }
    Document::setUndoDisk(nullptr);
    Document::setUndoPlace(AppOptions::UndoPlace::RamOnly);
}

}

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);
    if (argc < 2) {
        std::printf("usage: doodlebold_undo_disk_bench <folder>\n");
        return 1;
    }
    const std::vector<TilePtr> strokes = strokeTiles();
    measurePacking(strokes);
    measureLargeStep(strokes, QString::fromLocal8Bit(argv[1]));
    measureFastStrokes(QString::fromLocal8Bit(argv[1]));
    return 0;
}
