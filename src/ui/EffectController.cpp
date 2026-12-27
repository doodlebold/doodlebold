#include "ui/EffectController.h"

#include "core/document/Document.h"
#include "core/effects/EffectSession.h"
#include "core/effects/PluginFilter.h"
#include "ui/EffectDialog.h"

#include <QLabel>
#include <QProgressDialog>
#include <QRandomGenerator>
#include <QWidget>

#include <utility>

namespace doodlebold {

EffectController::EffectController(QWidget* window, std::function<QRect()> focus, QObject* parent)
    : QObject(parent), m_window(window), m_focus(std::move(focus)) {
    m_timer.setInterval(kUpdateMs);
    connect(&m_timer, &QTimer::timeout, this, &EffectController::tick);
}

EffectController::~EffectController() {
    abort();
}

EffectDialog* EffectController::dialog() const {
    return m_dialog;
}

void EffectController::run(EffectKind kind, Document* doc) {
    if (!begin(EffectSettings::start(kind, doc ? doc->size() : QSize()), doc))
        return;
    if (effectSpec(kind).sliders.empty())
        applyAtOnce();
    else
        openDialog(new EffectDialog(kind, m_doc->size(), m_window));
}

void EffectController::runFilter(std::shared_ptr<const PluginFilter> filter, Document* doc) {
    EffectSettings start = EffectSettings::start(filter);
    start.seed = QRandomGenerator::global()->generate();  // new each time, as its dialog's would be (format_plugin.h)
    if (!begin(start, doc))
        return;
    if (filter->settings().empty())
        applyAtOnce();
    else
        openDialog(new EffectDialog(filter, m_window));
}

void EffectController::runOnFrames(EffectKind kind, Document* doc, FramesApply apply) {
    if (!doc || isBusy())
        return;
    if (doc->maskTarget()) {
        refuseMask();
        return;
    }
    if (effectSpec(kind).sliders.empty()) {
        apply(EffectSettings::start(kind, doc->size()));
        return;
    }
    m_onFrames = std::move(apply);
    run(kind, doc);
    if (!m_dialog)
        m_onFrames = {};  // refused before its dialog opened
}

void EffectController::runFilterOnFrames(std::shared_ptr<const PluginFilter> filter, Document* doc, FramesApply apply) {
    if (!doc || isBusy())
        return;
    if (doc->maskTarget()) {
        refuseMask();
        return;
    }
    if (filter->settings().empty()) {
        EffectSettings start = EffectSettings::start(filter);
        start.seed = QRandomGenerator::global()->generate();  // as runFilter gives it
        apply(start);
        return;
    }
    m_onFrames = std::move(apply);
    runFilter(std::move(filter), doc);
    if (!m_dialog)
        m_onFrames = {};
}

void EffectController::refuseMask() {
    emit message(tr("Effects change a layer's own pixels: click its thumbnail rather than its mask."));
}

bool EffectController::begin(const EffectSettings& start, Document* doc) {
    if (!doc || isBusy())
        return false;
    if (doc->isPainting()) {
        emit refused(EditError::StrokeInProgress);
        return false;
    }
    if (doc->maskTarget() && !worksOnMask(start)) {
        refuseMask();
        return false;
    }
    auto begun = EffectSession::begin(*doc, start);
    if (!begun) {
        emit refused(begun.error());
        return false;
    }
    m_doc = doc;
    m_session = begun.value();
    m_session->setFocus(m_focus ? m_focus() : QRect());
    return true;
}

void EffectController::openDialog(EffectDialog* dlg) {
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    m_dialog = dlg;
    connect(dlg, &EffectDialog::settingsChanged, this, [this](const EffectSettings& s) {
        if (m_session)
            m_session->setSettings(s);
        pace();
    });
    connect(dlg, &EffectDialog::previewToggled, this, [this](bool on) {
        if (m_session)
            m_session->setPreview(on);
    });
    connect(dlg, &EffectDialog::okRequested, this, &EffectController::requestOk);
    connect(dlg, &QDialog::rejected, this, &EffectController::abort);
    m_session->setSettings(dlg->settings());
    m_session->compute();
    m_timer.start();
    dlg->open();  // window-modal, and the event loop keeps running
}

// Invert and Desaturate: a small layer is done before anyone could notice; a large one shows its progress.
void EffectController::applyAtOnce() {
    m_applying = true;
    m_session->setPreview(false);
    if (m_session->waitForResult(std::chrono::milliseconds(kQuietWaitMs)) || stopIfFailed()) {
        if (m_session)
            finish();
        return;
    }
    showProgress();
    m_timer.start();
}

void EffectController::requestOk() {
    if (!m_session)
        return;
    if (m_onFrames) {  // a Frames command: the values go to the selected frames, the current layer as it was first
        const EffectSettings settings = m_dialog ? m_dialog->settings() : m_session->settings();
        const FramesApply apply = std::exchange(m_onFrames, {});
        abort();
        apply(settings);
        return;
    }
    m_applying = true;
    m_session->compute();
    tick();
}

void EffectController::tick() {
    if (!m_session) {
        m_timer.stop();
        return;
    }
    if (!m_doc) {  // its canvas was closed
        abort();
        return;
    }
    const bool complete = m_session->update();
    if (stopIfFailed())
        return;
    pace();
    if (!m_applying)
        return;
    if (complete)
        finish();
    else
        showProgress();
}

void EffectController::showProgress() {
    const double progress = m_session ? m_session->progress() : 0.0;
    if (m_dialog) {
        m_dialog->showApplying(progress);
        return;
    }
    if (!m_progress) {
        auto* p = new QProgressDialog(m_window);
        p->setObjectName(QStringLiteral("effectProgressDialog"));
        const QString title = effectTitle(m_session->settings());
        p->setWindowTitle(title);
        auto* label = new QLabel(tr("Applying %1 …").arg(title), p);
        label->setTextFormat(Qt::PlainText);  // a plugin filter's name is the plugin's own text
        p->setLabel(label);
        p->setRange(0, 100);
        p->setMinimumDuration(0);
        p->setAutoClose(false);
        p->setAutoReset(false);
        p->setAttribute(Qt::WA_DeleteOnClose);
        connect(p, &QProgressDialog::canceled, this, &EffectController::abort);
        m_progress = p;
        p->open();
    }
    m_progress->setValue(static_cast<int>(progress * 100));
}

// Quicker checks while values wait, kUpdateMs otherwise; the timer is only touched when that changes, as setting it restarts it.
void EffectController::pace() {
    const int ms = m_session && m_session->isWaiting() ? kWaitingCheckMs : kUpdateMs;
    if (m_timer.interval() != ms)
        m_timer.setInterval(ms);
}

bool EffectController::stopIfFailed() {
    const QString why = m_session ? m_session->failure() : QString();
    if (why.isEmpty())
        return false;
    const QString title = effectTitle(m_session->settings());
    abort();
    emit message(tr("%1 stopped, and the layer is as it was: %2").arg(title, why));
    return true;
}

void EffectController::finish() {
    m_timer.stop();
    m_applying = false;
    const EditResult<> result = m_session->commit();
    m_session.reset();
    if (m_progress) {
        m_progress->disconnect(this);
        m_progress->close();
    }
    if (m_dialog) {
        m_dialog->disconnect(this);
        if (m_dialog->isVisible())
            m_dialog->accept();
    }
    if (!result && result.error() != EditError::NoChange)
        emit refused(result.error());
}

void EffectController::abort() {
    m_timer.stop();
    m_applying = false;
    m_onFrames = {};
    if (m_session) {
        if (m_doc)
            m_session->cancel();
        else
            m_session->abandon();  // closed with its canvas
        m_session.reset();
    }
    if (m_progress) {
        m_progress->disconnect(this);
        m_progress->close();
    }
    if (m_dialog) {
        m_dialog->disconnect(this);
        if (m_dialog->isVisible())  // not when its own Cancel brought us here
            m_dialog->reject();
    }
}

}
