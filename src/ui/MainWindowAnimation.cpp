// The main window's timeline and animation commands: Canvas → Show Timeline, the frame commands and the video, File → New from
// Video … and Export → Video, the keys for the previous and next frame, and the frame shown in the status bar.

#include "ui/MainWindow.h"

#include "core/document/Document.h"
#include "core/util/AppIdentity.h"
#include "ui/CanvasView.h"
#include "ui/DocumentTabs.h"
#include "ui/FileController.h"
#include "ui/PanelCard.h"
#include "ui/Toast.h"
#include "ui/animation/AnimationController.h"
#include "ui/animation/FrameStrip.h"
#include "ui/animation/TimelinePanel.h"
#include "ui/panels/LayerPanel.h"
#include "ui/timelapse/TimelapseController.h"
#include "ui/timelapse/TimelapseReplayView.h"

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDockWidget>
#include <QKeyEvent>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QTextEdit>
#include <QLabel>
#include <QSettings>
#include <QStatusBar>

#include <memory>

namespace doodlebold {

namespace {

const QString kTimelineHeightKey = QStringLiteral("timeline/height");

}

void MainWindow::buildTimeline() {
    auto* panel = new TimelinePanel;
    panel->strip()->keepSeveralFramesOn(m_navigatorDock);
    panel->strip()->keepSeveralFramesOn(m_layersDock);
    auto* card = new PanelCard(tr("Timeline"), panel);
    card->setObjectName(QStringLiteral("timelineCard"));
    constexpr Theme::Px kCardLeastHeight{170};  // component metric: the timeline card's least height
    card->setMinimumHeight(kCardLeastHeight);
    // The panel's own Timeline menu is its title.
    if (auto* title = card->findChild<QLabel*>(QStringLiteral("cardTitle")))
        title->hide();
    connect(panel, &TimelinePanel::openColourChanged, card, &PanelCard::setOutline);
    m_tabs->setTimelinePanel(card);
    // Kept for each UI size, as the panels' sizes are (layoutKey).
    m_tabs->setTimelineHeight(
        app_identity::settings().value(layoutKey(kTimelineHeightKey), int(DocumentTabs::kDefaultTimelineHeight)).toInt());
    // Maximised, the timeline takes all the room the canvases leave (the splitter keeps their least height); back, the height
    // it had. Not saved as the timeline's height.
    connect(panel, &TimelinePanel::maximizeToggled, this, [this, before = std::make_shared<int>(0)](bool maximized) {
        if (maximized) {
            *before = m_tabs->timelineHeight();
            m_tabs->setTimelineHeight(m_tabs->height());
        } else {
            m_tabs->setTimelineHeight(*before);
        }
    });
    connect(m_tabs, &DocumentTabs::timelineResized, this, [](int height) {
        QSettings settings = app_identity::settings();
        settings.setValue(layoutKey(kTimelineHeightKey), height);
    });
    m_animation = new AnimationController(panel, [this](bool ask) { return m_timelapse->tools(ask); }, this, this);
    connect(m_animation, &AnimationController::message, this, [this](const QString& text) { statusBar()->showMessage(text, 4000); });
    connect(m_animation, &AnimationController::refused, this, [this](const QString& why) { showError(why); });
    connect(m_animation, &AnimationController::documentCreated, this, [this](Document* doc) { addDocument(doc, false); });
    m_files->setAnimationOpener([this](const QString& path) { return m_animation->newFromFile(path); });
    connect(m_animation, &AnimationController::timelineShownChanged, this, &MainWindow::setTimelineShown);
    connect(m_animation, &AnimationController::playingChanged, this, &MainWindow::greyLayersOnBlock);
    connect(m_animation, &AnimationController::soundSilent, this, &MainWindow::offerSoundSetUp);
    connect(panel, &TimelinePanel::selectionChanged, this, &MainWindow::updateFrameStatus);
    connect(panel, &TimelinePanel::selectionChanged, this, &MainWindow::updateCommandStates);  // one frame or several
    // While frames are chosen in the timeline the keys are theirs, so the current layer looks less chosen; Copy, Cut and Paste
    // follow them.
    connect(panel->strip(), &FrameStrip::framesChosenChanged, this, [this](bool chosen) {
        m_layers->setCurrentDimmed(chosen);
        updateCommandStates();
    });
    connect(m_tabs, &DocumentTabs::timelineCommand, this, [this](Document* doc, DocumentTabs::TimelineCommand command) {
        if (doc != m_tabs->currentDocument()) {
            if (command == DocumentTabs::TimelineCommand::Toggle)
                m_animation->setTimelineShown(doc, !doc->animation().view.timelineShown);
            return;
        }
        switch (command) {
        case DocumentTabs::TimelineCommand::Toggle: setTimelineShown(!m_animation->timelineShown()); break;
        case DocumentTabs::TimelineCommand::Previous: m_animation->previousFrame(); break;
        case DocumentTabs::TimelineCommand::Next: m_animation->nextFrame(); break;
        }
    });
    connect(m_tabs, &DocumentTabs::openCompositeRequested, m_animation, &AnimationController::openComposite);
    connect(m_tabs, &DocumentTabs::closeCompositeRequested, m_animation, &AnimationController::closeComposite);
    m_frameStatus = new QLabel(this);
    m_frameStatus->setObjectName(QStringLiteral("frameStatus"));
    statusBar()->addWidget(m_frameStatus);
}

// A stroke that can't be: on a composite's frame, the message offers to open it there.
void MainWindow::refusePainting(EditError why) {
    const AnimationController::ShownComposite on = m_animation->shownComposite();
    if (why != EditError::InComposite || !on.id) {
        showRefusal(why);
        return;
    }
    m_toasts->showMessage(tr("This frame is in the composite “%1”. Open it to draw on it.").arg(on.name), tr("Open"),
                          [this, on, doc = QPointer<Document>(m_tabs->currentDocument())] {
                              if (doc && doc == m_tabs->currentDocument())
                                  m_animation->openComposite(on.id, on.beat);
                          });
}

void MainWindow::offerSoundSetUp() {
    const auto setUp = [this] {
        m_animation->stop();
        if (m_timelapse->tools(true, FfmpegUse::PlayingSound))
            m_animation->ffmpegSetUp();
    };
    // Once the press is over: the question waits for its answer, and the message is deleted meanwhile, with its button.
    m_toasts->showMessage(tr("The sound is silent because FFmpeg isn't set up."), tr("Set Up …"),
                          [this, setUp] { QMetaObject::invokeMethod(this, setUp, Qt::QueuedConnection); });
}

void MainWindow::registerAnimationCommands() {
    // Greyed out with no canvas open: there is no timeline to show (decided 2026-12-16).
    bindCheck("canvas.showTimeline", false, [this](bool on) { setTimelineShown(on); }, Enable::Document);
    bind("canvas.newFrame", [this] { m_animation->newFrame(); });
    // The frame at the playhead; while several frames are selected, the selected frames of every track, as the timeline's
    // Duplicate and Delete (decided 2026-12-15).
    bind("canvas.duplicateFrame", [this] { m_animation->duplicateFrames(severalFramesSelected()); });
    bind("canvas.deleteFrame", [this] { m_animation->deleteFrames(severalFramesSelected()); }, Enable::SeveralFrames);
    bind("canvas.addVideo", [this] { m_animation->addVideo(); });
    bind("canvas.keepOnlyFrame", [this] { m_animation->keepOnlyThisFrame(); }, Enable::SeveralFrames);
    bind("file.newFromVideo", [this] { m_animation->newFromFile(); }, Enable::Always);
    bind("file.exportVideo", [this] { m_animation->exportVideo(); });
    bind("file.exportGif", [this] { m_animation->exportGif(); });
    bind("animation.previousFrame", [this] { m_animation->previousFrame(); });
    bind("animation.nextFrame", [this] { m_animation->nextFrame(); });
    bind("animation.play", [this] { m_animation->togglePlay(); });
}

namespace {

// A field that types text: a space is one of its characters.
bool typesText(const QWidget* w) {
    const auto* box = qobject_cast<const QComboBox*>(w);
    return qobject_cast<const QLineEdit*>(w) || qobject_cast<const QTextEdit*>(w) || qobject_cast<const QPlainTextEdit*>(w) ||
           (box && box->isEditable());
}

// The canvas pans on Space; a timelapse replay, shown in a canvas's window, pauses and plays on it.
bool hasItsOwnSpace(const QWidget* w) {
    for (; w; w = w->parentWidget())
        if (qobject_cast<const CanvasView*>(w) || qobject_cast<const TimelapseReplayView*>(w))
            return true;
    return false;
}

}

// Before, only the timeline's frames played on Space, while they had the keyboard: a layer picked in the Layers panel kept it, and
// its list took Space. Now it plays from anywhere in this window and its panels while the timeline is open, but for the canvas
// and a timelapse replay, which have their own Space. A spin box takes no spaces, so Space plays there too.
// Seen as the key comes to the widget with the keyboard, before that widget's own use of it.
bool MainWindow::playsOnSpace(QObject* watched, QEvent* e) {
    if (e->type() != QEvent::KeyPress)
        return false;
    const auto* key = static_cast<QKeyEvent*>(e);
    if (key->key() != Qt::Key_Space || key->modifiers() != Qt::NoModifier || !m_animation->timelineShown())
        return false;
    QWidget* focus = QApplication::focusWidget();
    // Only as it first comes: a key the focus widget passes on reaches its parents too.
    if (watched != (focus ? static_cast<QObject*>(focus) : static_cast<QObject*>(this)))
        return false;
    const QWidget* window = focus ? focus->window() : this;
    const bool ours = window == this || (qobject_cast<const QDockWidget*>(window) && window->parentWidget() == this);
    if (!ours || (focus && (hasItsOwnSpace(focus) || typesText(focus))))
        return false;
    if (!key->isAutoRepeat())  // held down, it doesn't stop and start again
        m_animation->togglePlay();
    return true;
}

// For the current canvas only: each canvas keeps its own timeline open or closed (TimelineView::timelineShown).
void MainWindow::setTimelineShown(bool shown) {
    m_animation->setTimelineShown(shown);
    shown = m_animation->timelineShown();  // no canvas: none to show
    m_tabs->setTimelineShown(shown);
    if (QAction* check = command(QStringLiteral("canvas.showTimeline")); check && check->isChecked() != shown) {
        const QSignalBlocker block(check);
        check->setChecked(shown);
    }
    updateFrameStatus();
}

// "Frame 3 of 8", or "4 frames selected" while several are selected in the timeline; nothing for a picture with the timeline
// hidden.
void MainWindow::updateFrameStatus() {
    if (!m_frameStatus || !m_animation)
        return;
    const Document* d = m_tabs->currentDocument();
    const bool shown = m_animation->timelineShown();
    if (!d || (!shown && !d->animation().isAnimation())) {
        m_frameStatus->clear();
        return;
    }
    const std::size_t selected = shown ? m_animation->panel()->strip()->selectedCells().size() : 1;  // of every track
    m_frameStatus->setText(selected > 1 ? tr("%n frames selected", nullptr, static_cast<int>(selected))
                                        : tr("Frame %1 of %2").arg(d->currentFrame() + 1).arg(d->frameCount()));
}

bool MainWindow::framesChosenInTimeline() const {
    return m_animation && m_animation->timelineShown() && m_animation->panel()->strip()->framesChosen();
}

bool MainWindow::deleteInTimeline() {
    if (!m_animation->timelineShown() || !m_animation->panel()->strip()->selectionActive())
        return false;
    m_animation->deleteSelected();
    return true;
}

}
