// What a drag of a layer's opacity costs the processor, in the app's own window: the Layers panel's Opacity bar dragged back and
// forth for a few seconds on a 1920 × 1080 frame of a long animation (drawn frames over a video's pictures), and then left alone
// while the previews catch up. Not a test: run by hand, offscreen, with HOME pointing somewhere new so it touches nothing of the
// painter's:
//   QT_QPA_PLATFORM=offscreen HOME=<empty dir> doodlebold_opacity_drag_bench [<drag seconds>] [--no-panels] [--no-store]
// --no-panels hides the timeline and the Navigator; --no-store keeps every frame whole, with no frame store to pack them or make
// their previews: what is left is the canvas's own work.
// It prints the processor time of every thread (user and system) during the drag and during the settling after it, and how many
// timeline thumbnails and navigator refreshes were made in each.
#include "core/animation/FrameStore.h"
#include "core/document/Document.h"
#include "core/raster/TiledImage.h"
#include "ui/CanvasView.h"
#include "ui/DocumentTabs.h"
#include "ui/MainWindow.h"
#include "ui/ValueBar.h"
#include "ui/animation/AnimationController.h"
#include "ui/animation/FrameStrip.h"
#include "ui/animation/TimelinePanel.h"
#include "ui/panels/LayerPanel.h"
#include "ui/panels/NavigatorPanel.h"
#include "platform/Platform.h"

#include <QAction>
#include <QApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QMouseEvent>
#include <QPainter>
#include <QStandardPaths>
#include <QTimer>

#include <sys/resource.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace doodlebold;

namespace {

// The canvas the owner saw it on: 1080p.
constexpr QSize kCanvas{1920, 1080};
// A long animation: this many drawn frames, over a video track of this many pictures.
constexpr int kDrawnFrames = 120;
constexpr int kVideoPictures = 60;
// The frame dragged on: one the timeline shows at its starting zoom, so its thumbnail is on screen.
constexpr int kDraggedFrame = 8;
// A mouse's moves while dragging come about this often (125 Hz, a common mouse's rate).
constexpr int kMoveEveryMs = 8;
// The handle goes from one end of the bar to the other and back in this time.
constexpr int kSweepMs = 1000;
constexpr int kDefaultDragSeconds = 5;
// Where along the bar the handle is let go: half way, away from where it started, so the frame's thumbnail must be made again.
constexpr double kReleaseAt = 0.5;
// How long the bench waits after the drag for the previews to be made: well past any wait for quiet.
constexpr int kSettleMs = 2000;
// The time the window is given to lay itself out and make the first thumbnails before anything is measured.
constexpr int kStartSettleMs = 3000;

qint64 cpuMicroseconds() {
    rusage u{};
    getrusage(RUSAGE_SELF, &u);
    return qint64(u.ru_utime.tv_sec + u.ru_stime.tv_sec) * 1000000 + u.ru_utime.tv_usec + u.ru_stime.tv_usec;
}

// An event loop that sleeps while there is nothing to do, so the bench itself takes no processor time.
void runFor(int ms) {
    QEventLoop loop;
    QTimer::singleShot(ms, Qt::PreciseTimer, &loop, &QEventLoop::quit);
    loop.exec();
}

QImage spot(int frame) {
    QImage image(kCanvas, QImage::Format_RGBA8888_Premultiplied);
    image.fill(Qt::transparent);
    QPainter p(&image);
    p.setRenderHint(QPainter::Antialiasing);
    p.setBrush(QColor::fromHsv((frame * 7) % 360, 200, 220));
    p.setPen(Qt::NoPen);
    p.drawEllipse(QPointF(300 + frame * 10, 540), 260, 260);
    return image;
}

QImage videoPicture(int i) {
    QImage image(kCanvas, QImage::Format_RGBA8888_Premultiplied);
    for (int y = 0; y < image.height(); ++y) {
        auto* row = reinterpret_cast<quint32*>(image.scanLine(y));
        for (int x = 0; x < image.width(); ++x)
            row[x] = 0xff000000u | quint32(((x + i * 9) & 0xff) << 16) | quint32(((y * 3 + x) & 0xff) << 8) | quint32((x ^ y) & 0xff);
    }
    return image;
}

}

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QStandardPaths::setTestModeEnabled(true);
    const int dragSeconds = argc > 1 ? std::atoi(argv[1]) : kDefaultDragSeconds;
    bool panels = true, store = true;
    for (int i = 2; i < argc; ++i) {
        panels = panels && std::strcmp(argv[i], "--no-panels") != 0;
        store = store && std::strcmp(argv[i], "--no-store") != 0;
    }
    MainWindow window;
    window.resize(1400, 900);
    window.show();
    runFor(500);

    if (!store)
        FrameStore::setShared(nullptr);
    auto* doc = new Document(kCanvas, Qt::white);
    window.tabs()->addDocument(doc);
    animation_ops::PictureTrack video;
    video.name = video.pictureName = QStringLiteral("video");
    video.pictures = kVideoPictures;
    if (!doc->addPictureTrack(video, videoPicture))
        return std::fprintf(stderr, "no video track\n"), 2;
    if (!doc->addTrack())
        return std::fprintf(stderr, "no drawing track\n"), 2;
    for (int f = 0; f < kDrawnFrames; ++f) {
        if (f > 0 && !doc->newFrame())
            return std::fprintf(stderr, "no frame %d\n", f), 2;
        TiledImage pixels(kCanvas);
        pixels.writeImage(spot(f), QPoint(0, 0));
        if (!doc->addImageLayer(pixels, QStringLiteral("spot")))
            return std::fprintf(stderr, "no layer on frame %d\n", f), 2;
    }
    if (!doc->goToFrame(kDraggedFrame))
        return std::fprintf(stderr, "can't go to frame %d\n", kDraggedFrame), 2;
    if (QAction* timeline = window.command(QStringLiteral("canvas.showTimeline")); timeline && timeline->isChecked() != panels)
        timeline->trigger();
    NavigatorPanel* navigator = window.findChild<NavigatorPanel*>();
    if (!panels && navigator)
        navigator->hide();
    FrameStrip* strip = window.animation()->panel()->strip();
    int thumbnails = 0;
    QObject::connect(strip, &FrameStrip::thumbnailsChanged, [&] { ++thumbnails; });
    runFor(kStartSettleMs);
    std::printf("timeline %s, %d thumbnails made before the drag\n", strip->isVisible() ? "shown" : "hidden", thumbnails);
    thumbnails = 0;

    auto* layers = window.findChild<LayerPanel*>();
    auto* bar = layers ? layers->findChild<ValueBar*>(QStringLiteral("opacityBar")) : nullptr;
    if (!bar || !bar->isVisible() || !bar->isEnabled())
        return std::fprintf(stderr, "no Opacity bar to drag\n"), 2;
    const auto navigatorRefreshes = [&] { return navigator ? navigator->previewPartialUpdates() + navigator->previewRebuilds() : 0; };

    const auto send = [&](QEvent::Type type, double along) {
        const QPointF at(1 + along * (bar->width() - 3), bar->height() / 2.0);
        QMouseEvent e(type, at, bar->mapToGlobal(at), Qt::LeftButton, type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton,
                      Qt::NoModifier);
        QCoreApplication::sendEvent(bar, &e);
    };
    const int navigatorBefore = navigatorRefreshes();
    QElapsedTimer drag;
    drag.start();
    const qint64 cpuAtStart = cpuMicroseconds();
    send(QEvent::MouseButtonPress, 1.0);
    QTimer moves;
    moves.setTimerType(Qt::PreciseTimer);
    QObject::connect(&moves, &QTimer::timeout, [&] {
        const double phase = std::fmod(double(drag.elapsed()) / kSweepMs, 1.0);
        send(QEvent::MouseMove, std::abs(1.0 - 2.0 * phase));
    });
    moves.start(kMoveEveryMs);
    runFor(dragSeconds * 1000);
    moves.stop();
    send(QEvent::MouseMove, kReleaseAt);
    send(QEvent::MouseButtonRelease, kReleaseAt);
    const qint64 dragWall = drag.elapsed();
    const qint64 cpuAtRelease = cpuMicroseconds();
    const int thumbnailsInDrag = thumbnails;
    const int navigatorInDrag = navigatorRefreshes() - navigatorBefore;
    runFor(kSettleMs);
    const qint64 cpuAtEnd = cpuMicroseconds();

    std::printf("drag %lld ms: cpu %.0f ms (%.0f %% of a core), thumbnails %d, navigator refreshes %d\n", (long long)dragWall,
                double(cpuAtRelease - cpuAtStart) / 1000.0, 100.0 * double(cpuAtRelease - cpuAtStart) / 1000.0 / double(dragWall),
                thumbnailsInDrag, navigatorInDrag);
    std::printf("settle %d ms: cpu %.0f ms, thumbnails %d, navigator refreshes %d\n", kSettleMs, double(cpuAtEnd - cpuAtRelease) / 1000.0,
                thumbnails - thumbnailsInDrag, navigatorRefreshes() - navigatorBefore - navigatorInDrag);
    if (const std::shared_ptr<FrameStore> shared = FrameStore::shared())
        std::printf("store: whole %lld MB, packed %lld MB, disk %lld MB, previews %lld MB\n", (long long)(shared->wholeBytes() >> 20),
                    (long long)(shared->packedBytes() >> 20), (long long)(shared->diskBytes() >> 20),
                    (long long)(shared->previewBytes() >> 20));
    std::printf("total cpu %.0f ms, opacity now %d\n", double(cpuAtEnd - cpuAtStart) / 1000.0, int(std::lround(bar->value())));
    std::fflush(stdout);
    std::_Exit(0);  // the measuring is done; the window's teardown isn't measured
}
