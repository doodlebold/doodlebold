// AnimationController's commands on composites, and the Composites popup's life over the timeline.
#include "ui/animation/AnimationController.h"

#include "core/animation/Composites.h"
#include "core/document/Document.h"
#include "ui/animation/ColourMenu.h"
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
    const QColor picked = askCompositeColour(track_labels::colour(*m_doc->animation().composite(ids.front())));
    if (picked.isValid() && m_doc)
        report(m_doc->colourComposites(ids, picked.rgb()));
}

QColor AnimationController::askCompositeColour(const QColor& now) {
    return QColorDialog::getColor(now, m_parent, tr("Composite Colour"));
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

// The unused ones go. Those kept are said so where a refusal is, and stay chosen.
void AnimationController::deleteComposites(const std::vector<int>& ids) {
    const Animation& a = m_doc->animation();
    const auto kept = [&a](int id) { return id == a.openComposite() || animation_ops::blocksOf(a, id) > 0; };
    std::vector<int> stay;
    std::ranges::copy_if(ids, std::back_inserter(stay), kept);
    const std::size_t gone = ids.size() - stay.size();
    const int one = gone == 1 ? *std::ranges::find_if_not(ids, kept) : 0;
    QStringList said;
    if (gone > 0)
        said << (one ? tr("Deleted “%1”.").arg(a.composite(one)->name) : tr("Deleted %1 composites.").arg(gone));
    if (stay.size() == 1 && stay.front() != a.openComposite()) {
        const int uses = animation_ops::blocksOf(a, stay.front());
        const QString& name = a.composite(stay.front())->name;
        said << (uses == 1 ? tr("“%1” is used 1 time, so it was kept.").arg(name)
                           : tr("“%1” is used %2 times, so it was kept.").arg(name, QString::number(uses)));
    } else if (stay.size() > 1) {
        said << tr("%1 are used in the timeline, so they were kept.").arg(stay.size());
    } else if (!stay.empty()) {
        said << describe(EditError::CompositeOpen);
    }
    if (gone > 0) {
        if (const EditResult<int> deleted = m_doc->deleteComposites(ids); !deleted) {
            report(deleted);
            return;
        }
    }
    m_popup->choose(stay);
    if (stay.empty())
        emit message(said.join(QLatin1Char(' ')));
    else
        emit refused(said.join(QLatin1Char(' ')));
}

// Over what the timeline shows of the lanes.
std::optional<FrameStrip::CompositeDrop> AnimationController::compositeDropAt(const QPoint& globalPos) const {
    FrameStrip* strip = m_panel->strip();
    const QWidget* lanes = strip->parentWidget();
    if (!lanes->rect().contains(lanes->mapFromGlobal(globalPos)))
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
