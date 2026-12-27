#include "ScreenshotSupport.h"
#include "core/animation/AnimationVideo.h"
#include "core/brush/BrushPack.h"
#include "core/brush/BrushResources.h"
#include "core/effects/PluginFilter.h"
#include "core/document/Document.h"
#include "core/effects/EffectSettings.h"
#include "core/input/TabletStats.h"
#include "core/io/PluginLoader.h"
#include "core/io/RecoveryStore.h"
#include "core/options/AppOptions.h"
#include "core/tools/ToolBox.h"
#include "ui/AboutDialog.h"
#include "ui/BulkChangeDialog.h"
#include "ui/CanvasSizeDialogs.h"
#include "ui/CrashReportDialog.h"
#include "ui/EffectDialog.h"
#include "ui/JpegQualityDialog.h"
#include "ui/LayerStylesDialog.h"
#include "ui/MainWindow.h"
#include "ui/MemoryNotice.h"
#include "ui/NewCanvasDialog.h"
#include "ui/OptionsDialog.h"
#include "ui/PackImportDialog.h"
#include "ui/PluginQuestions.h"
#include "ui/RecoveryController.h"
#include "ui/RecoveryDialog.h"
#include "ui/SelectionGrowDialog.h"
#include "ui/TabletDiagnosticsDialog.h"
#include "ui/Theme.h"
#include "ui/animation/AnimationDialogs.h"
#include "ui/timelapse/TimelapseDialogs.h"

#include <QAbstractButton>
#include <QAbstractScrollArea>
#include <QApplication>
#include <QCheckBox>
#include <QColorDialog>
#include <QFile>
#include <QFileDialog>
#include <QInputDialog>
#include <QLabel>
#include <QLayout>
#include <QListWidget>
#include <QMessageBox>
#include <QProgressDialog>
#include <QPushButton>
#include <QRadioButton>
#include <QScreen>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTextStream>
#include <QThread>
#include <QToolButton>
#include <QTimer>

#include <gtest/gtest.h>

#include <functional>
#include <memory>
#include <vector>

using namespace doodlebold;

// Every window and dialog Doodlebold opens, on the screen this run has at the UI size it draws at: does it fit the work area at
// the size it opens at and at its least size, is any part of it cut off, is any text cut short? It runs
// only when DOODLEBOLD_SCREEN_FIT names a file, and adds one row a window there; tools/screen_fit.py runs it on each screen of a
// list at each listed UI size and makes the table. It reports rather than fails: the table is the answer.
namespace {

constexpr int kSettleTurns = 12;  // event-loop turns for queued layouts to land
constexpr int kSettleTurnMs = 2;
constexpr int kMostNamed = 4;  // widgets named in a row's list of faults; the rest are counted

void settle() {
    for (int i = 0; i < kSettleTurns; ++i) {
        QCoreApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        QThread::msleep(kSettleTurnMs);
    }
}

// The screen's work area, as Doodlebold sees it (WindowFit). The offscreen screens tools/screen_fit.py makes are the work area of
// the screen they stand for: its height less the taskbar.
QRect workArea() {
    return QGuiApplication::primaryScreen()->availableGeometry();
}

bool fits(const QSize& size) {
    return size.width() <= workArea().width() && size.height() <= workArea().height();
}

QString nameOf(const QWidget* w) {
    if (!w->objectName().isEmpty() && !w->objectName().startsWith(QLatin1String("qt_")))
        return w->objectName();
    QString text;
    if (const auto* label = qobject_cast<const QLabel*>(w))
        text = label->text();
    else if (const auto* button = qobject_cast<const QAbstractButton*>(w))
        text = button->text();
    text = text.left(24).simplified();
    return QString::fromLatin1(w->metaObject()->className()) + (text.isEmpty() ? QString() : QStringLiteral(" \"%1\"").arg(text));
}

// A widget a scroll area shows part of is reached by scrolling: its own place inside the scrolled area is not cut off.
bool scrolledContent(const QWidget* w) {
    const QWidget* viewport = w->parentWidget();
    const auto* area = viewport ? qobject_cast<const QAbstractScrollArea*>(viewport->parentWidget()) : nullptr;
    return area && area->viewport() == viewport;
}

// A tool button showing only its icon: its text is its tip and its name, never drawn.
bool iconOnly(const QWidget* w) {
    const auto* tool = qobject_cast<const QToolButton*>(w);
    return tool && tool->toolButtonStyle() == Qt::ToolButtonIconOnly && !tool->icon().isNull();
}

struct Faults {
    QStringList clipped;  // a part reaching out of what holds it
    QStringList cutText;  // a label or button whose text is wider (or a wrapped one taller) than it is

    void add(const Faults& other, const QString& at) {
        for (const QString& c : other.clipped)
            if (!clipped.contains(c))
                clipped << c + at;
        for (const QString& c : other.cutText)
            if (!cutText.contains(c))
                cutText << c + at;
    }
};

Faults faultsIn(QWidget* window) {
    Faults f;
    for (QWidget* w : window->findChildren<QWidget*>()) {
        if (w->isWindow() || !w->isVisibleTo(window) || w->size().isEmpty() || scrolledContent(w))
            continue;
        const QWidget* parent = w->parentWidget();
        if (parent && !parent->rect().contains(w->geometry()))
            f.clipped << nameOf(w);
        if (const auto* label = qobject_cast<const QLabel*>(w); label && !label->text().isEmpty()) {
            const bool cut =
                label->wordWrap() ? label->heightForWidth(label->width()) > label->height() : label->sizeHint().width() > label->width();
            if (cut)
                f.cutText << nameOf(w);
        } else if (const auto* button = qobject_cast<const QAbstractButton*>(w); button && !button->text().isEmpty() && !iconOnly(w)) {
            // A check box or radio button asks for its mark and text; a push or tool button's own hint adds a least width and
            // padding, so there only the text itself counts.
            const bool marked = qobject_cast<const QCheckBox*>(w) || qobject_cast<const QRadioButton*>(w);
            const int needed = marked ? button->sizeHint().width() : button->fontMetrics().horizontalAdvance(button->text());
            if (needed > button->width())
                f.cutText << nameOf(w);
        }
    }
    return f;
}

QString list(const QStringList& names) {
    if (names.isEmpty())
        return QStringLiteral("-");
    QStringList shown = names.mid(0, kMostNamed);
    if (names.size() > kMostNamed)
        shown << QStringLiteral("+%1 more").arg(names.size() - kMostNamed);
    return shown.join(QStringLiteral("; "));
}

class Report {
public:
    explicit Report(const QString& path) : m_file(path) {
        if (m_file.open(QIODevice::Append | QIODevice::Text))
            m_out.setDevice(&m_file);
    }

    // The window as it opens; a window that resizes is checked again at its least size, and at the work area's size when it
    // opens larger (a desktop puts it there).
    void check(const QString& name, QWidget* window) {
        settle();
        const QSize opening = window->size();
        const QSize least = window->minimumSizeHint().expandedTo(window->minimumSize());
        Faults f = faultsIn(window);
        const bool resizes = window->minimumSize() != window->maximumSize();
        if (resizes && !fits(opening) && fits(least)) {
            window->resize(opening.boundedTo(workArea().size()));
            settle();
            f.add(faultsIn(window), QStringLiteral(" (in the work area)"));
        }
        if (resizes && least != opening) {
            window->resize(least);
            settle();
            f.add(faultsIn(window), QStringLiteral(" (at its least)"));
        }
        const QSize screen = QGuiApplication::primaryScreen()->size();
        m_out << screen.width() << 'x' << screen.height() << '\t' << Theme::uiSize() << '\t' << name << '\t'
              << (fits(opening) ? "fits" : "over") << '\t' << opening.width() << 'x' << opening.height() << '\t'
              << (fits(least) ? "fits" : "over") << '\t' << least.width() << 'x' << least.height() << '\t' << list(f.clipped) << '\t'
              << list(f.cutText) << '\n';
        m_out.flush();
        window->resize(opening);  // as it opened, for whatever is checked in it next
        settle();
    }

private:
    QFile m_file;
    QTextStream m_out;
};

// A question Doodlebold asks with exec(): checked while it shows, then answered No.
void checkAsked(Report& report, const QString& name, const std::function<void()>& ask) {
    QTimer::singleShot(0, [&report, name] {
        if (QWidget* box = QApplication::activeModalWidget()) {
            report.check(name, box);
            box->close();
        }
    });
    ask();
}

template <class Dialog> void checkDialog(Report& report, const QString& name, std::unique_ptr<Dialog> dialog) {
    dialog->show();
    report.check(name, dialog.get());
}

}

TEST(ScreenFit, EveryWindowAndDialog) {
    const QString path = qEnvironmentVariable("DOODLEBOLD_SCREEN_FIT");
    if (path.isEmpty())
        GTEST_SKIP() << "runs when DOODLEBOLD_SCREEN_FIT names the file for its rows (tools/screen_fit.py)";
    QTemporaryDir settings;
    QStandardPaths::setTestModeEnabled(true);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
    test::applyTheme();
    Report report(path);

    // The main window restarted after the UI size changed, maximised and not: its layout was saved at another size, and this
    // size has none of its own (MainWindow::layoutKey), so the window opens as at a first start, or maximised. Any size but this
    // run's will do: 100 %, or the largest when the run is at 100.
    const int runUiSize = Theme::uiSize();
    const int otherUiSize = runUiSize == AppOptions::kDefaultUiSize ? AppOptions::kMostUiSize : AppOptions::kDefaultUiSize;
    for (const bool maximised : {false, true}) {
        Theme::setUiSize(otherUiSize);
        test::applyTheme();
        {
            MainWindow before;
            if (maximised)
                before.showMaximized();
            else
                before.show();
            settle();
            before.close();  // saves the layout
        }
        Theme::setUiSize(runUiSize);
        test::applyTheme();
        MainWindow window;
        window.newDocument();
        window.show();
        report.check(maximised ? QStringLiteral("Main window (restart, maximised)") : QStringLiteral("Main window (restart)"),
                     &window);
    }
    AppOptions::settings().clear();

    // The main window, maximised in the work area as a desktop keeps it, with a canvas; and as it first opens, nothing saved.
    {
        MainWindow window;
        window.newDocument();
        window.show();
        report.check(QStringLiteral("Main window (first start)"), &window);
        window.setGeometry(workArea());
        settle();
        window.setGeometry(workArea());
        report.check(QStringLiteral("Main window (maximised)"), &window);
    }

    // Options, a page at a time, with the Resources page and a Plugins page of three plugins (one with long texts).
    {
        OptionsDialog dialog(AppOptions::Values{});
        QTemporaryDir brushes;
        BrushResourceLibrary library(brushes.filePath(QStringLiteral("brushes")));
        ToolBox tools;
        dialog.addResourcesPage(&library, &tools);
        io::FoundPlugin wordy{QStringLiteral("/plugins/libwordy.so"), QStringLiteral("aa11"), io::PluginChoice::Allowed};
        wordy.summary = io::PluginSummary{QStringLiteral("A plugin with a rather long name"),
                                          QStringLiteral("Opens and saves pictures in a format with a rather long description"),
                                          QStringLiteral("https://example.com/a/rather/long/link"),
                                          {}};
        dialog.addPluginsPage({wordy,
                               io::FoundPlugin{QStringLiteral("/plugins/libtwo.so"), QStringLiteral("bb22"), io::PluginChoice::Allowed},
                               io::FoundPlugin{QStringLiteral("/plugins/libthree.so"), QStringLiteral("cc33"), io::PluginChoice::Refused}});
        dialog.show();
        auto* pages = dialog.findChild<QListWidget*>(QStringLiteral("optionsPages"));
        for (int i = 0; pages && i < pages->count(); ++i) {
            pages->setCurrentRow(i);
            report.check(QStringLiteral("Options › %1").arg(pages->item(i)->text()), &dialog);
        }
    }

    // File and Canvas.
    checkDialog(report, QStringLiteral("New Canvas"),
                std::make_unique<NewCanvasDialog>(QStringLiteral("Untitled-1"), NewCanvasValues{}, defaultCanvasPresets()));
    checkDialog(report, QStringLiteral("Canvas presets"), std::make_unique<PresetListDialog>(defaultCanvasPresets(), NewCanvasValues{}));
    checkDialog(report, QStringLiteral("Canvas preset"), std::make_unique<PresetEditDialog>(CanvasPreset{}));
    checkDialog(report, QStringLiteral("JPEG Quality"),
                std::make_unique<JpegQualityDialog>(QImage(2000, 1500, QImage::Format_ARGB32_Premultiplied), ExportOptions{}, 72.0));
    checkDialog(report, QStringLiteral("Canvas Size"), std::make_unique<CanvasSizeDialog>(QSize(2000, 1500)));
    checkDialog(report, QStringLiteral("Image Size"), std::make_unique<ImageSizeDialog>(QSize(2000, 1500)));
    {
        RecoveryController recovery;
        LeftoverCanvas leftover;
        leftover.copies.push_back({QString(), RecoveryManifest{QStringLiteral("A canvas with a rather long name, never saved"), QString(),
                                                               QDateTime::currentDateTime()}});
        checkDialog(report, QStringLiteral("Recovery"), std::make_unique<RecoveryDialog>(&recovery, std::vector<LeftoverCanvas>{leftover}));
    }

    // Layer, Selection and Effects.
    checkDialog(report, QStringLiteral("Selection › Grow"), std::make_unique<SelectionGrowDialog>(true));
    checkDialog(report, QStringLiteral("Selection › Shrink"), std::make_unique<SelectionGrowDialog>(false));
    for (const EffectSpec& effect : allEffects())
        checkDialog(report, QStringLiteral("Effects › %1").arg(QString::fromUtf8(effect.title)),
                    std::make_unique<EffectDialog>(effect.kind, QSize(2000, 1500)));
    {
        // A plugin's filter with the most settings a filter may have, of every kind: the tallest effect dialog.
        std::vector<FilterSetting> settings;
        for (unsigned i = 0; i < DOODLEBOLD_MOST_FILTER_SETTINGS; ++i) {
            FilterSetting setting;
            setting.kind = i % 3 == 0 ? FilterSetting::Kind::Slider : i % 3 == 1 ? FilterSetting::Kind::Check : FilterSetting::Kind::Choice;
            setting.label = QStringLiteral("A setting with a long name %1").arg(i + 1);
            setting.maximum = 100;
            setting.choices = {QStringLiteral("First choice"), QStringLiteral("Second, longer choice")};
            settings.push_back(setting);
        }
        auto filter = std::make_shared<PluginFilter>(
            QStringLiteral("/plugins/libfilter.so"), QStringLiteral("libfilter.so"), QStringLiteral("filter"), QStringLiteral("A Plugin's Filter"),
            QStringLiteral("What the filter does, in a sentence."), 0, std::move(settings), PluginFilter::Run{});
        checkDialog(report, QStringLiteral("Effects › a plugin's filter"), std::make_unique<EffectDialog>(filter));
    }

    // The timeline and animation.
    {
        Animation animation;
        VideoInfo info;
        info.size = QSize(1920, 1080);
        info.fps = 24;
        info.seconds = 221.1;
        info.hasSound = true;
        // With its estimate's sentence, as it opens for a video FFmpeg reads (bytes a frame at each size: the store, the file).
        FrameCosts estimate;
        estimate.jpeg = {{3.7e6, 3.7e6}, {2.4e6, 2.2e6}, {1.8e6, 1.6e6}};
        estimate.lossless = estimate.jpeg;
        checkDialog(report, QStringLiteral("Add Video"),
                    std::make_unique<AddVideoDialog>(QStringLiteral("a rather long song's video, as it was (Official).mp4"), info,
                                                     animation, QSize(2000, 1125), nullptr, estimate));
        // Fit, whose summary has a sentence more.
        auto fit = std::make_unique<AddVideoDialog>(QStringLiteral("a rather long song's video, as it was (Official).mp4"), info,
                                                    animation, QSize(2000, 1125), nullptr, estimate);
        fit->setFollow(false);
        checkDialog(report, QStringLiteral("Add Video, fitted to the animation"), std::move(fit));
        checkDialog(report, QStringLiteral("New from File"),
                    std::make_unique<AddVideoDialog>(QStringLiteral("a rather long song's video, as it was (Official).mp4"), info,
                                                     animation, QSize(2000, 1125), nullptr, estimate, VideoInto::NewCanvas));
        // A GIF of 261 pictures at 30 fps (the approved mock's), a new canvas and added to one: no Sound, Splice or Frame cache, a Loop
        // for the new canvas.
        GifInfo gif;
        gif.size = QSize(480, 852);
        gif.delaysMs.assign(261, 30);
        for (std::size_t i = 2; i < gif.delaysMs.size(); i += 3)
            gif.delaysMs[i] = 40;
        gif.loopCount = -1;
        VideoInfo gifShown;
        gifShown.size = gif.size;
        gifShown.fps = gifFrameRate(gif);
        gifShown.seconds = gif.seconds();
        checkDialog(report, QStringLiteral("New from File, a GIF"),
                    std::make_unique<AddVideoDialog>(QStringLiteral("a rather long animated reaction, as it was (Official).gif"), gifShown,
                                                     animation, gif.size, nullptr, estimate, VideoInto::NewCanvas, &gif));
        checkDialog(report, QStringLiteral("Add Video, a GIF"),
                    std::make_unique<AddVideoDialog>(QStringLiteral("a rather long animated reaction, as it was (Official).gif"), gifShown,
                                                     animation, QSize(2000, 1125), nullptr, estimate, VideoInto::ThisCanvas, &gif));
        checkDialog(report, QStringLiteral("Onion Skin"), std::make_unique<OnionSkinDialog>(animation.view));
        checkDialog(report, QStringLiteral("Add Multiple Frames"), std::make_unique<AddFramesDialog>());
        checkDialog(report, QStringLiteral("Repeat Frames"), std::make_unique<RepeatFramesDialog>(16, 2));
    }
    {
        // As it opens, and with its most fields: Transform Layers, with a pattern and its hint.
        const std::vector<BulkLayer> layers = {{0, QStringLiteral("Lines"), {}},
                                               {1, QStringLiteral("walk.mp4 · 2"), {QStringLiteral("Video")}}};
        checkDialog(report, QStringLiteral("Bulk Change"), std::make_unique<BulkChangeDialog>(layers, QColor(Qt::black)));
        auto transform = std::make_unique<BulkChangeDialog>(layers, QColor(Qt::black));
        transform->setKind(BulkChangeKind::TransformLayers);
        transform->setTarget(BulkTarget::LayersInFoldersNamed, QStringLiteral("^Video"));
        checkDialog(report, QStringLiteral("Bulk Change, Transform Layers"), std::move(transform));
        // As it opens, and on its tallest page.
        checkDialog(report, QStringLiteral("Layer Styles"),
                    std::make_unique<LayerStylesDialog>(QStringLiteral("Lines"), LayerStyles(), LayerStyles::kDefaultLight, nullptr));
        LayerStyles bevelled;
        bevelled.bevel.on = true;
        checkDialog(report, QStringLiteral("Layer Styles, Bevel & Emboss"),
                    std::make_unique<LayerStylesDialog>(QStringLiteral("Lines"), bevelled, LayerStyles::kDefaultLight, nullptr));
    }

    // Timelapse.
    {
        Document doc(QSize(2000, 1500), Qt::white);
        doc.startRecording();
        checkDialog(report, QStringLiteral("Export Timelapse"),
                    std::make_unique<ExportTimelapseDialog>(doc.timelapse(), QStringLiteral("a canvas.doodle"), QString()));
        checkDialog(report, QStringLiteral("FFmpeg missing"), std::make_unique<FfmpegMissingDialog>(QStringLiteral("not found")));
    }

    // Window and Help.
    {
        TabletStats stats;
        checkDialog(report, QStringLiteral("Tablet Diagnostics"), std::make_unique<TabletDiagnosticsDialog>(&stats));
    }
    {
        AboutDialog about;
        about.show();
        report.check(QStringLiteral("About"), &about);
        if (auto* licences = about.findChild<QPushButton*>(QStringLiteral("aboutLicences"))) {
            licences->click();
            if (auto* notices = about.findChild<QDialog*>(QStringLiteral("noticesDialog")))
                report.check(QStringLiteral("Third-party licences"), notices);
        }
    }
    checkDialog(report, QStringLiteral("Crash report"),
                std::make_unique<CrashReportDialog>(
                    QStringLiteral("Doodlebold 0.1.4 crashed: signal 11\n#0 0x0000000000412345 in doodlebold::CanvasView::paintGL() "
                                   "(src/ui/CanvasView.cpp:1015)\n#1 0x00007f0000001234 in QOpenGLWidget::paintEvent(QPaintEvent*)"),
                    true));

    // Tools: brush packs.
    {
        BrushPack pack;
        pack.name = QStringLiteral("A Brush Pack with a Long Name");
        PackFolder blots = guessFolder(QStringLiteral("blotmap"));
        blots.pictures = {QStringLiteral("blotmap/a.png"), QStringLiteral("blotmap/b.png")};
        PackFolder textures = guessFolder(QStringLiteral("Textures"));
        textures.pictures = {QStringLiteral("Textures/t.png")};
        pack.folders = {blots, textures};
        pack.leftOut = {QStringLiteral("readme.txt")};
        checkDialog(report, QStringLiteral("Install brush pack"), std::make_unique<PackImportDialog>(pack));
    }

    // Questions and notices Doodlebold words itself.
    checkAsked(report, QStringLiteral("Load a plugin?"), [] {
        plugin_questions::askAboutNew(nullptr, QStringLiteral("/home/someone/.local/share/Doodlebold/plugins/libfilter.so"));
    });
    checkAsked(report, QStringLiteral("A plugin isn't answering"),
               [] { plugin_questions::keepWaitingFor(nullptr, QStringLiteral("Filter")); });
    checkAsked(report, QStringLiteral("A plugin crashed"), [] {
        plugin_questions::keepOffAfterCrash(nullptr, QStringLiteral("/home/someone/.local/share/Doodlebold/plugins/libfilter.so"));
    });
    {
        ToolBox tools;
        std::unique_ptr<QMessageBox> box(MemoryNotice::makeBox(MemoryNotice::Event{true, 3000, 1200, ToolType::Brush, 1500}, nullptr));
        box->show();
        report.check(QStringLiteral("Memory notice"), box.get());
    }
    {
        QWidget parent;
        OptionsDialog::tellUiSizeWaitsForARestart(&parent);
        if (auto* box = parent.findChild<QMessageBox*>(QStringLiteral("uiSizeRestartNotice")))
            report.check(QStringLiteral("UI size restart notice"), box);
    }

    // Qt's own dialogs Doodlebold opens (colour, file, name, progress, message boxes).
    checkDialog(
        report, QStringLiteral("Qt message box"),
        std::make_unique<QMessageBox>(QMessageBox::Warning, QStringLiteral("Close Canvas"),
                                      QStringLiteral("“A canvas with a rather long name.doodle” has unsaved changes. Save them before "
                                                     "closing?"),
                                      QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel));
    {
        auto input = std::make_unique<QInputDialog>();
        input->setLabelText(QStringLiteral("Name:"));
        checkDialog(report, QStringLiteral("Qt name"), std::move(input));
    }
    checkDialog(report, QStringLiteral("Qt progress"),
                std::make_unique<QProgressDialog>(QStringLiteral("Writing the timelapse …"), QStringLiteral("Cancel"), 0, 10));
    {
        auto colour = std::make_unique<QColorDialog>();
        colour->setOption(QColorDialog::DontUseNativeDialog);
        checkDialog(report, QStringLiteral("Qt colour"), std::move(colour));
    }
    {
        auto file = std::make_unique<QFileDialog>();
        file->setOption(QFileDialog::DontUseNativeDialog);
        checkDialog(report, QStringLiteral("Qt file"), std::move(file));
    }
}
