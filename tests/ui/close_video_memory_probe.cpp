// What memory a canvas with a video keeps after it is closed without saving, in the app's own window: Add Video on a new canvas,
// then the canvas closed and its changes discarded. Not a test: run by hand, offscreen, with HOME pointing somewhere new so it
// touches nothing of the painter's, and FFmpeg on the PATH:
//   QT_QPA_PLATFORM=offscreen HOME=<empty dir> doodlebold_close_video_memory_probe <video file | --no-video> [<rounds>]
// It prints what the process holds (its resident memory) and the frame store's counts before the video, after it, after closing,
// and after the C library is asked to give back what it keeps of freed memory; with rounds, again on a new canvas each time, to tell
// what one canvas leaves from what the first use of the window leaves once.
#include "core/animation/FrameStore.h"
#include "core/document/Document.h"
#include "core/ffmpeg/Ffmpeg.h"
#include "core/paint/StrokeMemory.h"
#include "core/util/AppIdentity.h"
#include "ui/CanvasView.h"
#include "ui/DocumentTabs.h"
#include "ui/MainWindow.h"
#include "ui/animation/AnimationController.h"

#include <QAbstractButton>
#include <QApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QMessageBox>
#include <QPointer>
#include <QStandardPaths>
#include <QTimer>

#include <algorithm>
#include <cstdio>
#ifdef __GLIBC__
#include <malloc.h>
#endif
#include <cstdlib>

using namespace doodlebold;

namespace {

// How often the probe looks for a dialog to answer, ms.
constexpr int kAnswerEveryMs = 50;
// The time given after each step for the work it started in the background (packing, previews, the deletions) to end, ms.
constexpr int kSettleMs = 3000;

void runFor(int ms) {
    QEventLoop loop;
    QTimer::singleShot(ms, Qt::PreciseTimer, &loop, &QEventLoop::quit);
    loop.exec();
}

void report(const char* when) {
    std::printf("%-22s held %6lld MB", when, (long long)(stroke_memory::heldBytes() >> 20));
#ifdef __GLIBC__
    const struct mallinfo2 m = mallinfo2();  // the C library's own count: what is allocated, and what it keeps freed
    std::printf(", malloc in use %5zu MB, kept free %5zu MB", (m.uordblks + m.hblkhd) >> 20, m.fordblks >> 20);
#endif
    if (const std::shared_ptr<FrameStore> store = FrameStore::shared()) {
        store->waitForWork();
        std::printf("   store: whole %5lld MB, packed %5lld MB, disk %5lld MB, previews %4lld MB", (long long)(store->wholeBytes() >> 20),
                    (long long)(store->packedBytes() >> 20), (long long)(store->diskBytes() >> 20),
                    (long long)(store->previewBytes() >> 20));
    }
    std::printf("\n");
    std::fflush(stdout);
}

}

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QStandardPaths::setTestModeEnabled(true);
    if (argc < 2)
        return std::fprintf(stderr, "usage: %s <video file>\n", argv[0]), 2;
    const QString file = QString::fromLocal8Bit(argv[1]);
    const int rounds = argc > 2 ? std::max(1, std::atoi(argv[2])) : 1;
    // FFmpeg from the PATH, said yes to as the question at its first use would be (TimelapseController::approvePathProgram).
    app_identity::settings().setValue(QStringLiteral("ffmpeg/approvedOnPath"), FfmpegLocator::onPath());
    MainWindow window;
    window.resize(1400, 900);
    window.show();
    window.newDocument();
    runFor(kSettleMs);
    stroke_memory::giveBackFreed();  // so the start is measured as the end is
    report("before the video");

    // Add Video's dialog is answered with its own choices, and Close Canvas's question with Discard.
    QTimer answer;
    QObject::connect(&answer, &QTimer::timeout, [&] {
        QWidget* modal = QApplication::activeModalWidget();
        if (!modal)
            return;
        if (auto* box = qobject_cast<QMessageBox*>(modal)) {
            if (QAbstractButton* discard = box->button(QMessageBox::Discard))
                discard->click();
            return;
        }
        if (auto* add = modal->findChild<QAbstractButton*>(QStringLiteral("addVideoButton")); add && add->isEnabled())
            add->click();
    });
    answer.start(kAnswerEveryMs);
    for (int round = 0; round < rounds; ++round) {
        if (round > 0) {
            window.newDocument();
            runFor(kSettleMs);
        }
        QPointer<Document> doc = window.tabs()->currentDocument();
        if (file != QLatin1String("--no-video") && !window.animation()->addVideoFile(doc, file))
            return std::fprintf(stderr, "the video wasn't added\n"), 2;
        runFor(kSettleMs);
        report("after the video");

        window.tabs()->requestCloseTab(window.tabs()->indexOf(window.tabs()->currentCanvas()));
        runFor(kSettleMs);
        report(doc ? "after closing (alive)" : "after closing");

        QElapsedTimer giving;
        giving.start();
        stroke_memory::giveBackFreed();
        const qint64 givingMs = giving.elapsed();
        runFor(kSettleMs);
        report("after giving back");
        std::printf("giving back took %lld ms\n", (long long)givingMs);
        std::fflush(stdout);
    }
    std::_Exit(0);
}
