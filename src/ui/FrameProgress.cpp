#include "ui/FrameProgress.h"

#include <QApplication>
#include <QLocale>
#include <QProgressDialog>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>

namespace doodlebold {

int everyFrameCount(const Animation& animation) {
    if (animation.tracks.empty())
        return 1;
    int frames = 0;
    for (const AnimationTrack& t : animation.tracks)
        if (t.hasFrames())
            frames += t.frameCount();
    return frames;
}

namespace {

QString progressText(const QString& doing, int done, int frames, FrameCancel cancel) {
    const QLocale locale;
    const QString count = cancel == FrameCancel::LeavesCanvas
                              ? QCoreApplication::translate("FrameProgress", "%1 of %2 frames. Cancel leaves the canvas as it was.")
                              : QCoreApplication::translate("FrameProgress", "%1 of %2 frames.");
    return doing.arg(locale.toString(frames)) + QLatin1Char('\n') + count.arg(locale.toString(done), locale.toString(frames));
}

}

EditResult<> withFrameProgress(QWidget* parent, const QString& title, const QString& doing, int frames,
                               const std::function<EditResult<>(const Document::FrameProgress&)>& edit, FrameCancel cancel) {
    const QString cancelText = cancel == FrameCancel::LeavesCanvas ? QCoreApplication::translate("FrameProgress", "Cancel") : QString();
    QProgressDialog progress(progressText(doing, 0, frames, cancel), cancelText, 0, 0, parent);
    progress.setObjectName(QStringLiteral("frameProgressDialog"));
    progress.setWindowTitle(title);
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(kProgressShowsAfterMs);
    progress.setAutoClose(false);
    progress.setAutoReset(false);
    // The edit counts the frames away from the playhead, which it goes through first; those at the playhead come last, with
    // the bar nearly full.
    const EditResult<> done = edit([&](int frame, int total) {
        const int shown = std::max(frames, total);
        progress.setLabelText(progressText(doing, frame, shown, cancel));
        progress.setMaximum(shown);
        progress.setValue(frame);  // window-modal: it handles events, so the bar paints and Cancel can be clicked
        return !progress.wasCanceled();
    });
    progress.reset();
    return done;
}

bool runUnderProgress(QWidget* parent, const QString& title, const QString& doing, int total,
                      const std::function<void(const WorkProgress&)>& work) {
    std::atomic<int> done{0};
    std::atomic<int> steps{total};
    std::atomic<bool> cancel{false};
    std::atomic<bool> finished{false};
    std::thread worker([&] {
        work([&](int n, int of) {
            done = n;
            steps = of;
            return !cancel.load();
        });
        finished = true;
    });
    QProgressDialog progress(doing, QCoreApplication::translate("FrameProgress", "Cancel"), 0, total, parent);
    progress.setWindowTitle(title);
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(kProgressShowsAfterMs);
    while (!finished) {
        progress.setMaximum(std::max(1, steps.load()));
        progress.setValue(std::min(done.load(), std::max(0, steps.load() - 1)));  // short of full, which would close it
        if (progress.wasCanceled())
            cancel = true;
        QApplication::processEvents(QEventLoop::AllEvents, kProgressEventsMs);
        std::this_thread::sleep_for(std::chrono::milliseconds(kProgressPollMs));
    }
    worker.join();
    progress.reset();
    return cancel;
}
}
