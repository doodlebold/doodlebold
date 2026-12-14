#include "ui/FrameProgress.h"

#include <QCoreApplication>
#include <QProgressDialog>

namespace doodlebold {

EditResult<> withFrameProgress(QWidget* parent, const QString& title,
                               const std::function<EditResult<>(const Document::FrameProgress&)>& edit) {
    QProgressDialog progress(QCoreApplication::translate("FrameProgress", "Changing every frame …"),
                             QCoreApplication::translate("FrameProgress", "Cancel"), 0, 0, parent);
    progress.setObjectName(QStringLiteral("frameProgressDialog"));
    progress.setWindowTitle(title);
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(kProgressShowsAfterMs);
    progress.setAutoClose(false);
    progress.setAutoReset(false);
    const EditResult<> done = edit([&progress](int frame, int frames) {
        progress.setMaximum(frames);
        progress.setValue(frame);  // window-modal: it handles events, so the bar paints and Cancel can be clicked
        return !progress.wasCanceled();
    });
    progress.reset();
    return done;
}

}
