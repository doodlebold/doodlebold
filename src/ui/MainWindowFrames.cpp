// The main window while several frames are selected in the timeline: the Layer menu becomes Frames, and its commands and the
// Effects menu's change every selected frame; the Selection menu is hidden and the commands drawn on one frame are off, their keys
// too. A tool used on the canvas selects the frame it shows alone. Also the Canvas menu's note that its whole-canvas
// commands change every frame of an animation.

#include "ui/MainWindow.h"

#include "core/animation/AnimationOps.h"
#include "core/document/Document.h"
#include "core/document/LayerOps.h"
#include "core/document/TransformEdits.h"
#include "core/effects/EffectJob.h"
#include "core/effects/EffectSettings.h"
#include "core/effects/PluginFilter.h"
#include "core/tools/ToolBox.h"
#include "ui/BulkChangeDialog.h"
#include "ui/CanvasView.h"
#include "ui/Components.h"
#include "ui/DocumentTabs.h"
#include "ui/EffectController.h"
#include "ui/FrameProgress.h"
#include "ui/MenuSpec.h"
#include "ui/animation/AnimationController.h"
#include "ui/animation/FrameStrip.h"
#include "ui/animation/TimelinePanel.h"
#include "ui/panels/LayerPanel.h"

#include <QAction>
#include <QApplication>
#include <QCoreApplication>
#include <QEventLoop>
#include <QKeyEvent>
#include <QLocale>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPushButton>
#include <QTimer>

#include <algorithm>
#include <functional>
#include <map>
#include <iterator>

namespace doodlebold {

namespace {

// The Canvas menu's commands that change the whole canvas, so every frame of an animation.
constexpr const char* kCanvasWide[] = {"canvas.size",  "canvas.imageSize", "canvas.trim",    "canvas.flipH",
                                       "canvas.flipV", "canvas.rotateCCW", "canvas.rotateCW"};
// Frames' commands greyed while several frames are selected: each makes, copies, removes, paints or transforms one layer of the
// frame on the canvas (decided 2026-12-14).
constexpr const char* kOneLayerCommands[] = {"layer.newNormal", "layer.newFolder", "layer.copy",         "layer.delete",
                                             "layer.fill",      "layer.rasterize", "layer.transferDown", "layer.transform"};
const QString kBulkChange = QStringLiteral("layer.bulkChange");
// The frame commands that go to the top of the Frames menu while several frames are selected, in this order, keeping their keys;
// Show Timeline stays in Canvas (decided 2026-12-15).
constexpr const char* kFrameCommands[] = {"canvas.newFrame", "canvas.duplicateFrame", "canvas.deleteFrame", "canvas.addVideo",
                                          "canvas.keepOnlyFrame"};
// Edit's commands greyed while several frames are selected: each needs the selection drawn on one frame (decided 2026-12-15).
constexpr const char* kOneFrameEditCommands[] = {"edit.copyBounds", "edit.pasteKeep"};
// The layer commands that are only keys (Ctrl+[ and the rest, the mask's toggle), off while several frames are selected: they
// change the current frame's layers, which the greyed Layers panel no longer offers (decided 2026-12-15).
constexpr const char* kLayerKeyCommands[] = {"layer.forward",       "layer.backward",       "layer.toFront",   "layer.toBack",
                                             "layer.selectForward", "layer.selectBackward", "layer.selectMask"};

bool listed(const QString& id, const auto& ids) {
    return std::ranges::any_of(ids, [&id](const char* one) { return id == QLatin1String(one); });
}

// Frames' commands on each frame's whole set of layers; the others that change frames act on the layers named as the current one.
constexpr const char* kWholeFrameCommands[] = {"layer.mergeVisible", "layer.flatten"};
// The Frames commands that turn the layer of the current layer's name in each frame, as Layer's turn the current layer.
constexpr struct {
    const char* id;
    transform::Turn turn;
} kTurns[] = {
    {"layer.flipH", transform::Turn::FlipHorizontal},
    {"layer.flipV", transform::Turn::FlipVertical},
    {"layer.rotateCCW", transform::Turn::CounterClockwise},
    {"layer.rotateCW", transform::Turn::Clockwise},
};

// The command's menu label, as the undo step and the confirmation's button name it: no keys or note, no "…".
QString commandName(const QAction* a) {
    QString name = a->text().section(QLatin1Char('\t'), 0, 0);
    if (name.endsWith(QChar(0x2026)))
        name.chop(1);
    return name;
}

using animation_ops::FrameCell;

// "frame 3", "frames 12 to 15", "frames 2, 5 to 7 and 9": the frames, numbered from 1 as the timeline shows them, runs together.
QString framesText(std::vector<int> frames) {
    std::ranges::sort(frames);
    const QLocale locale;
    QStringList runs;
    for (std::size_t i = 0; i < frames.size();) {
        std::size_t last = i;
        while (last + 1 < frames.size() && frames[last + 1] == frames[last] + 1)
            ++last;
        const QString first = locale.toString(frames[i] + 1);
        runs << (last == i ? first : MainWindow::tr("%1 to %2").arg(first, locale.toString(frames[last] + 1)));
        i = last + 1;
    }
    const bool one = frames.size() == 1;
    return (one ? MainWindow::tr("frame %1") : MainWindow::tr("frames %1")).arg(locale.createSeparatedList(runs));
}

// Each track's frames, the top track's first as the timeline shows them.
std::map<int, std::vector<int>, std::greater<>> byTrack(const std::vector<FrameCell>& cells) {
    std::map<int, std::vector<int>, std::greater<>> out;
    for (const FrameCell& c : cells)
        out[c.track].push_back(c.frame);
    return out;
}

// The cells' frames as framesText says them; of several tracks, each track's named: "frames 2 to 4 of Body and frame 1 of Face"
// (decided 2026-12-15: short, the tracks named only when more than one is involved).
QString framesText(const std::vector<FrameCell>& cells, const Animation& a) {
    const auto tracks = byTrack(cells);
    if (tracks.size() == 1)
        return framesText(tracks.begin()->second);
    QStringList parts;
    for (const auto& [track, frames] : tracks)
        parts << MainWindow::tr("%1 of %2").arg(framesText(frames), a.tracks[static_cast<std::size_t>(track)].name);
    return QLocale().createSeparatedList(parts);
}

// "Frame 14 has no layer named Lines, so it is left as it is." for the frames passed by, numbered from 1 as the timeline shows them;
// of several tracks, named as framesText names them.
QString passedByText(const std::vector<FrameCell>& cells, const QString& name, const Animation& a) {
    if (cells.empty())
        return {};
    if (byTrack(cells).size() > 1) {
        QString which = framesText(cells, a);
        which[0] = which[0].toUpper();
        return MainWindow::tr("%1 have no layer named %2, so they are left as they are.").arg(which, name);
    }
    std::vector<int> frames;
    for (const FrameCell& c : cells)
        frames.push_back(c.frame);
    const QLocale locale;
    QStringList numbers;
    for (const int f : frames)
        numbers << locale.toString(f + 1);
    if (frames.size() == 1)
        return MainWindow::tr("Frame %1 has no layer named %2, so it is left as it is.").arg(numbers.front(), name);
    return MainWindow::tr("Frames %1 have no layer named %2, so they are left as they are.").arg(locale.createSeparatedList(numbers), name);
}

// What the menu shows where the shortcut goes: `note`, or the command's keys again.
void showNote(QAction* a, const QString& note) {
    const QString label = a->text().section(QLatin1Char('\t'), 0, 0);
    a->setText(label + QLatin1Char('\t') + note);
}

void showKeys(QAction* a) {
    menu::setKeys(a, a->objectName(), a->shortcuts());
}

// Every command in `menu` and its submenus (the plugins' filters in Effects).
void forEachCommand(const QMenu* menu, const std::function<void(QAction*)>& f) {
    for (QAction* a : menu->actions()) {
        if (a->isSeparator())
            continue;
        if (a->menu())
            forEachCommand(a->menu(), f);
        else
            f(a);
    }
}

}

QMenu* MainWindow::topMenu(const QString& name) const {
    for (QAction* top : menuBar()->actions())
        if (top->objectName() == name)
            return top->menu();
    return nullptr;
}

// Every selected frame of every track counts (decided 2026-12-15).
std::vector<FrameCell> MainWindow::selectedCells() const {
    std::vector<FrameCell> out;
    for (const FrameStrip::Cell& c : m_animation->panel()->strip()->selectedCells())
        out.push_back({c.track, c.frame});
    return out;
}

int MainWindow::selectedFrameCount() const {
    return framesChosenInTimeline() ? static_cast<int>(selectedCells().size()) : 1;
}

bool MainWindow::severalFramesSelected() const {
    return selectedFrameCount() > 1;
}

void MainWindow::updateFrameMenus() {
    const Document* d = m_tabs->currentDocument();
    const int selected = selectedFrameCount();
    const bool several = selected > 1;
    if (m_layers)
        m_layers->setFramesSelected(several);
    // What is greyed, every time: updateCommandStates has just set every command's state.
    QMenu* layer = topMenu(QStringLiteral("Layer"));
    QMenu* selection = topMenu(QStringLiteral("Selection"));
    if (several && layer)
        forEachCommand(layer, [](QAction* a) {
            if (listed(a->objectName(), kOneLayerCommands))
                a->setEnabled(false);
        });
    // Whether there is a layer to merge into is each frame's own, not the current frame's alone.
    if (QAction* merge = command(QStringLiteral("layer.merge")); several && merge)
        merge->setEnabled(true);
    const auto grey = [this](const auto& ids) {
        for (const char* id : ids)
            if (QAction* a = command(QString::fromLatin1(id)))
                a->setEnabled(false);
    };
    if (several) {
        grey(kOneFrameEditCommands);
        grey(kLayerKeyCommands);
    }
    // Selection gone from the bar, its keys off too: a selection is drawn on one frame. Ctrl+A in the timeline still selects every
    // frame.
    if (selection) {
        selection->menuAction()->setVisible(!several);
        if (several)
            forEachCommand(selection, [](QAction* a) { a->setEnabled(false); });
    }
    placeFrameCommands(several);
    // The texts only when the counts change: this runs at every undo step.
    const std::pair<int, int> counts{d && d->animation().isAnimation() ? everyFrameCount(d->animation()) : 0, several ? selected : 0};
    if (m_menuNotes == counts)
        return;
    m_menuNotes = counts;
    const QLocale locale;
    if (QMenu* canvas = topMenu(QStringLiteral("Canvas"))) {
        const QString note = tr("Changes all %1 frames").arg(locale.toString(counts.first));
        forEachCommand(canvas, [&](QAction* a) {
            if (listed(a->objectName(), kCanvasWide))
                counts.first > 0 ? showNote(a, note) : showKeys(a);
        });
    }
    const QString note = tr("Changes %1 selected frames").arg(locale.toString(selected));
    if (layer) {
        layer->menuAction()->setText(several ? tr("Frames") : tr("Layer"));
        forEachCommand(layer, [&](QAction* a) {
            if (a->objectName() == kBulkChange)
                a->setVisible(several);
            if (!listed(a->objectName(), kOneLayerCommands) && !listed(a->objectName(), kFrameCommands))
                several ? showNote(a, note) : showKeys(a);
        });
    }
    if (QMenu* effects = topMenu(QStringLiteral("Effects")))
        forEachCommand(effects, [&](QAction* a) { several ? showNote(a, note) : showKeys(a); });
}

// The same actions move, so their keys, checks and states go with them; the Canvas menu's separators collapse round the gap.
void MainWindow::placeFrameCommands(bool several) {
    QMenu* canvas = topMenu(QStringLiteral("Canvas"));
    QMenu* layer = topMenu(QStringLiteral("Layer"));
    if (!canvas || !layer || several == m_frameCommandsInFrames)
        return;
    if (m_canvasOrder.isEmpty())
        m_canvasOrder = canvas->actions();
    m_frameCommandsInFrames = several;
    QList<QAction*> moving;
    for (const char* id : kFrameCommands)
        if (QAction* a = command(QString::fromLatin1(id)))
            moving << a;
    if (several) {
        for (QAction* a : moving)
            canvas->removeAction(a);
        if (!m_framesDivider) {
            m_framesDivider = new QAction(layer);
            m_framesDivider->setSeparator(true);
        }
        QAction* first = layer->actions().value(0);
        layer->insertActions(first, moving);
        layer->insertAction(first, m_framesDivider);
    } else {
        for (QAction* a : moving)
            layer->removeAction(a);
        layer->removeAction(m_framesDivider);
        for (QAction* a : m_canvasOrder)
            canvas->removeAction(a);
        canvas->addActions(m_canvasOrder);
    }
}

// The Layer menu's entry it closed on, while that click's events are handled: it is the one that entry's command runs from.
void MainWindow::watchLayerMenu() {
    QMenu* layer = topMenu(QStringLiteral("Layer"));
    if (!layer)
        return;
    connect(layer, &QMenu::aboutToHide, this, [this, layer] {
        m_layerMenuPick = layer->activeAction();
        QTimer::singleShot(0, this, [this] { m_layerMenuPick = nullptr; });
    });
}

bool MainWindow::confirmOnFrames(const QString& command, const std::vector<FrameCell>& frames, const std::vector<FrameCell>& passedBy,
                                 const QString& name, bool clear) {
    const Animation& a = m_tabs->currentDocument()->animation();
    const QString count = QLocale().toString(static_cast<int>(frames.size()));
    const QString question = clear ? tr("Clear %1 selected frames?").arg(count) : tr("Change %1 selected frames?").arg(count);
    QStringList more;
    const auto tracks = byTrack(frames);
    const int track = tracks.begin()->first;
    if (clear)
        more << tr("Every layer in %1 is deleted, leaving one empty layer in each.").arg(framesText(frames, a));
    else if (tracks.size() > 1)
        more << tr("%1 will change %2.").arg(command, framesText(frames, a));
    else if (track == a.currentTrack)
        more << tr("%1 will change %2 of the current track.").arg(command, framesText(frames, a));
    else
        more << tr("%1 will change %2 of %3.").arg(command, framesText(frames, a), a.tracks[static_cast<std::size_t>(track)].name);
    if (const QString passed = passedByText(passedBy, name, a); !passed.isEmpty())
        more << passed;
    more << tr("You can undo it in one step.");
    QMessageBox box(QMessageBox::Question, command, question, QMessageBox::NoButton, this);
    box.setObjectName(QStringLiteral("framesConfirm"));
    box.setInformativeText(more.join(QLatin1Char(' ')));
    QPushButton* go = box.addButton(clear ? tr("Clear %1 Frames").arg(count) : tr("Change %1 Frames").arg(count), QMessageBox::AcceptRole);
    go->setObjectName(QStringLiteral("framesConfirmGo"));
    QPushButton* cancel = box.addButton(QMessageBox::Cancel);
    box.setEscapeButton(cancel);
    if (clear) {
        // Red, and no button the default: Enter neither deletes nor shows Cancel as the primary beside it. A message box makes its
        // accept button the default as it shows when none is set, so that is undone once it is showing.
        components::destructiveButton(go);
        cancel->setAutoDefault(false);
        QTimer::singleShot(0, go, [go] { go->setDefault(false); });
    } else {
        box.setDefaultButton(go);
    }
    box.exec();
    return box.clickedButton() == go;
}

bool MainWindow::runOnSelectedFrames(const QString& id) {
    Document* d = m_tabs->currentDocument();
    QAction* action = command(id);
    if (!d || !action || !severalFramesSelected())
        return false;
    if (id == QLatin1String("layer.erase") && m_layerMenuPick != action)
        return false;  // the Delete key: it deletes the selected frames, as ever
    // A transform in progress is kept first, as Layer's flips and turns keep it.
    const auto commitTransform = [this] { withCanvas([](CanvasView* c) { c->commitTransform(); }); };
    const std::vector<FrameCell> frames = selectedCells();
    const int count = static_cast<int>(frames.size());
    const QString name = commandName(action);
    const QString doing = tr("Changing %1 selected frames");
    if (id == QLatin1String("layer.erase")) {
        commitTransform();
        if (confirmOnFrames(name, frames, {}, {}, true))
            report(withFrameProgress(this, name, tr("Clearing %1 selected frames"), count,
                                     [&](const Document::FrameProgress& p) { return d->clearFramesToOneLayer(frames, p); }));
        return true;
    }
    if (listed(id, kWholeFrameCommands)) {
        commitTransform();
        const bool flatten = id == QLatin1String("layer.flatten");
        const auto whole = [flatten](DocumentState& t) -> EditResult<> {
            const EditResult<LayerId> merged = flatten ? layer_ops::flatten(t) : layer_ops::mergeVisible(t);
            return merged ? EditResult<>{} : EditResult<>::failure(merged.error());
        };
        if (confirmOnFrames(name, frames, {}, {}, false))
            report(withFrameProgress(this, name, doing, count,
                                     [&](const Document::FrameProgress& p) { return d->changeFrames(name, frames, whole, p); }));
        return true;
    }
    // The rest act on the layer of the current layer's name in each frame.
    std::function<EditResult<>(DocumentState&, LayerId)> op;
    std::function<void(EffectController::FramesApply)> effect;
    const auto turn = std::ranges::find_if(kTurns, [&](const auto& k) { return id == QLatin1String(k.id); });
    const auto spec = std::ranges::find_if(allEffects(), [&](const EffectSpec& e) { return id == QLatin1String(e.id); });
    const auto filter = std::ranges::find_if(m_plugins.filters, [&](const auto& f) { return filterCommandId(*f) == id; });
    if (id == QLatin1String("layer.merge")) {
        op = [](DocumentState& t, LayerId layer) {
            const EditResult<> merged = layer_ops::mergeDown(t, layer);
            // The layer at the bottom of its frame has none to merge into: that frame is passed by.
            return !merged && merged.error() == EditError::NothingBelow ? EditResult<>::failure(EditError::NoChange) : merged;
        };
    } else if (turn != std::end(kTurns)) {
        op = [turn = turn->turn](DocumentState& t, LayerId layer) { return transform_edits::moveLayerExactly(t, layer, turn); };
    } else if (spec != allEffects().end()) {
        effect = [this, d, kind = spec->kind](EffectController::FramesApply apply) { m_effects->runOnFrames(kind, d, std::move(apply)); };
    } else if (filter != m_plugins.filters.end()) {
        effect = [this, d, f = *filter](EffectController::FramesApply apply) { m_effects->runFilterOnFrames(f, d, std::move(apply)); };
    } else {
        return false;
    }
    commitTransform();
    const LayerNode* current = d->currentLayer();
    if (!current)
        return true;
    const QString layerName = current->props.name;
    const std::vector<FrameCell> passedBy = animation_ops::framesWithout(d->state(), frames, layerName);
    if (passedBy.size() == frames.size()) {
        showError(tr("None of the selected frames has a layer named %1.").arg(layerName));
        return true;
    }
    if (!confirmOnFrames(name, frames, passedBy, layerName, false))
        return true;
    const auto change = [this, d, frames, count, layerName, doing](const QString& title,
                                                                   const std::function<EditResult<>(DocumentState&, LayerId)>& edit) {
        report(withFrameProgress(this, title, doing, count, [&](const Document::FrameProgress& p) {
            return d->changeNamedLayers(title, frames, layerName, edit, p);
        }));
    };
    if (op) {
        change(name, op);
    } else {
        effect([change](const EffectSettings& settings) {
            // The window's own events handled meanwhile, not the user's: a plugin's helper may ask the user (applyEffectAtOnce).
            const auto waiting = [] { QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents); };
            change(effectTitle(settings),
                   [settings, waiting](DocumentState& t, LayerId layer) { return applyEffectAtOnce(t, layer, settings, waiting); });
        });
    }
    return true;
}

// Duplicate Layer's key (Shift+D) while several frames are selected, when the command itself is greyed: it duplicates the frames,
// as with one frame chosen (decided 2026-12-15).
bool MainWindow::duplicatesFrames(QObject* watched, QEvent* e) {
    if (e->type() != QEvent::KeyPress || watched != QApplication::focusWidget() || !severalFramesSelected())
        return false;
    const auto& key = *static_cast<const QKeyEvent*>(e);
    QAction* duplicate = command(QStringLiteral("layer.copy"));
    const QKeySequence pressed(key.keyCombination());
    if (!duplicate || duplicate->isEnabled() ||
        !std::ranges::any_of(duplicate->shortcuts(), [&](const QKeySequence& k) { return k == pressed; }))
        return false;
    if (!key.isAutoRepeat())
        m_animation->duplicateFrames();
    return true;
}

// Decided 2026-12-15: using a tool on the canvas ends the several frames and keeps the one it shows; a key on the canvas that
// would change its current layer or selection (Ctrl or Alt with an arrow, an arrow with Move) does nothing while the frames are
// still selected, as the Layers panel is greyed then.
bool MainWindow::canvasWithSeveralFrames(QObject* watched, QEvent* e) {
    const auto* w = qobject_cast<const QWidget*>(watched);
    const bool onCanvas = w && (qobject_cast<const CanvasView*>(w) || qobject_cast<const CanvasView*>(w->parentWidget()));
    if (!onCanvas || !m_animation || !m_animation->timelineShown())
        return false;
    const QEvent::Type type = e->type();
    const bool press = type == QEvent::MouseButtonPress || type == QEvent::TabletPress || type == QEvent::TouchBegin;
    if (press && m_animation->panel()->strip()->selectedCells().size() > 1)
        m_animation->panel()->strip()->unpickFrames();
    if (type != QEvent::KeyPress || !severalFramesSelected())
        return false;
    const auto* key = static_cast<const QKeyEvent*>(e);
    const bool arrow = key->key() == Qt::Key_Left || key->key() == Qt::Key_Right || key->key() == Qt::Key_Up || key->key() == Qt::Key_Down;
    const bool changes = (key->modifiers() & (Qt::ControlModifier | Qt::AltModifier)) || m_tools->fixedTool() == FixedTool::Move;
    // Shift alone with an arrow is the frames' then (FrameStrip::extendSelection), the Move tool's large nudge or not.
    const bool extendsFrames = (key->modifiers() & ~Qt::KeypadModifier) == Qt::ShiftModifier;
    return arrow && changes && !extendsFrames;
}

void MainWindow::showBulkChange() {
    Document* d = m_tabs->currentDocument();
    if (!d || !severalFramesSelected())
        return;
    BulkChangeDialog dialog(bulkLayersOf(d->state(), selectedCells()), m_tools->color(), this);
    dialog.exec();  // its changes are still to come
}

}
