// Times a whole stroke through the engine, laying paint and merging it, and says whether it keeps up with the pen. It stops
// short of the screen, which the app's own timer covers: DOODLEBOLD_TIMING_LOG. Exits with 1 if a tip it holds to the budget falls
// behind, which is how the tests use it, with --small-tips. Water Color and the Marker at 200 px, which mix and melt what's under
// every dab, are held to keeping up with the pen, since Water Color was slow there.
//
//   doodlebold_stroke_speed_bench <input log> [--small-tips] [--while-packing]
//
// --while-packing: a frame store packs frames the whole time the strokes paint, in the same process as the program would
// (FrameStore): 1080p pictures from a video taking turns with drawn frames, each packed before the next is made, under a
// budget small enough that frames are also let go of and written to disk.

#include "core/animation/FrameStore.h"
#include "core/brush/BrushSettings.h"
#include "core/stroke/EventBacklog.h"
#include "core/stroke/RebuiltStroke.h"
#include "core/stroke/StrokeRecording.h"
#include "core/util/StrokesPainting.h"

#include <QString>
#include <QDir>
#include <QTemporaryDir>

#include <algorithm>
#include <atomic>
#include <utility>
#include <chrono>
#include <cstdio>
#include <deque>
#include <optional>
#include <random>
#include <thread>
#include <vector>

using namespace doodlebold;

namespace {

constexpr double kBudgetMs = 3.0;     // for raster and composite per event, from the design report
constexpr double kHeldToBudget = 25.0;  // tips up to this radius have to meet the budget at every rate, px
constexpr double kLargeMixingRadius = 100.0;  // px: Size 200, where Water Color was slow

struct Run {
    std::vector<double> takesMs;
    EventBacklog backlog;
    bool fellBehind = false;
};

double percentile(std::vector<double> values, double share) {
    std::ranges::sort(values);
    return values[static_cast<std::size_t>(share * static_cast<double>(values.size() - 1))];
}

BrushSettings mixingOf(ToolType tool, double radius) {
    BrushSettings settings = defaultSettings(tool);
    settings.size = static_cast<int>(radius * 20.0);
    return settings;
}

BrushSettings brushOf(double radius, int sharpness) {
    BrushSettings settings = defaultSettings(ToolType::Brush);
    settings.size = static_cast<int>(radius * 20.0);
    settings.sharpness = sharpness;
    settings.minSize = 0;
    return settings;
}

// The packing load of --while-packing.
class PackingLoad {
public:
    PackingLoad() : m_store(std::make_shared<FrameStore>(m_folder.path())) {
        m_store->setBudget(kBudget);
        FrameStore::setShared(m_store);
        m_thread = std::thread([this] { run(); });
    }
    ~PackingLoad() {
        std::printf("frames packed while painting: %d (%.1f a second); store: %.0f MB whole, %.0f MB packed in RAM, %.0f MB on disk\n",
                    m_made.load(), m_made / std::chrono::duration<double>(std::chrono::steady_clock::now() - m_start).count(),
                    double(m_store->wholeBytes()) / kBytesPerMB, double(m_store->packedBytes()) / kBytesPerMB,
                    double(m_store->diskBytes()) / kBytesPerMB);
        m_stop = true;
        strokes_painting::wakeWaiting();
        m_thread.join();
        FrameStore::setShared(nullptr);
    }
    PackingLoad(const PackingLoad&) = delete;
    PackingLoad& operator=(const PackingLoad&) = delete;

private:
    static constexpr QSize kCanvas{1920, 1080};
    static constexpr std::int64_t kBudget = std::int64_t(256) << 20;  // bytes: some 16 video frames kept whole
    static constexpr std::size_t kKeptFrames = 64;  // handles alive at once: the oldest go, as frames deleted or undone past
    static constexpr int kDrawnTileStep = 4;        // a drawn frame covers one tile in this many, as line art does
    static constexpr double kBytesPerMB = 1024.0 * 1024.0;

    static TiledImage picture() {
        QImage image(kCanvas, QImage::Format_RGBA8888_Premultiplied);
        std::mt19937 random(1);
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x)
                image.setPixelColor(x, y, QColor((x + int(random() % 32)) % 256, (y + int(random() % 32)) % 256, int(random() % 256)));
        TiledImage out(kCanvas);
        out.writeImage(image, QPoint(0, 0));
        return out;
    }
    static TiledImage drawing() {
        TiledImage out(kCanvas);
        std::mt19937 random(2);
        for (int ty = 0; ty < out.tilesY(); ++ty)
            for (int tx = ty % kDrawnTileStep; tx < out.tilesX(); tx += kDrawnTileStep)
                for (Channel& v : out.writableTile(tx, ty)->px)
                    v = Channel(random() & 0xffffU);
        return out;
    }
    // Every tile a new one, so the store finds none of them packed already: a new picture or drawing each frame.
    static TiledImage fresh(const TiledImage& from, int frame) {
        TiledImage out(from.size());
        for (const auto& [coord, tile] : from.tiles()) {
            auto t = std::make_shared<Tile>(*tile);
            t->px[0] = fromUnorm8(frame % 256);  // an 8-bit value: a picture's tile stays an 8-bit one
            out.setTile(coord.x, coord.y, std::move(t));
        }
        return out;
    }
    void run() {
        const TiledImage sources[] = {picture(), drawing()};
        std::deque<FrameHandle> kept;
        m_start = std::chrono::steady_clock::now();
        for (int i = 0; !m_stop; ++i) {
            // Frames are made by edits, which never run during a stroke.
            strokes_painting::waitWhileAny([this] { return m_stop.load(); });
            LayerStack stack(kCanvas);
            LayerNode n = stack.makeRaster(QStringLiteral("frame"));
            n.pixels = fresh(sources[i % 2], i);
            FrameNodes nodes;
            nodes.push_back(std::move(n));
            kept.push_back(FrameLayers::make(std::move(nodes)));
            if (kept.size() > kKeptFrames)
                kept.pop_front();
            m_store->waitForWork();
            ++m_made;
        }
    }

    // In the folder the bench runs in, not the system's temporary folder, which may be in RAM (tmpfs).
    QTemporaryDir m_folder{QDir::currentPath() + QStringLiteral("/frame-store-XXXXXX")};
    std::shared_ptr<FrameStore> m_store;
    std::atomic<bool> m_stop{false};
    std::atomic<int> m_made{0};
    std::chrono::steady_clock::time_point m_start;
    std::thread m_thread;
};

// As the program marks a stroke (Document::setPainting), so background work gives way to it.
void paintStroke(const RecordedStroke& stroke, const BrushSettings& settings, double hz, Run& run) {
    strokes_painting::began();
    using Clock = std::chrono::steady_clock;
    TiledImage canvas(QSize(6000, 6000));
    canvas.fill(Qt::white);  // so the mixing tools have paint to pick up and melt
    RebuiltStroke painter;
    painter.begin(&canvas, Qt::black, settings, stroke.samples.front());
    const auto oneEventUs = static_cast<std::int64_t>(1e6 / hz);
    EventBacklog backlog;
    for (std::size_t i = 1; i < stroke.samples.size(); ++i) {
        const auto start = Clock::now();
        painter.add(stroke.samples[i]);
        const std::chrono::duration<double, std::milli> took = Clock::now() - start;
        run.takesMs.push_back(took.count());
        backlog.eventHandled(static_cast<std::int64_t>(i) * oneEventUs, static_cast<std::int64_t>(took.count() * 1000.0));
        run.fellBehind = run.fellBehind || backlog.fellBehind(oneEventUs);
    }
    painter.end();
    strokes_painting::ended();
}

Run timed(const std::vector<RecordedStroke>& strokes, const BrushSettings& settings, double hz) {
    Run run;
    for (const RecordedStroke& stroke : strokes)
        paintStroke(resampledTo(stroke, hz), settings, hz, run);
    return run;
}

bool printRun(const char* tool, double radius, int sharpness, double hz, const Run& run) {
    const double median = percentile(run.takesMs, 0.5);
    const double p99 = percentile(run.takesMs, 0.99);
    const double worst = percentile(run.takesMs, 1.0);
    const bool held = radius <= kHeldToBudget;
    const bool failed = (held && p99 > kBudgetMs) || ((held || radius == kLargeMixingRadius) && run.fellBehind);
    std::printf("%-11s %6.0f %6d %5.0f %9.3f %9.3f %9.3f %7s %s\n", tool, radius, sharpness, hz, median, p99, worst,
                run.fellBehind ? "behind" : "keeps up", failed ? "FAILED" : "");
    return !failed;
}

}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <input log> [--small-tips] [--while-packing]\n", argv[0]);
        return 2;
    }
    const auto given = [&](const char* option) {
        for (int i = 2; i < argc; ++i)
            if (QString::fromLocal8Bit(argv[i]) == QLatin1String(option))
                return true;
        return false;
    };
    const bool smallTipsOnly = given("--small-tips");
    std::optional<PackingLoad> packing;
    if (given("--while-packing"))
        packing.emplace();
    const std::vector<RecordedStroke> strokes = readRecording(QString::fromLocal8Bit(argv[1]));
    std::printf("%-11s %6s %6s %5s %9s %9s %9s\n", "tool", "radius", "sharp", "hz", "median ms", "99% ms", "worst ms");
    bool passed = true;
    for (const double radius : {5.0, 25.0, 100.0, 350.0}) {
        if (smallTipsOnly && radius > kHeldToBudget)
            continue;
        for (const int sharpness : {100, 0}) {
            for (const double hz : {60.0, 133.0, 300.0})
                passed = printRun("Brush", radius, sharpness, hz, timed(strokes, brushOf(radius, sharpness), hz)) && passed;
        }
    }
    for (const auto& [tool, name] : {std::pair{ToolType::WaterColor, "Water Color"}, std::pair{ToolType::Marker, "Marker"}}) {
        const BrushSettings settings = mixingOf(tool, kLargeMixingRadius);
        for (const double hz : {60.0, 133.0, 300.0})
            passed = printRun(name, kLargeMixingRadius, settings.sharpness, hz, timed(strokes, settings, hz)) && passed;
    }
    return passed ? 0 : 1;
}
