// Memory and speed of a long 1080p animation with and without the frame store (FrameStore): what the process holds once the
// frames are made, the store's tiers, and how long a step to each frame takes, played through once from the first.
//
//   doodlebold_frame_store_bench <drawn|video> <frames> [<budget MB>]
//
// Without a budget, no store: every frame stays in memory, as before the store. Drawn frames are line art on a quarter of the
// tiles (painted values, never 8-bit); video frames are pictures over every tile (8-bit values), as Add Video makes them.

#include "core/animation/FrameStore.h"
#include "core/document/Document.h"
#include "core/paint/StrokeMemory.h"

#include <QCoreApplication>
#include <QTemporaryDir>

#include <chrono>
#include <cstdio>
#include <optional>
#include <random>

using namespace doodlebold;

namespace {

constexpr QSize kCanvas(1920, 1080);
constexpr int kDrawnTileStep = 4;  // a drawn frame covers one tile in this many, as line art does
constexpr double kBytesPerMB = 1024.0 * 1024.0;

// Each frame's own tiles: a picture from noise, or painted values on a quarter of the tiles.
TiledImage frameImage(bool video, unsigned seed) {
    TiledImage out(kCanvas);
    std::mt19937 random(seed);
    if (video) {
        QImage image(kCanvas, QImage::Format_RGBA8888_Premultiplied);
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x)
                image.setPixelColor(x, y, QColor((x + int(random() % 24)) % 256, (y + int(seed)) % 256, int(random() % 64)));
        out.writeImage(image, QPoint(0, 0));
        return out;
    }
    for (int ty = 0; ty < out.tilesY(); ++ty)
        for (int tx = (ty + int(seed)) % kDrawnTileStep; tx < out.tilesX(); tx += kDrawnTileStep)
            for (Channel& v : out.writableTile(tx, ty)->px)
                v = Channel(random() & 0xffffU);
    return out;
}

void setPixels(Document& doc, TiledImage pixels) {
    TiledImage* target = doc.paintTarget(doc.currentLayerId()).value();
    TileMap before = target->tiles();
    *target = std::move(pixels);
    doc.commitPixelEdit(doc.currentLayerId(), before, QStringLiteral("Frame"));
}

double heldMB() {
    stroke_memory::giveBackFreed();
    return double(stroke_memory::heldBytes()) / kBytesPerMB;
}

}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    if (argc < 3) {
        std::fprintf(stderr, "usage: %s <drawn|video> <frames> [<budget MB>]\n", argv[0]);
        return 2;
    }
    const bool video = QString::fromLocal8Bit(argv[1]) == QStringLiteral("video");
    const int frames = QString::fromLocal8Bit(argv[2]).toInt();
    std::optional<int> budgetMB;
    if (argc > 3)
        budgetMB = QString::fromLocal8Bit(argv[3]).toInt();
    QTemporaryDir folder;
    std::shared_ptr<FrameStore> store;
    if (budgetMB) {
        store = std::make_shared<FrameStore>(folder.path());
        store->setBudget(std::int64_t(*budgetMB) << 20);
        FrameStore::setShared(store);
    }
    Document::setUndoSteps(1);  // the undo history out of the way: what is measured is the frames
    const double atStart = heldMB();
    using Clock = std::chrono::steady_clock;
    const auto made = Clock::now();
    {
        Document doc(kCanvas, Qt::white);
        for (int f = 0; f < frames; ++f) {
            if (f > 0)
                (void)doc.newFrame();
            setPixels(doc, frameImage(video, unsigned(f)));
        }
        (void)doc.goToFrame(0);
        if (store)
            store->waitForWork();
        const double makeS = std::chrono::duration<double>(Clock::now() - made).count();
        const double held = heldMB() - atStart;
        std::printf("%s, %d frames of 1920 x 1080, %s: made in %.1f s; the process holds %.0f MB more (%.2f MB a frame)\n",
                    video ? "video" : "drawn", frames, budgetMB ? qPrintable(QStringLiteral("store, budget %1 MB").arg(*budgetMB))
                                                                : "no store",
                    makeS, held, held / frames);
        int inMemory = 0;
        for (const AnimationFrame& f : doc.animation().track()->frames)
            inMemory += f.layers && f.layers->inMemory();
        std::printf("  frames whose layers are in memory: %d of %d\n", inMemory, frames);
        if (store)
            std::printf("  store: %.0f MB whole, %.0f MB packed in RAM, %.0f MB on disk\n", double(store->wholeBytes()) / kBytesPerMB,
                        double(store->packedBytes()) / kBytesPerMB, double(store->diskBytes()) / kBytesPerMB);
        double worstMs = 0.0;
        const auto played = Clock::now();
        for (int f = 1; f < frames; ++f) {
            const auto step = Clock::now();
            (void)doc.goToFrame(f);
            worstMs = std::max(worstMs, std::chrono::duration<double, std::milli>(Clock::now() - step).count());
        }
        const double playedMs = std::chrono::duration<double, std::milli>(Clock::now() - played).count();
        std::printf("  played through: %.2f ms a step, %.2f ms at worst; then the process holds %.0f MB more\n",
                    playedMs / std::max(1, frames - 1), worstMs, heldMB() - atStart);
    }
    FrameStore::setShared(nullptr);
    return 0;
}
