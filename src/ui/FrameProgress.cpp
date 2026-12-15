#include "ui/FrameProgress.h"

#include <QCoreApplication>
#include <QLocale>
#include <QProgressDialog>

#include <algorithm>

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

QString progressText(const QString& doing, int done, int frames) {
    const QLocale locale;
    return doing.arg(locale.toString(frames)) + QLatin1Char('\n') +
           QCoreApplication::translate("FrameProgress", "%1 of %2 frames. Cancel leaves the canvas as it was.")
               .arg(locale.toString(done), locale.toString(frames));
}

}

EditResult<> withFrameProgress(QWidget* parent, const QString& title, const QString& doing, int frames,
                               const std::function<EditResult<>(const Document::FrameProgress&)>& edit) {
    QProgressDialog progress(progressText(doing, 0, frames), QCoreApplication::translate("FrameProgress", "Cancel"), 0, 0, parent);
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
        progress.setLabelText(progressText(doing, frame, shown));
        progress.setMaximum(shown);
        progress.setValue(frame);  // window-modal: it handles events, so the bar paints and Cancel can be clicked
        return !progress.wasCanceled();
    });
    progress.reset();
    return done;
}

}
