// The main window while several frames are selected in the timeline: the Layer menu becomes Frames, and its commands and the
// Effects menu's change every selected frame; the Selection menu is disabled. Also the Canvas menu's note that its whole-canvas
// commands change every frame of an animation.

#include "ui/MainWindow.h"

#include "core/document/Document.h"
#include "ui/DocumentTabs.h"
#include "ui/FrameProgress.h"
#include "ui/MenuSpec.h"
#include "ui/animation/AnimationController.h"
#include "ui/animation/FrameStrip.h"
#include "ui/animation/TimelinePanel.h"

#include <QAction>
#include <QLocale>
#include <QMenu>
#include <QMenuBar>

#include <algorithm>
#include <iterator>

namespace doodlebold {

namespace {

// The Canvas menu's commands that change the whole canvas, so every frame of an animation.
constexpr const char* kCanvasWide[] = {"canvas.size",  "canvas.imageSize", "canvas.trim",    "canvas.flipH",
                                       "canvas.flipV", "canvas.rotateCCW", "canvas.rotateCW"};
// Frames' commands greyed while several frames are selected: each makes, copies, removes, paints or transforms one layer of the
// frame on the canvas (decided 2026-12-14).
constexpr const char* kOneLayerCommands[] = {"layer.newNormal", "layer.newFolder",    "layer.copy",        "layer.delete",
                                             "layer.fill",      "layer.rasterize",    "layer.transferDown", "layer.transform"};
const QString kBulkChange = QStringLiteral("layer.bulkChange");

bool listed(const QString& id, const auto& ids) {
    return std::ranges::any_of(ids, [&id](const char* one) { return id == QLatin1String(one); });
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

int MainWindow::selectedFrameCount() const {
    return framesChosenInTimeline() ? static_cast<int>(m_animation->panel()->selectedFrames().size()) : 1;
}

bool MainWindow::severalFramesSelected() const {
    return selectedFrameCount() > 1;
}

void MainWindow::updateFrameMenus() {
    const Document* d = m_tabs->currentDocument();
    const QLocale locale;
    if (QMenu* canvas = topMenu(QStringLiteral("Canvas"))) {
        const bool animation = d && d->animation().isAnimation();
        const QString note = animation ? tr("Changes all %1 frames").arg(locale.toString(everyFrameCount(d->animation()))) : QString();
        forEachCommand(canvas, [&](QAction* a) {
            if (listed(a->objectName(), kCanvasWide))
                animation ? showNote(a, note) : showKeys(a);
        });
    }
    const bool several = severalFramesSelected();
    const QString note = tr("Changes %1 selected frames").arg(locale.toString(selectedFrameCount()));
    if (QMenu* layer = topMenu(QStringLiteral("Layer"))) {
        layer->menuAction()->setText(several ? tr("Frames") : tr("Layer"));
        forEachCommand(layer, [&](QAction* a) {
            if (a->objectName() == kBulkChange) {
                a->setVisible(several);
            } else if (listed(a->objectName(), kOneLayerCommands)) {
                if (several)
                    a->setEnabled(false);
            } else {
                several ? showNote(a, note) : showKeys(a);
            }
        });
    }
    if (QMenu* effects = topMenu(QStringLiteral("Effects")))
        forEachCommand(effects, [&](QAction* a) { several ? showNote(a, note) : showKeys(a); });
    // Disabled as a whole, its keys too: a selection is drawn on one frame. Ctrl+A in the timeline still selects every frame.
    if (QMenu* selection = topMenu(QStringLiteral("Selection"))) {
        selection->menuAction()->setEnabled(!several);
        if (several)
            forEachCommand(selection, [](QAction* a) { a->setEnabled(false); });
    }
}

void MainWindow::showBulkChange() {
}

}
