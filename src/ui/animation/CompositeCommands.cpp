// AnimationController's commands on composites, and the Composites popup's life over the timeline.
#include "ui/animation/AnimationController.h"

#include "core/animation/Composites.h"
#include "core/document/Document.h"
#include "ui/animation/ColourMenu.h"
#include "ui/animation/AnimationDialogs.h"
#include "ui/animation/CompositeList.h"
#include "ui/animation/CompositesPopup.h"
#include "ui/animation/FrameStrip.h"
#include "ui/animation/TimelinePanel.h"
#include "ui/animation/TrackLabels.h"

#include <QApplication>
#include <QColorDialog>
#include <QToolButton>

#include <algorithm>

namespace doodlebold {

void AnimationController::connectComposites() {
    connect(m_panel, &TimelinePanel::makeCompositeRequested, this, &AnimationController::makeComposite);
    connect(m_panel, &TimelinePanel::openCompositeRequested, this, &AnimationController::openComposite);
    connect(m_panel, &TimelinePanel::closeCompositeRequested, this, &AnimationController::closeComposite);
    connect(m_panel, &TimelinePanel::breakApartRequested, this, &AnimationController::breakApart);
    connect(m_panel, &TimelinePanel::compositeColourRequested, this, &AnimationController::colourComposites);
    connect(m_panel, &TimelinePanel::trackColourRequested, this, &AnimationController::colourTrack);
    connect(m_panel, &TimelinePanel::compositesToggled, this, &AnimationController::showComposites);
}

// A child of the window the timeline is in, which it has only once the window is built.
CompositesPopup* AnimationController::compositesPopup() {
    if (m_popup)
        return m_popup;
    m_popup = new CompositesPopup(m_panel->window());
    m_popup->setDocument(m_doc);
    m_panel->strip()->keepFramesUnder(m_popup);
    connect(m_popup, &CompositesPopup::closed, this, [this] {
        m_panel->setCompositesShown(false);
        if (m_popup->isAncestorOf(QApplication::focusWidget()))
            m_panel->strip()->setFocus(Qt::OtherFocusReason);
    });
    connect(m_popup, &CompositesPopup::newRequested, this, &AnimationController::newComposite);
    connect(m_popup, &CompositesPopup::openRequested, this, [this](int id) { openComposite(id); });
    connect(m_popup, &CompositesPopup::renameRequested, m_panel, &TimelinePanel::askCompositeName);
    connect(m_popup, &CompositesPopup::colourRequested, this, &AnimationController::colourComposites);
    connect(m_popup, &CompositesPopup::copyRequested, this, &AnimationController::copyComposites);
    connect(m_popup, &CompositesPopup::pasteRequested, this, &AnimationController::pasteComposites);
    connect(m_popup, &CompositesPopup::duplicateRequested, this, &AnimationController::duplicateComposites);
    connect(m_popup, &CompositesPopup::deleteRequested, this, &AnimationController::deleteComposites);
    connect(m_popup, &CompositesPopup::dragged, this,
            [this](const QPoint& at) { m_panel->strip()->setCompositeDrop(compositeDropAt(at)); });
    connect(m_popup, &CompositesPopup::dropped, this, &AnimationController::dropComposites);
    connect(m_popup, &CompositesPopup::dragEnded, this, [this] { m_panel->strip()->setCompositeDrop(std::nullopt); });
    return m_popup;
}

void AnimationController::showComposites(bool shown) {
    if (!shown || !m_doc) {
        if (m_popup)
            m_popup->hide();
        m_panel->setCompositesShown(false);
        return;
    }
    CompositesPopup* popup = compositesPopup();
    popup->setCanPaste(!m_copiedComposites.composites.empty());
    // Above the timeline's card, or above the panel alone where it has none.
    const bool inCard = m_panel->parentWidget() && m_panel->parentWidget() != popup->parentWidget();
    popup->placeOver(inCard ? m_panel->parentWidget() : m_panel, m_panel->compositesButton());
    popup->show();
    m_panel->setCompositesShown(true);
}

// The popup shows what was made, as the approved mock's does.
void AnimationController::makeComposite() {
    if (!m_doc)
        return;
    stop();
    const EditResult<int> made = m_doc->makeComposite(targetCells());
    report(made);
    if (!made)
        return;
    showComposites(true);
    m_popup->choose({made.value()});
}

void AnimationController::newComposite() {
    if (!m_doc)
        return;
    stop();
    const EditResult<int> made = m_doc->newComposite();
    report(made);
    if (made)
        m_popup->choose({made.value()});
}

void AnimationController::openComposite(int id, int beat) {
    if (!m_doc)
        return;
    stop();
    showComposites(false);
    report(m_doc->openComposite(id, beat));
}

void AnimationController::closeComposite() {
    if (!m_doc)
        return;
    stop();
    report(m_doc->closeComposite());
}

void AnimationController::breakApart(int block) {
    if (!m_doc)
        return;
    stop();
    report(m_doc->breakApart(m_doc->animation().currentTrack, block));
}

void AnimationController::repeatBlock(animation_ops::FrameCell cell) {
    const AnimationFrame& block =
        m_doc->animation().tracks[static_cast<std::size_t>(cell.track)].frames[static_cast<std::size_t>(cell.frame)];
    const int beats = m_doc->animation().composite(block.composite)->beats();
    if (const std::optional<int> times = askRepeatComposite(beats, block.hold / beats); times && m_doc)
        report(m_doc->repeatComposite(cell.track, cell.frame, *times));
}

std::optional<int> AnimationController::askRepeatComposite(int beats, int now) {
    RepeatCompositeDialog dialog(beats, now, m_parent);
    return dialog.exec() == QDialog::Accepted ? std::optional(dialog.times()) : std::nullopt;
}

void AnimationController::colourComposites(const std::vector<int>& ids, int which) {
    if (which != colour_menu::kCustom) {
        report(m_doc->labelComposites(ids, which));
        return;
    }
    const QColor picked = askColour(track_labels::colour(*m_doc->animation().composite(ids.front())), tr("Composite Colour"));
    if (picked.isValid() && m_doc)
        report(m_doc->colourComposites(ids, picked.rgb()));
}

void AnimationController::colourTrack(int track, int which) {
    if (which != colour_menu::kCustom) {
        report(m_doc->setTrackLabel(track, which));
        return;
    }
    const QColor now = track_labels::colour(m_doc->animation().tracks[static_cast<std::size_t>(track)]);
    const QColor white(Qt::white);  // ui-tokens: allow: where the picker starts for a track without a colour, a user's colour
    const QColor picked = askColour(now.isValid() ? now : white, tr("Label Colour"));
    if (picked.isValid() && m_doc)
        report(m_doc->setTrackColour(track, picked.rgb()));
}

QColor AnimationController::askColour(const QColor& now, const QString& title) {
    return QColorDialog::getColor(now, m_parent, title);
}

void AnimationController::copyComposites(const std::vector<int>& ids) {
    m_copiedComposites = m_doc->copyComposites(ids);
    m_copiedFrames = {};
    m_popup->setCanPaste(true);
    const std::vector<CompositeHandle>& copied = m_copiedComposites.composites;
    emit message(copied.size() == 1 ? tr("Copied “%1”.").arg(copied.front()->name) : tr("Copied %1 composites.").arg(copied.size()));
}

void AnimationController::pasteComposites() {
    if (!m_doc || m_copiedComposites.composites.empty())
        return;
    stop();
    const EditResult<std::vector<int>> pasted = m_doc->pasteComposites(m_copiedComposites);
    report(pasted);
    if (pasted)
        m_popup->choose(pasted.value());
}

void AnimationController::duplicateComposites(const std::vector<int>& ids) {
    const EditResult<std::vector<int>> made = m_doc->duplicateComposites(ids);
    report(made);
    if (made)
        m_popup->choose(made.value());
}

// Those that are kept are said so, with why, where a refusal is, and stay chosen.
void AnimationController::deleteComposites(const std::vector<int>& ids) {
    const animation_ops::CompositeDeletion deletion = animation_ops::deletionOf(m_doc->animation(), ids);
    if (!deletion.uses.empty()) {
        stop();
        if (!confirmDeleteComposites(deletion) || !m_doc)
            return;
    }
    QStringList said;
    if (deletion.gone.size() == 1)
        said << tr("Deleted “%1”.").arg(m_doc->animation().composite(deletion.gone.front())->name);
    else if (!deletion.gone.empty())
        said << tr("Deleted %1 composites.").arg(deletion.gone.size());
    const QStringList kept = keptBecause(deletion);
    if (!deletion.gone.empty()) {
        if (const EditResult<> deleted = m_doc->deleteComposites(ids); !deleted) {
            report(deleted);
            return;
        }
    }
    std::vector<int> stay = deletion.locked;
    if (deletion.open)
        stay.push_back(deletion.open);
    m_popup->choose(stay);
    if (kept.empty())
        emit message(said.join(QLatin1Char(' ')));
    else
        emit refused((said + kept).join(QLatin1Char(' ')));
}

QStringList AnimationController::keptBecause(const animation_ops::CompositeDeletion& deletion) const {
    const auto name = [this](int id) { return m_doc->animation().composite(id)->name; };
    QStringList why;
    if (deletion.open)
        why << tr("“%1” is open, so it was kept.").arg(name(deletion.open));
    if (deletion.locked.size() > 1)
        why << tr("%1 composites are used on locked tracks, so they were kept.").arg(deletion.locked.size());
    else if (deletion.lockedUses.size() > 1)
        why << tr("“%1” is used on locked tracks, so it was kept.").arg(name(deletion.locked.front()));
    else if (!deletion.locked.empty())
        why << tr("“%1” is used on the locked track “%2”, so it was kept.")
                   .arg(name(deletion.locked.front()), deletion.lockedUses.front().track);
    return why;
}

bool AnimationController::confirmDeleteComposites(const animation_ops::CompositeDeletion& deletion) {
    return DeleteCompositesDialog(deletion, m_doc->animation(), m_parent).exec() == QDialog::Accepted;
}

// Over what the timeline shows of the lanes.
std::optional<FrameStrip::CompositeDrop> AnimationController::compositeDropAt(const QPoint& globalPos) const {
    FrameStrip* strip = m_panel->strip();
    const QWidget* lanes = strip->parentWidget();
    const bool covered = m_popup->rect().contains(m_popup->mapFromGlobal(globalPos));  // in a low window it lies over the timeline
    if (covered || !lanes->rect().contains(lanes->mapFromGlobal(globalPos)))
        return std::nullopt;
    return strip->compositeDrop(strip->mapFromGlobal(globalPos));
}

void AnimationController::dropComposites(const std::vector<int>& ids, const QPoint& globalPos) {
    const std::optional<FrameStrip::CompositeDrop> drop = compositeDropAt(globalPos);
    if (!drop || !m_doc)
        return;
    stop();
    report(m_doc->placeComposites(ids, drop->track, drop->at));
}

AnimationController::ShownComposite AnimationController::shownComposite() const {
    if (!m_doc)
        return {};
    const Animation& a = m_doc->animation();
    const AnimationTrack* t = a.track();
    if (!t || !t->onBlock()) {
        const auto it = std::ranges::find_if(a.tracks, &AnimationTrack::onBlock);
        t = it != a.tracks.end() ? &*it : nullptr;
    }
    if (!t)
        return {};
    const CompositeHandle c = a.composite(t->frames[static_cast<std::size_t>(t->current)].composite);
    return c ? ShownComposite{c->id, t->shownBeat, c->name} : ShownComposite{};
}

}
