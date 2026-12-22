#pragma once

#include "core/document/EditError.h"
#include "core/effects/EffectSettings.h"

#include <QObject>
#include <QPointer>
#include <QRect>
#include <QTimer>

#include <functional>
#include <memory>

class QProgressDialog;
class QWidget;

namespace doodlebold {

class Document;
class EffectDialog;
class EffectSession;
class PluginFilter;

// Runs the Effects menu's entries on the current layer, or on its mask while that is the target, for the entries that work on one
// (worksOnMask); the others say why not. An entry with sliders opens its dialog, window-modal, and
// shows the effect on the layer as the values change; one without (Invert, Desaturate) applies at once. The work runs on
// threads of its own: the window never waits on it, and a result that takes more than a moment shows its progress until
// it is in. OK and the dialog-less entries record one undo step; Cancel puts the layer back.
class EffectController : public QObject {
    Q_OBJECT
public:
    // How often finished tiles are put on the canvas while a job runs.
    static constexpr int kUpdateMs = 30;
    // A dialog-less entry waits this long for its result before it shows a progress dialog.
    static constexpr int kQuietWaitMs = 150;
    // How often, in ms, the session is checked while a slider's newest value waits for the running job
    // (EffectSession::isWaiting): the finished job's result goes up and the newest value's job starts within this of the job
    // finishing, rather than up to kUpdateMs later, which is most of a job's own time during a quick drag. A quarter of a
    // 60 Hz frame; a check of a job still running only reads its state. In a rapid drag over a 1848 x 4000 layer, 4 rather
    // than kUpdateMs showed 97–98 whole pictures in 2 s instead of 65, the shown value's median age 39–41 ms instead of 52.
    static constexpr int kWaitingCheckMs = 4;

    // `window` parents the dialogs; `focus` gives the part of the canvas on screen, which a preview fills first.
    EffectController(QWidget* window, std::function<QRect()> focus, QObject* parent = nullptr);
    ~EffectController() override;

    void run(EffectKind kind, Document* doc);
    // A plugin's filter, as an entry with sliders runs: with its dialog, or at once when it has no settings. A filter that fails
    // stops, leaves the layer as it was, and says why (message).
    void runFilter(std::shared_ptr<const PluginFilter> filter, Document* doc);
    // A Frames command: the entry's dialog shows the effect on the current layer as ever, but OK hands its values to `apply`, the
    // layer put back as it was, to change the selected frames; an entry without a dialog hands its first values at once. Refused
    // while a mask is the target: the frames' layers are found by name, and may have no mask.
    using FramesApply = std::function<void(const EffectSettings&)>;
    void runOnFrames(EffectKind kind, Document* doc, FramesApply apply);
    void runFilterOnFrames(std::shared_ptr<const PluginFilter> filter, Document* doc, FramesApply apply);
    bool isBusy() const { return m_session != nullptr; }
    EffectDialog* dialog() const;  // the open dialog, or null

signals:
    void refused(EditError error);
    void message(const QString& text);

private:
    void refuseMask();
    bool begin(const EffectSettings& start, Document* doc);
    void openDialog(EffectDialog* dlg);
    // Stops a job whose plugin filter failed; true when it had.
    bool stopIfFailed();
    void applyAtOnce();
    void tick();
    void pace();
    void requestOk();
    void finish();
    void abort();
    void showProgress();

    QWidget* m_window;
    std::function<QRect()> m_focus;
    QPointer<Document> m_doc;
    std::shared_ptr<EffectSession> m_session;
    QPointer<EffectDialog> m_dialog;
    QPointer<QProgressDialog> m_progress;
    QTimer m_timer;
    bool m_applying = false;  // OK given (or a dialog-less entry): the result is kept as soon as it is complete
    FramesApply m_onFrames;   // while a Frames command's dialog is open: what OK hands its values to
};

}
