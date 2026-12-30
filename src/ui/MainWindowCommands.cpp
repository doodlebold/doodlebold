#include "ui/MainWindow.h"

#include "core/document/Document.h"
#include "core/io/FormatRegistry.h"
#include "core/options/AppOptions.h"
#include "core/tools/ToolBox.h"
#include "core/util/ProjectLinks.h"
#include "core/view/ViewText.h"
#include "platform/CrashReport.h"
#include "ui/CanvasSizeDialogs.h"
#include "ui/CanvasView.h"
#include "ui/DocumentTabs.h"
#include "ui/FileController.h"
#include "ui/FrameProgress.h"
#include "ui/LayerStylesDialog.h"
#include "ui/MenuSpec.h"
#include "ui/EffectController.h"
#include "core/effects/EffectSettings.h"
#include "core/effects/PluginFilter.h"
#include "ui/animation/AnimationController.h"
#include "ui/timelapse/TimelapseController.h"
#include "core/color/ColorAssets.h"
#include "ui/PanelCard.h"
#include "ui/panels/LayerPanel.h"
#include "ui/panels/ToolPanel.h"
#include "ui/panels/ToolParameters.h"
#include "ui/MemoryNotice.h"
#include "ui/UpdateNotice.h"
#include "ui/panels/ColorPanel.h"

#include <QAction>
#include <QActionGroup>
#include <QClipboard>
#include <QColorDialog>
#include <QDir>
#include <QDockWidget>
#include <QFileInfo>
#include <QGuiApplication>
#include <QLayout>
#include <QMenu>
#include <QMenuBar>
#include <QMimeData>
#include <QSignalBlocker>
#include <QStatusBar>
#include <QTimer>
#include <QUndoStack>
#include <QUrl>

#include <algorithm>
#include <array>
#include <utility>

namespace doodlebold {

namespace {

constexpr struct {
    const char* id;
    BackgroundMode mode;
} kBackgrounds[] = {
    {"canvas.background.transparencyColor", BackgroundMode::TransparencyColor},
    {"canvas.background.transparencyBlack", BackgroundMode::TransparencyBlack},
    {"canvas.background.transparencyWhite", BackgroundMode::TransparencyWhite},
    {"canvas.background.transparencyDarkChecker", BackgroundMode::TransparencyDarkChecker},
    {"canvas.background.transparencyBrightChecker", BackgroundMode::TransparencyBrightChecker},
    {"canvas.background.color", BackgroundMode::Color},
    {"canvas.background.black", BackgroundMode::Black},
    {"canvas.background.white", BackgroundMode::White},
};

constexpr std::array<const char*, 6> kExportExtensions = {"psd", "psb", "bmp", "jpg", "png", "tga"};

const DocumentFormat* exportFormat(const QString& extension) {
    for (const DocumentFormat* f : FormatRegistry::instance().writable())
        if (f->id() != QLatin1String("doodle") && f->extensions().contains(extension))
            return f;
    return nullptr;
}

// Most paths of the recent list fit a menu; a longer one keeps its end ("...pencil-ref.png").
QString recentLabel(int number, const QString& path) {
    constexpr int kMaxChars = 60;
    QString shown = QDir::toNativeSeparators(path);
    if (shown.size() > kMaxChars)
        shown = QStringLiteral("...") + shown.right(kMaxChars - 3);
    shown.replace(QLatin1Char('&'), QStringLiteral("&&"));
    return QStringLiteral("&%1 %2").arg(number % 10).arg(shown);
}

}

void MainWindow::bind(const QString& id, std::function<void()> run, Enable enable) {
    Binding b;
    b.run = std::move(run);
    b.enable = enable;
    m_bindings.insert(id, std::move(b));
}

void MainWindow::bindCheck(const QString& id, bool checked, std::function<void(bool)> toggled, Enable enable) {
    Binding b;
    b.toggled = std::move(toggled);
    b.checkedAtStart = checked;
    b.enable = enable;
    m_bindings.insert(id, std::move(b));
}

// A command that only moves the current canvas's view.
void MainWindow::bindView(const QString& id, std::function<void(CanvasView*)> move) {
    bind(id, [this, move = std::move(move)] { withCanvas(move); });
    m_bindings[id].movesOnlyView = true;
}

QAction* MainWindow::actionFor(std::string_view id) {
    const QString key = QString::fromUtf8(id.data(), static_cast<qsizetype>(id.size()));
    if (QAction* existing = m_actions.value(key))
        return existing;  // Select All sits in two menus and the quick bar shares Undo: one action
    const auto it = m_bindings.constFind(key);
    if (it == m_bindings.constEnd())
        return nullptr;
    auto* a = new QAction(this);
    a->setObjectName(key);
    if (it->movesOnlyView)
        CanvasView::markMovesOnlyView(a);
    if (it->toggled) {
        a->setCheckable(true);
        a->setChecked(it->checkedAtStart);
        connect(a, &QAction::toggled, this, it->toggled);
    } else {
        // With several frames selected, the Frames and Effects commands change them instead (MainWindowFrames.cpp).
        connect(a, &QAction::triggered, this, [this, key, run = it->run] {
            if (!runOnSelectedFrames(key))
                run();
        });
    }
    m_actions.insert(key, a);
    return a;
}

bool MainWindow::populate(const menu::Entry& entry, QMenu* menu) {
    if (entry.id == "file.recent") {
        connect(menu, &QMenu::aboutToShow, this, [this, menu] { rebuildRecentMenu(menu); });
        connect(m_files, &FileController::recentFilesChanged, menu, [this, menu] { rebuildRecentMenu(menu); });
        rebuildRecentMenu(menu);
        return true;
    }
    if (entry.id == "canvas.background")
        connect(menu, &QMenu::aboutToShow, this, &MainWindow::updateBackgroundMenu);
    return false;
}

void MainWindow::buildMenus() {
    registerFileCommands();
    registerEditCommands();
    registerCanvasCommands();
    registerAnimationCommands();
    registerLayerCommands();
    registerEffectCommands();
    registerSelectionCommands();
    registerViewCommands();
    registerWindowCommands();
    registerOtherCommands();
    registerKeyCommands();

    menu::Binder binder;
    binder.action = [this](const menu::Entry& e) { return actionFor(e.id); };
    binder.populate = [this](const menu::Entry& e, QMenu* m) { return populate(e, m); };
    binder.keyAction = [this](const menu::KeyCommand& k) { return actionFor(k.id); };
    menu::build(menuBar(), this, binder);
    watchLayerMenu();
    m_layers->setRowCommands({{command(QStringLiteral("layer.styles")), command(QStringLiteral("layer.copyStyles")),
                               command(QStringLiteral("layer.pasteStyles")), command(QStringLiteral("layer.clearStyles"))},
                              {command(QStringLiteral("layer.copyMask")), command(QStringLiteral("layer.pasteMask"))}},
                             {command(QStringLiteral("layer.rasterize"))});
    connect(m_layers, &LayerPanel::layersChosen, this, &MainWindow::updateCommandStates);
    connect(m_layers, &LayerPanel::stylesAsked, this, &MainWindow::showLayerStyles);

    for (QAction* top : menuBar()->actions())
        if (top->objectName() == QLatin1String("View")) {
            connect(top->menu(), &QMenu::aboutToShow, this, [this, menu = top->menu()] { rebuildViewList(menu); });
            CanvasView::markMovesOnlyView(top->menu());  // its other entries accept an open Quick Shape themselves
        }
    connect(QGuiApplication::clipboard(), &QClipboard::dataChanged, this, [this] {
        noteClipboard();
        updateCommandStates();
    });
    noteClipboard();
    updateCommandStates();
}

bool MainWindow::isEnabled(Enable e) const {
    Document* d = m_tabs->currentDocument();
    switch (e) {
    case Enable::Always: return true;
    case Enable::Document: return d != nullptr;
    case Enable::Selection: return d && d->selection().has_value();
    case Enable::CanUndo: return d && d->undoStack()->canUndo();
    case Enable::CanRedo: return d && d->undoStack()->canRedo();
    case Enable::Paste: return d && (m_clip.has_value() || m_clipboardHasImage);
    case Enable::SelectionOrFrames: return d && (d->selection().has_value() || framesChosenInTimeline());
    // Without a selection, Copy takes the chosen layers whole (MainWindow::copyOrCut). Not greyed while the layer is empty: painting
    // on it wouldn't tell the menu, and Ctrl+C would stay dead while the previous copy kept being pasted.
    case Enable::Copy: return d && d->currentLayer();
    case Enable::PasteOrFrames: return d && (m_clip.has_value() || m_clipboardHasImage || m_clipboardHasMask || framesChosenInTimeline());
    case Enable::Clipboard: return m_clip.has_value() || m_clipboardHasImage;
    case Enable::SeveralLayers: return d && d->frameLayerCount() > 1;
    case Enable::Recording: return d && d->isRecording();
    case Enable::SeveralFrames: return d && d->animation().isAnimation();
    case Enable::Deletable: return d && (d->frameLayerCount() > 1 || d->maskTarget());  // the mask goes, not the layer
    case Enable::LayerMask: return d && d->currentLayer() && d->currentLayer()->mask;
    case Enable::CopiedMask: return d && m_maskClip.has_value();
    case Enable::LayerStyles: return d && d->currentLayer() && d->currentLayer()->props.styles.shows();
    case Enable::ChosenLayerStyles:
        return d && std::ranges::any_of(m_layers->selectedLayers(), [d](LayerId id) {
                   const LayerNode* n = d->layer(id);
                   return n && n->props.styles.shows();
               });
    case Enable::CopiedStyles: return d && m_stylesClip;
    }
    return false;
}

void MainWindow::noteClipboard() {
    const QMimeData* outside = QGuiApplication::clipboard()->mimeData();
    m_clipboardHasImage = outside && clipboard::offersPicture(*outside, clipboard::systemPictureHere());
    m_clipboardHasMask = maskCopiedLast();
}

void MainWindow::updateCommandStates() {
    // While a timelapse replays only what does not edit stays usable: the commands that always are, and Export Timelapse ….
    for (auto it = m_actions.cbegin(); it != m_actions.cend(); ++it) {
        const Enable enable = m_bindings.value(it.key()).enable;
        const bool replayAllows = !isReplaying() || enable == Enable::Always || it.key() == QLatin1String("file.exportTimelapse");
        it.value()->setEnabled(replayAllows && isEnabled(enable));
    }
    if (QAction* record = m_actions.value(QStringLiteral("file.recordTimelapse"))) {
        const Document* d = m_tabs->currentDocument();
        const QSignalBlocker blocker(record);
        record->setChecked(d && d->isRecording() && !d->isRecordingPaused());
    }
    updateFrameMenus();
}

void MainWindow::watchDocument(Document* doc) {
    for (const QMetaObject::Connection& c : m_documentConnections)
        disconnect(c);
    m_documentConnections.clear();
    m_memoryNotice->watch(doc);
    if (doc) {
        const auto update = [this] { updateCommandStates(); };
        m_documentConnections = {
            connect(doc, &Document::selectionChanged, this, update),
            connect(doc, &Document::layersChanged, this, update),
            connect(doc, &Document::maskTargetChanged, this, update),
            connect(doc, &Document::currentLayerChanged, this, update),  // Copy Layer Mask: whether this one has a mask
            connect(doc, &Document::recordingChanged, this, update),
            connect(doc, &Document::animationChanged, this, update),
            connect(doc, &Document::animationChanged, this, &MainWindow::updateFrameStatus),
            connect(doc, &Document::currentFrameChanged, this, &MainWindow::updateFrameStatus),
            connect(doc, &Document::canvasResized, this, [this](const QSize& size) { m_toolPanel->parameters()->setCanvasSize(size); }),
            connect(doc->undoStack(), &QUndoStack::canUndoChanged, this,
                    [this, update](bool can) {
                        if (std::exchange(m_canUndo, can) != can)
                            update();
                    }),
            connect(doc->undoStack(), &QUndoStack::canRedoChanged, this, [this, update](bool can) {
                if (std::exchange(m_canRedo, can) != can)
                    update();
            })};
        m_canUndo = doc->undoStack()->canUndo();
        m_canRedo = doc->undoStack()->canRedo();
    }
    updateCommandStates();
}

void MainWindow::registerFileCommands() {
    bind("file.new", [this] { m_files->newDocument(); }, Enable::Always);
    bind("file.open", [this] { m_files->open(); }, Enable::Always);
    bind("file.save", [this] { withLayer([this](Document* d, LayerId) { m_files->save(d); }); });
    bind("file.saveAs", [this] { withLayer([this](Document* d, LayerId) { m_files->saveAs(d); }); });
    for (const char* extension : kExportExtensions)
        if (const DocumentFormat* format = exportFormat(QString::fromLatin1(extension)))
            bind(QStringLiteral("file.export.") + QString::fromLatin1(extension),
                 [this, format] { withLayer([this, format](Document* d, LayerId) { m_files->exportAs(d, *format); }); });
    bind("file.canvasFromClipboard", [this] { canvasFromClipboard(); }, Enable::Clipboard);
    bind("file.close", [this] { m_tabs->requestCloseTab(m_tabs->currentIndex()); });
    bind("file.quit", [this] { close(); }, Enable::Always);
    bind("file.timelapseReplay", [this] { startReplay(m_tabs->currentDocument()); }, Enable::Recording);
    bind("file.exportTimelapse", [this] { m_timelapse->exportTimelapse(m_tabs->currentDocument()); }, Enable::Recording);
    // Checked: the canvas records. Checking it on a canvas without a recording starts one (an old file, or a canvas made while
    // "Record new canvases" was off); unchecking pauses.
    bindCheck(
        "file.recordTimelapse", false,
        [this](bool on) {
            Document* d = m_tabs->currentDocument();
            if (!d)
                return;
            if (on && !d->isRecording()) {
                m_timelapse->startRecording(d);
            } else {
                m_timelapse->setPaused(d, !on);
            }
        },
        Enable::Document);
    bind("file.restartRecording", [this] { m_timelapse->restartRecording(m_tabs->currentDocument()); }, Enable::Recording);
    bind("file.deleteRecording", [this] { m_timelapse->deleteRecording(m_tabs->currentDocument()); }, Enable::Recording);
}

void MainWindow::rebuildRecentMenu(QMenu* menu) {
    menu->clear();
    int shown = 0;
    for (const QString& path : m_files->recentFiles()) {
        if (!QFileInfo::exists(path))
            continue;
        QAction* a = menu->addAction(recentLabel(++shown, path));
        a->setToolTip(path);
        a->setStatusTip(path);
        connect(a, &QAction::triggered, this, [this, path] { m_files->openFile(path); });
    }
    menu->menuAction()->setEnabled(shown > 0);
}

void MainWindow::registerEditCommands() {
    // Undo would replace the layer tree under a running stroke, so it waits until the pen is lifted.
    bind("edit.undo", [this] { withLayer([this](Document* d, LayerId) { report(d->undo()); }); }, Enable::CanUndo);
    bind("edit.redo", [this] { withLayer([this](Document* d, LayerId) { report(d->redo()); }); }, Enable::CanRedo);
    // Frames chosen in the timeline since the last click elsewhere are what Cut, Copy and Paste act on, wherever the keyboard went.
    bind("edit.cut", [this] { framesChosenInTimeline() ? m_animation->cutFrames() : copyOrCut(true); }, Enable::SelectionOrFrames);
    // With a mask as the target, Copy takes the whole mask (Copy Layer Mask); Paste pastes a mask while one was copied last.
    bind(
        "edit.copy",
        [this] {
            const Document* d = m_tabs->currentDocument();
            if (framesChosenInTimeline())
                m_animation->copyFrames();
            else if (d && d->maskTarget())
                copyLayerMask();
            else
                copyOrCut(false);
        },
        Enable::Copy);
    bind("edit.copyBounds", [this] { copyOrCut(false, true); }, Enable::Selection);
    bind(
        "edit.paste",
        [this] {
            if (framesChosenInTimeline())
                m_animation->pasteFrames();
            else if (maskCopiedLast())
                pasteLayerMask();
            else
                paste(false);
        },
        Enable::PasteOrFrames);
    bind("edit.pasteKeep", [this] { paste(true); }, Enable::Paste);
}

void MainWindow::registerCanvasCommands() {
    bind("canvas.background.specify", [this] { specifyBackgroundColor(); });
    bind("canvas.flipH", [this] {
        withLayer([this](Document* d, LayerId) {
            report(withFrameProgress(this, tr("Flip Horizontal"), tr("Flipping all %1 frames"), everyFrameCount(d->animation()),
                                     [d](const auto& p) { return d->reverseCanvas(true, p); }));
        });
    });
    bind("canvas.flipV", [this] {
        withLayer([this](Document* d, LayerId) {
            report(withFrameProgress(this, tr("Flip Vertical"), tr("Flipping all %1 frames"), everyFrameCount(d->animation()),
                                     [d](const auto& p) { return d->reverseCanvas(false, p); }));
        });
    });
    const auto refused = [this](const QString& why) { showError(why); };
    bind("canvas.size", [this, refused] { withLayer([&](Document* d, LayerId) { report(askCanvasSize(*d, this, refused)); }); },
         Enable::Document);
    bind("canvas.imageSize", [this, refused] { withLayer([&](Document* d, LayerId) { report(askImageSize(*d, this, refused)); }); },
         Enable::Document);
    bind(
        "canvas.trim",
        [this] {
            withLayer([this](Document* d, LayerId) {
                report(withFrameProgress(this, tr("Trim to Selection"), tr("Trimming all %1 frames"), everyFrameCount(d->animation()),
                                         [d](const auto& p) { return d->trimCanvas(p); }));
            });
        },
        Enable::Selection);
    bind(
        "canvas.rotateCCW",
        [this] {
            withLayer([this](Document* d, LayerId) {
                report(withFrameProgress(this, tr("Rotate 90° Left"), tr("Rotating all %1 frames"), everyFrameCount(d->animation()),
                                         [d](const auto& p) { return d->rotateCanvas(false, p); }));
            });
        },
        Enable::Document);
    bind(
        "canvas.rotateCW",
        [this] {
            withLayer([this](Document* d, LayerId) {
                report(withFrameProgress(this, tr("Rotate 90° Right"), tr("Rotating all %1 frames"), everyFrameCount(d->animation()),
                                         [d](const auto& p) { return d->rotateCanvas(true, p); }));
            });
        },
        Enable::Document);
    for (const auto& entry : kBackgrounds)
        bind(entry.id, [this, mode = entry.mode] { setCanvasBackground(mode); });
}

void MainWindow::updateBackgroundMenu() {
    const Document* d = m_tabs->currentDocument();
    for (const auto& entry : kBackgrounds)
        if (QAction* a = command(QString::fromLatin1(entry.id)))
            a->setChecked(d && d->background().mode == entry.mode);
}

void MainWindow::setCanvasBackground(BackgroundMode mode) {
    withLayer([this, mode](Document* d, LayerId) {
        CanvasBackground b = d->background();
        b.mode = mode;
        report(d->setBackground(b));
    });
}

// "Background Color…": sets the colour of the Color
// modes; if the canvas is not in one of them it switches to Color so that the choice shows.
void MainWindow::specifyBackgroundColor() {
    withLayer([this](Document* d, LayerId) {
        const QColor picked = QColorDialog::getColor(d->background().color, this, tr("Canvas Background Color"));
        if (!picked.isValid())
            return;
        CanvasBackground b = d->background();
        b.color = QColor(picked.red(), picked.green(), picked.blue());
        if (b.mode != BackgroundMode::Color && b.mode != BackgroundMode::TransparencyColor)
            b.mode = BackgroundMode::Color;
        report(d->setBackground(b));
    });
}

void MainWindow::registerLayerCommands() {
    bind("layer.newNormal", [this] { withLayer([this](Document* d, LayerId) { report(d->addLayer()); }); });
    bind("layer.newFolder", [this] {
        withLayer([this](Document* d, LayerId) {
            const auto ids = m_layers->selectedLayers();
            report(ids.size() > 1 ? d->addFolderHolding(ids) : d->addFolder());
        });
    });
    // Its key duplicates the frames chosen in the timeline instead; the menu's entry, the layer (decided 2026-12-15).
    bind("layer.copy", [this] {
        if (framesChosenInTimeline() && m_layerMenuPick != command(QStringLiteral("layer.copy"))) {
            m_animation->duplicateFrames();
            return;
        }
        withLayer([this](Document* d, LayerId id) {
            if (const auto ids = m_layers->selectedLayers(); ids.size() > 1) {
                const auto copies = d->duplicateLayers(ids);
                if (copies)
                    m_layers->selectLayers(copies.value());
                report(copies);
            } else {
                report(d->duplicateLayer(id));
            }
        });
    });
    bind(
        "layer.delete",
        [this] {
            withLayer([this](Document* d, LayerId id) {
                if (const auto ids = m_layers->selectedLayers(); ids.size() > 1)
                    report(d->deleteLayers(ids));
                else
                    report(d->maskTarget() ? d->deleteLayerMask(id) : d->deleteLayer(id));
            });
        },
        Enable::Deletable);
    bind("layer.copyMask", [this] { copyLayerMask(); }, Enable::LayerMask);
    bind("layer.pasteMask", [this] { pasteLayerMask(); }, Enable::CopiedMask);
    bind("layer.styles", [this] { showLayerStyles(); });
    bind(
        "layer.copyStyles",
        [this] {
            withLayer([this](Document* d, LayerId id) {
                m_stylesClip = d->layer(id)->props.styles;
                updateCommandStates();
            });
        },
        Enable::LayerStyles);
    bind(
        "layer.pasteStyles",
        [this] {
            withCanvas([this](CanvasView* c) {
                c->commitTransform();
                report(c->document()->pasteLayerStyles(m_layers->selectedLayers(), m_stylesClip));
            });
        },
        Enable::CopiedStyles);
    bind(
        "layer.clearStyles",
        [this] {
            withCanvas([this](CanvasView* c) {
                c->commitTransform();
                report(c->document()->clearLayerStyles(m_layers->selectedLayers()));
            });
        },
        Enable::ChosenLayerStyles);
    bind("layer.erase", [this] {
        // Frames chosen in the timeline since the last click elsewhere are what Delete deletes, wherever the keyboard went.
        if (deleteInTimeline())
            return;
        withLayer([this](Document* d, LayerId id) {
            if (const auto ids = m_layers->selectedLayers(); ids.size() > 1)
                report(d->clearLayers(ids));
            else
                report(d->clearLayer(id));
        });
    });
    // Rasterize: a text layer, or one with layer styles, becomes an ordinary layer with the same pixels.
    bind("layer.rasterize", [this] { withLayer([this](Document* d, LayerId id) { report(d->rasterizeLayer(id)); }); });
    bind(
        "layer.merge",
        [this] {
            withLayer([this](Document* d, LayerId id) {
                if (const auto ids = m_layers->selectedLayers(); ids.size() > 1)
                    report(d->mergeLayers(ids));
                else if (d->layer(id)->isFolder())  // a folder chosen alone collapses into one layer (layer_ops::mergeLayers)
                    report(d->mergeLayers({id}));
                else
                    report(d->mergeDown(id));
            });
        },
        Enable::SeveralLayers);
    bind(
        "layer.transferDown", [this] { withLayer([this](Document* d, LayerId id) { report(d->transferDown(id)); }); },
        Enable::SeveralLayers);
    bind("layer.mergeVisible", [this] { withLayer([this](Document* d, LayerId) { report(d->mergeVisible()); }); });
    bind("layer.flatten", [this] { withLayer([this](Document* d, LayerId) { report(d->flattenImage()); }); });
    bind("layer.fill", [this] {
        withCanvas([this](CanvasView* c) { report(c->document()->fillLayer(c->document()->currentLayerId(), m_tools->color())); });
    });
    bind("layer.transform", [this] {
        m_tools->setFixedTool(FixedTool::Marquee);
        withCanvas([](CanvasView* c) { c->beginTransform(); });
    });
    bind("layer.flipH", [this] { applyTurn(transform::Turn::FlipHorizontal); });
    bind("layer.flipV", [this] { applyTurn(transform::Turn::FlipVertical); });
    bind("layer.rotateCCW", [this] { applyTurn(transform::Turn::CounterClockwise); });
    bind("layer.rotateCW", [this] { applyTurn(transform::Turn::Clockwise); });
    bind("layer.bulkChange", [this] { showBulkChange(); });
}

// The Layer Styles dialog on the current layer: the canvas shows its values as they change, and nothing is kept before OK, one undo step.
void MainWindow::showLayerStyles() {
    CanvasView* canvas = m_tabs->currentCanvas();
    if (!canvas)
        return;
    m_animation->stop();  // the playhead would leave the layer under the dialog
    canvas->commitTransform();
    Document* doc = canvas->document();
    if (doc->isPainting()) {
        showRefusal(EditError::StrokeInProgress);
        return;
    }
    const LayerId id = doc->reachLayer(doc->currentLayerId());
    if (doc->onBlock(id)) {
        showRefusal(EditError::InComposite);
        return;
    }
    const LayerNode* layer = doc->layer(id);
    if (!layer)
        return;
    std::vector<LayerId> ids = m_layers->selectedLayers();
    if (std::ranges::find(ids, id) == ids.end())
        ids = {id};
    const LayerStylesRef& styles = layer->props.styles;
    auto* dialog = new LayerStylesDialog(layer->props.name, styles ? *styles : LayerStyles(), doc->globalLight(), m_brushResources, this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &LayerStylesDialog::changed, canvas, [canvas, dialog, ids] {
        canvas->showInViewFirst();
        if (dialog->isPreviewOn())
            canvas->document()->previewLayerStyles(ids, dialog->stylesBefore(), dialog->styles(), dialog->light());
        else
            canvas->document()->endStylesPreview();
    });
    connect(dialog, &LayerStylesDialog::refused, this, &MainWindow::showError);
    connect(dialog, &QDialog::rejected, canvas, [canvas] {
        canvas->showInViewFirst();
        canvas->document()->endStylesPreview();
    });
    connect(dialog, &QDialog::accepted, canvas, [this, canvas, dialog, ids] {
        Document* d = canvas->document();
        const LayerStyles from = dialog->stylesBefore(), to = dialog->styles();
        const int light = dialog->light();
        canvas->showInViewFirst();
        report(withFrameProgress(this, tr("Layer Styles"), tr("Changing the light on all %1 frames"), everyFrameCount(d->animation()),
                                 [&](const auto& p) { return d->applyLayerStyles(ids, from, to, light, p); }));
        d->endStylesPreview();  // where nothing was changed, or refused
    });
    dialog->open();  // window-modal, and the event loop keeps running
}

// Effects: each entry changes the current layer, or only the selection when there is one.
void MainWindow::registerEffectCommands() {
    m_effects = new EffectController(
        this,
        [this] {
            const CanvasView* c = m_tabs->currentCanvas();
            return c ? c->visibleDocumentArea().boundingRect().toAlignedRect() : QRect();
        },
        this);
    connect(m_effects, &EffectController::refused, this, [this](EditError e) { showRefusal(e); });
    connect(m_effects, &EffectController::message, this, &MainWindow::showError);
    for (const EffectSpec& spec : allEffects())
        bind(QString::fromLatin1(spec.id),
             [this, kind = spec.kind] { withLayer([this, kind](Document* d, LayerId) { m_effects->run(kind, d); }); });
}

namespace {

// A plugin's text as a menu's: its & shown, not taken as the entry's key.
QString menuText(QString text) {
    return text.replace(QLatin1Char('&'), QStringLiteral("&&"));
}

}

// The plugin's name, and its file's in brackets when another plugin loaded has that name too: each has a submenu of its own.
QString MainWindow::filterMenuTitle(const PluginFilter& filter) const {
    const auto namesake = [&](const std::shared_ptr<const PluginFilter>& other) {
        return other->plugin() == filter.plugin() && other->pluginFile() != filter.pluginFile();
    };
    return std::ranges::any_of(m_plugins.filters, namesake) ? tr("%1 (%2)").arg(filter.plugin(), filter.pluginFile()) : filter.plugin();
}

QString MainWindow::filterCommandId(const PluginFilter& filter) {
    // Dots too, so the two parts can't run into each other; nor can a slash, which a settings key takes as a group.
    const auto part = [](const QString& text) { return QString::fromLatin1(QUrl::toPercentEncoding(text, {}, ".")); };
    return QStringLiteral("effects.plugin.%1.%2").arg(part(filter.plugin()), part(filter.id()));
}

// The loaded plugins' filters at the bottom of Effects, after a separator: a submenu for each plugin with an entry for each of its
// filters, "…" where it opens a dialog. They are commands as the menu's own are (filterCommandId), so they follow the canvas's
// state, and take the keys the user gave them in Options › Keys.
void MainWindow::showFilterMenus() {
    QMenu* effects = nullptr;
    for (QAction* top : menuBar()->actions())
        if (top->objectName() == QLatin1String("Effects"))
            effects = top->menu();
    if (!effects)
        return;
    for (const QString& id : std::as_const(m_filterCommands)) {
        delete m_actions.take(id);
        m_bindings.remove(id);
    }
    m_filterCommands.clear();
    for (QMenu* menu : m_filterMenus)
        delete menu;
    m_filterMenus.clear();
    delete m_filterSeparator;
    m_filterSeparator = nullptr;
    if (m_plugins.filters.empty())
        return;
    m_filterSeparator = effects->addSeparator();
    const QMap<QString, QList<QKeySequence>> savedKeys = key_settings::load();
    QString plugin, file;  // the submenu being filled: one for each plugin, told apart by file as well as name
    for (std::size_t i = 0; i < m_plugins.filters.size(); ++i) {
        const std::shared_ptr<const PluginFilter> filter = m_plugins.filters[i];
        if (m_filterMenus.empty() || filter->plugin() != plugin || filter->pluginFile() != file) {
            plugin = filter->plugin();
            file = filter->pluginFile();
            auto* menu = new QMenu(menuText(filterMenuTitle(*filter)), effects);
            menu->setObjectName(QStringLiteral("effectsPluginMenu"));
            effects->addMenu(menu);
            m_filterMenus.push_back(menu);
        }
        const QString id = filterCommandId(*filter);
        bind(id, [this, filter] { withLayer([this, filter](Document* d, LayerId) { m_effects->runFilter(filter, d); }); });
        const QByteArray name = id.toUtf8();
        QAction* action = actionFor(std::string_view(name.constData(), std::size_t(name.size())));
        action->setText(menuText(filter->name()) + (filter->settings().empty() ? QString() : QStringLiteral("…")));
        if (const auto keys = savedKeys.constFind(id); keys != savedKeys.cend())
            menu::setKeys(action, id, *keys);
        m_filterMenus.back()->addAction(action);
        m_filterCommands << id;
    }
    m_menuNotes.reset();  // the new filters' entries get the notes too
    updateCommandStates();
}

void MainWindow::registerSelectionCommands() {
    bind("selection.all", [this] { withLayer([this](Document* d, LayerId) { report(d->selectAll()); }); });
    bind("selection.deselect", [this] { withLayer([this](Document* d, LayerId) { report(d->deselect()); }); }, Enable::Selection);
    bind(
        "selection.invert",
        [this] {
            withLayer([this](Document* d, LayerId) {
                if (!d->selection())
                    showError(tr("There is no selection to invert."));
                else
                    report(d->invertSelection());
            });
        },
        Enable::Selection);
    bind("selection.dilate", [this] { showGrowDialog(true); }, Enable::Selection);
    bind("selection.erode", [this] { showGrowDialog(false); }, Enable::Selection);
    bind("selection.dilate1", [this] { withLayer([this](Document* d, LayerId) { report(d->dilateSelection(1)); }); }, Enable::Selection);
    bind("selection.erode1", [this] { withLayer([this](Document* d, LayerId) { report(d->erodeSelection(1)); }); }, Enable::Selection);
    bindCheck("selection.show", true, [this](bool shown) {
        for (int i = 0; i < m_tabs->count(); ++i)
            if (CanvasView* c = m_tabs->canvasAt(i))
                c->setSelectionVisible(shown);
    });
}

void MainWindow::registerViewCommands() {
    // Arrow-key scrolling lives in CanvasView, so lists and spin boxes keep their arrows. Zoom In/Out go about the view
    // centre; the keys of the same names "at Cursor Position" (registerKeyCommands) about the pointer.
    bind("view.close", [this] { m_tabs->requestCloseTab(m_tabs->currentIndex()); });
    bind("view.closeAll", [this] { m_tabs->requestCloseAll(); });
    bindView("view.zoomIn", [](CanvasView* c) { c->zoomStep(1, c->viewCentre()); });
    bindView("view.zoomOut", [](CanvasView* c) { c->zoomStep(-1, c->viewCentre()); });
    bindView("view.rotateCCW", [](CanvasView* c) { c->rotateBy(-CanvasView::kRotateStepDeg); });
    bindView("view.rotateCW", [](CanvasView* c) { c->rotateBy(CanvasView::kRotateStepDeg); });
    bindView("view.scale100", [](CanvasView* c) { c->actualPixels(); });
    bindView("view.fit", [](CanvasView* c) { c->fitToWindow(); });
    bindView("view.resetPosition", [this](CanvasView* c) { c->resetPosition(m_options->values().fitOnResetPosition); });
    bindView("view.resetAngle", [](CanvasView* c) { c->resetAngle(); });
    bindView("view.flip", [](CanvasView* c) { c->toggleFlip(); });
}

void MainWindow::rebuildViewList(QMenu* viewMenu) {
    qDeleteAll(m_viewListActions);
    m_viewListActions.clear();
    if (m_tabs->count() > 0) {
        QAction* separator = viewMenu->addSeparator();  // deleted with the entries below: it belongs to the list
        m_viewListActions.push_back(separator);
    }
    for (int i = 0; i < m_tabs->count(); ++i) {
        const CanvasView* c = m_tabs->canvasAt(i);
        const QString name = QString(c->document()->displayName()).replace(QLatin1Char('&'), QStringLiteral("&&"));
        auto* a = new QAction(QStringLiteral("%1 %2 (%3)").arg(i + 1).arg(name, view_text::zoomText(c->zoom())), viewMenu);
        a->setCheckable(true);
        a->setChecked(i == m_tabs->currentIndex());
        connect(a, &QAction::triggered, this, [this, i] {
            withCanvas([](CanvasView* current) { current->acceptShape(); });
            m_tabs->setCurrentIndex(i);
        });
        viewMenu->addAction(a);
        m_viewListActions.push_back(a);
    }
}

void MainWindow::registerWindowCommands() {
    for (const Panel& p : m_panels)
        bindCheck(QStringLiteral("window.show.") + p.id, p.shownAtStart, [this](bool) { applyPanelVisibility(); });
    const std::array<std::pair<const char*, color::SliderMode>, 2> modes = {
        {{"window.hsv.hsv", color::SliderMode::Hsv}, {"window.hsv.hsl", color::SliderMode::Hsl}}};
    for (const auto& [id, mode] : modes)
        bind(id, [this, mode] { m_colorAssets->setSliderMode(mode); }, Enable::Always);
    const std::array<std::pair<const char*, SwatchSize>, 3> sizes = {{{"window.swatches.small", SwatchSize::Small},
                                                                      {"window.swatches.middle", SwatchSize::Middle},
                                                                      {"window.swatches.large", SwatchSize::Large}}};
    for (const auto& [id, size] : sizes)
        bind(id, [this, size] { m_colorAssets->setSwatchSize(size); }, Enable::Always);
    bindCheck("window.colorToolRight", false, [this](bool) { arrangeDocks(); });
    bindCheck("window.navigatorLayerRight", false, [this](bool) { arrangeDocks(); });
    bind("window.resetPanelLayout", [this] { resetPanelLayout(); }, Enable::Always);
    bindCheck("window.fullScreen", false, [this](bool on) { on ? showFullScreen() : showNormal(); });
    bindCheck("window.showAll", true, [this](bool) { applyPanelVisibility(); });
}

void MainWindow::resetPanelLayout() {
    for (const char* id : {"window.colorToolRight", "window.navigatorLayerRight"})
        if (QAction* side = command(QString::fromLatin1(id))) {
            const QSignalBlocker once(side);  // one arrangement below, not one for each side
            side->setChecked(false);
        }
    for (const char* id : {"window.show.navigatorPanel", "window.show.colorPanel", "window.show.toolPanel", "window.show.layerPanel"})
        if (QAction* shown = command(QString::fromLatin1(id)))
            shown->setChecked(true);
    openAllColumns();
    m_docksArranged = false;  // the first sizes, not the ones the panels have now
    arrangeDocks();
}

// The colour dock is never taller than its views (the card's largest height is the panel's plus its chrome) and takes
// their height when they change; a set of views seen before gets back the sizes it had (m_colorLayouts). arrangeDocks
// gives it its first height. The dock is wide enough for the circle (it only grows: the column stays as wide as the
// user made it).
void MainWindow::fitColorDock() {
    if (!m_colorDock || !m_colorDock->isVisible())
        return;
    // The card's new largest height, up to the window's layout (a queued layout pass takes a few turns of the event
    // loop).
    const auto relayout = [this] {
        for (QLayout* l : {m_colorDock->widget()->layout(), m_colorDock->layout(), layout()})
            l->activate();
    };
    const QSize chrome = static_cast<PanelCard*>(m_colorDock->widget())->chrome();
    const int views = colorViewsShown();
    const std::vector<QSize> before = m_colorLayouts.value(views);
    m_colorViews = views;
    // Again once the layout has taken the panel's new limits (until then a shrinking panel's old least height holds).
    const auto apply = [this, before, chrome, relayout] {
        relayout();
        if (!before.empty())
            setDockSizes(before);
        else
            setColorDockHeight(m_colorPanel->preferredHeight() + chrome.height());
    };
    apply();
    QTimer::singleShot(0, this, apply);
    if (m_colorPanel->width() < m_colorPanel->preferredWidth())
        resizeDocks({m_colorDock}, {m_colorPanel->preferredWidth() + chrome.width()}, Qt::Horizontal);
}

// Given one dock of a column, Qt's resizeDocks moves it only part of the way there (about half), so a dock that grows by a
// view fell a few pixels short and showed a scroll bar. Given both docks of the column it sets them: the tool panel below
// takes the rest, down to its least height.
void MainWindow::setColorDockHeight(int height) {
    const bool toolsBelow = m_toolsDock->isVisible() && !m_toolsDock->isFloating() &&
                            dockWidgetArea(m_toolsDock) == dockWidgetArea(m_colorDock) && m_toolsDock->x() == m_colorDock->x();
    if (!toolsBelow) {
        resizeDocks({m_colorDock}, {height}, Qt::Vertical);
        return;
    }
    const int column = m_colorDock->height() + m_toolsDock->height();
    resizeDocks({m_colorDock, m_toolsDock}, {height, std::max(0, column - height)}, Qt::Vertical);
}

// The colour views shown (bit i: ColorView i), and which panels are shown and docked (from bit 8): a saved layout is
// only given back to the same panels, so it never shows or docks a panel the user changed since.
int MainWindow::colorViewsShown() const {
    int views = 0;
    for (int i = 0; i < kColorViewCount; ++i)
        if (m_colorPanel->view(ColorView(i))->isVisibleTo(m_colorPanel))
            views |= 1 << i;
    int bit = 8;
    for (const QDockWidget* d : {m_navigatorDock, m_colorDock, m_toolsDock, m_layersDock}) {
        views |= (d->isHidden() ? 1 : 0) << bit++;
        views |= (d->isFloating() ? 1 : 0) << bit++;
    }
    return views;
}

void MainWindow::bindColorPanel() {
    connect(m_colorPanel, &ColorPanel::sizeWanted, this, &MainWindow::fitColorDock, Qt::QueuedConnection);
    // Only when the set of views changes: a second fit of the same set (a view that settles a moment later) would keep its
    // half-fitted sizes and give them back.
    connect(m_colorPanel, &ColorPanel::heightChanging, this, [this] {
        if (!m_colorDock || m_colorDock->isFloating() || !m_colorDock->isVisible())
            return;
        if (m_colorViews >= 0 && m_colorViews != colorViewsShown() && !m_colorLayouts.contains(m_colorViews))
            m_colorLayouts.insert(m_colorViews, dockSizes());
    });
    for (int i = 0; i < kColorViewCount; ++i)
        if (QAction* a = command(QStringLiteral("window.show.") + ColorPanel::viewId(ColorView(i))))
            m_colorPanel->bindToggle(ColorView(i), a);
    const auto syncRadios = [this] {
        const char* mode = m_colorAssets->sliderMode() == color::SliderMode::Hsl ? "window.hsv.hsl" : "window.hsv.hsv";
        const char* size = m_colorAssets->swatchSize() == SwatchSize::Small    ? "window.swatches.small"
                           : m_colorAssets->swatchSize() == SwatchSize::Middle ? "window.swatches.middle"
                                                                               : "window.swatches.large";
        for (const char* id : {mode, size})
            if (QAction* a = command(QString::fromLatin1(id)))
                a->setChecked(true);
    };
    connect(m_colorAssets, &ColorAssets::optionsChanged, this, syncRadios);
    syncRadios();
}

void MainWindow::applyPanelVisibility() {
    const QAction* all = command(QStringLiteral("window.showAll"));
    const bool allShown = !all || all->isChecked();
    for (const Panel& p : m_panels) {
        const QAction* shown = command(QStringLiteral("window.show.") + p.id);
        p.widget->setVisible(allShown && (!shown || shown->isChecked()));
    }
    QTimer::singleShot(0, this, [this] {
        if (m_colorPanel)
            m_colorPanel->fitHeight();
    });
}

void MainWindow::registerOtherCommands() {
    bind("other.options", [this] { showOptions(); }, Enable::Always);
    bind("other.tabletDiagnostics", [this] { showTabletDiagnostics(); }, Enable::Always);
    bind("other.aboutDoodlebold", [this] { showAbout(); }, Enable::Always);
    bind("other.reportBug", [] { links::open(links::bugReportUrl(links::systemFacts())); }, Enable::Always);
    bind("other.checkForUpdates", [this] { m_updateNotice->checkNow(); }, Enable::Always);
    bind("other.crashReport", [this] { showCrashReport(crash_report::lastReport(), false); }, Enable::Always);
}

void MainWindow::registerKeyCommands() {
    const auto toolKey = [this](const char* id, ToolType type) {
        bind(
            id,
            [this, type] {
                if (!m_tools->selectToolOfType(type))
                    showError(tr("There is no %1 tool in the tool tray.").arg(toolTypeName(type)));
            },
            Enable::Always);
    };
    toolKey("tool.pencil", ToolType::Pencil);
    toolKey("tool.brush", ToolType::Brush);
    // C is shared: it cycles through the Water Color and Pixel Pen tools.
    bind(
        "tool.waterColor",
        [this] {
            if (!m_tools->selectToolOfTypes({ToolType::WaterColor, ToolType::PixelArtPen}))
                showError(tr("There is no %1 tool in the tool tray.").arg(toolTypeName(ToolType::WaterColor)));
        },
        Enable::Always);
    toolKey("tool.eraser", ToolType::Eraser);
    // A tray without Selection Pen / Eraser (a tool set saved before they existed) gets one.
    bind("tool.selectionPen", [this] { m_tools->selectOrCreateToolOfType(ToolType::SelectionPen); }, Enable::Always);
    bind("tool.selectionEraser", [this] { m_tools->selectOrCreateToolOfType(ToolType::SelectionEraser); }, Enable::Always);
    bind("tool.cloneStamp", [this] { m_tools->selectOrCreateToolOfType(ToolType::Clone); }, Enable::Always);
    for (const auto& [id, type] :
         {std::pair{"tool.marker", ToolType::Marker}, std::pair{"tool.pixelArtPen", ToolType::PixelArtPen},
          std::pair{"tool.blur", ToolType::Blur}, std::pair{"tool.smudge", ToolType::Smudge}, std::pair{"tool.bucket", ToolType::Bucket}})
        bind(id, [this, type] { m_tools->selectOrCreateToolOfType(type); }, Enable::Always);
    for (const auto& [id, fixed] : {std::pair{"tool.text", FixedTool::Text}, std::pair{"tool.move", FixedTool::Move},
                                    std::pair{"tool.zoom", FixedTool::Zoom}, std::pair{"tool.rotate", FixedTool::Rotate},
                                    std::pair{"tool.hand", FixedTool::Hand}, std::pair{"tool.eyedropper", FixedTool::Eyedropper}})
        bind(id, [this, fixed] { m_tools->setFixedTool(fixed); }, Enable::Always);
    bind("tool.marquee", [this] { m_tools->setFixedTool(FixedTool::Marquee); }, Enable::Always);
    bind("tool.lasso", [this] { m_tools->setFixedTool(FixedTool::Lasso); }, Enable::Always);
    bind("tool.wand", [this] { m_tools->setFixedTool(FixedTool::MagicWand); }, Enable::Always);
    bind("color.exchange", [this] { m_tools->exchangeColors(); }, Enable::Always);
    bind("color.transparent", [this] { m_tools->setTransparent(!m_tools->transparent()); }, Enable::Always);
    bind("brush.sizePrevious", [this] { m_tools->stepSize(-1); }, Enable::Always);
    bind("brush.sizeNext", [this] { m_tools->stepSize(+1); }, Enable::Always);
    for (int percent = 10; percent <= 100; percent += 10)
        bind(
            QStringLiteral("brush.density%1").arg(percent),
            [this, percent] {
                BrushSettings s = m_tools->settings();
                s.density = percent;
                m_tools->setSettings(s);
            },
            Enable::Always);

    bindView("view.zoomInAtCursor", [](CanvasView* c) { c->zoomStep(1, c->zoomAnchor()); });
    bindView("view.zoomOutAtCursor", [](CanvasView* c) { c->zoomStep(-1, c->zoomAnchor()); });
    bind("view.next", [this] { m_tabs->selectNextTab(); });
    bind("view.previous", [this] { m_tabs->selectPreviousTab(); });

    bind("layer.forward", [this] { withLayer([this](Document* d, LayerId id) { report(d->raiseLayer(id)); }); });
    bind("layer.backward", [this] { withLayer([this](Document* d, LayerId id) { report(d->lowerLayer(id)); }); });
    bind("layer.toFront", [this] { withLayer([this](Document* d, LayerId id) { report(d->layerToFront(id)); }); });
    bind("layer.toBack", [this] { withLayer([this](Document* d, LayerId id) { report(d->layerToBack(id)); }); });
    // Within the chosen frame's layers, as the Layers panel lists them: past its top or bottom is another track's.
    const auto selectInFrame = [](Document* d, LayerId next) {
        if (d->inChosenFrame(next))
            d->setCurrentLayer(next);
    };
    bind("layer.selectForward",
         [this, selectInFrame] { withLayer([&](Document* d, LayerId id) { selectInFrame(d, d->layers().above(id)); }); });
    bind("layer.selectBackward",
         [this, selectInFrame] { withLayer([&](Document* d, LayerId id) { selectInFrame(d, d->layers().below(id)); }); });
    bind("layer.selectMask", [this] { withLayer([](Document* d, LayerId) { d->setMaskTarget(!d->maskTarget()); }); });
}

}
