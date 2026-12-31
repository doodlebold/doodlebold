#include "core/options/AppOptions.h"
#include "core/paint/StrokeMemory.h"
#include "core/document/Document.h"
#include "core/selection/SelectionOps.h"
#include "core/io/FileIo.h"
#include "core/io/FormatRegistry.h"
#include "core/tools/ToolBoxStore.h"
#include "ui/CanvasView.h"
#include "ui/DocumentTabs.h"
#include "ui/FileController.h"
#include "ui/JpegQualityDialog.h"
#include "ui/NewCanvasDialog.h"
#include "ui/PointingTip.h"
#include "ui/PluginQuestions.h"
#include "ui/MainWindow.h"
#include "ScreenshotSupport.h"
#include "../unit/ShortName.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QRadioButton>
#include <QScrollBar>
#include <QToolButton>
#include <QDropEvent>
#include <QFile>
#include <QTimer>
#include <QImage>
#include <QMenuBar>
#include <QMimeData>
#include "core/util/AppIdentity.h"
#include <QSettings>
#include <QSpinBox>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTemporaryDir>
#include <QUndoStack>
#include <QUrl>

#include <gtest/gtest.h>

#include <memory>
#include <set>

using namespace doodlebold;

namespace {

class ScriptedFiles : public FileController {
public:
    using FileController::FileController;

    std::optional<NewCanvasAnswer> newAnswer;
    std::optional<NewCanvasRequest> lastNewRequest;
    int newAsked = 0;
    QStringList openAnswer;
    QString saveAnswer;
    QString saveFormat;
    QString exportAnswer;
    std::optional<ExportOptions> optionsAnswer{ExportOptions{}};
    int saveAsked = 0, optionsAsked = 0, exportAsked = 0;
    QStringList errors;
    QStringList notes;
    std::optional<ExportOptions> lastOptionsShown;

protected:
    std::optional<NewCanvasAnswer> askNewCanvas(const NewCanvasRequest& request) override {
        ++newAsked;
        lastNewRequest = request;
        return newAnswer;
    }
    QStringList askOpenPaths() override { return openAnswer; }
    QString askSavePath(const Document*, const DocumentFormat** chosen) override {
        ++saveAsked;
        *chosen = FormatRegistry::instance().byId(saveFormat);
        return saveAnswer;
    }
    QString askExportPath(const QString&, const DocumentFormat&) override {
        ++exportAsked;
        return exportAnswer;
    }
    std::optional<ExportOptions> askExportOptions(const DocumentFormat&, const DocumentContent&, const ExportOptions& initial) override {
        ++optionsAsked;
        lastOptionsShown = initial;
        return optionsAnswer;
    }
    void showError(const QString&, const QString& text) override { errors << text; }
    void showNotes(const QString&, const QStringList& n) override { notes << n; }
    bool askScaleDown(const QString&, const QString& what, QSize size) override {
        scaleDownAsked << QStringLiteral("%1 %2x%3").arg(what).arg(size.width()).arg(size.height());
        return scaleDownAnswer;
    }

    bool askCutLayers(const QString&, const QString& fileName, const QStringList& layers) override {
        cutAsked << QStringLiteral("%1: %2").arg(fileName, layers.join(QLatin1Char(',')));
        return cutAnswer;
    }

    bool askLostStyles(const QString&, const QString& fileName, const QStringList& layers) override {
        stylesAsked << QStringLiteral("%1: %2").arg(fileName, layers.join(QLatin1Char(',')));
        return stylesAnswer;
    }

public:
    bool stylesAnswer = false;
    QStringList stylesAsked;
    bool scaleDownAnswer = true;
    QStringList scaleDownAsked;
    bool cutAnswer = false;
    QStringList cutAsked;
};

class TestTabs : public DocumentTabs {
public:
    using DocumentTabs::DocumentTabs;
    UnsavedChoice choice = UnsavedChoice::Cancel;
    int asked = 0;

protected:
    UnsavedChoice askUnsaved(const Document*) override {
        ++asked;
        return choice;
    }
};

class FileUiTest : public testing::Test {
protected:
    void SetUp() override {
        QStandardPaths::setTestModeEnabled(true);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir.path());
        files = std::make_unique<ScriptedFiles>(&tabs, FormatRegistry::instance(), nullptr);
        QObject::connect(files.get(), &FileController::documentCreated, &tabs, [this](Document* d, bool) { tabs.addDocument(d); });
        QObject::connect(files.get(), &FileController::message, &tabs, [this](const QString& m) { messages << m; });
        tabs.setSaveHandler([this](Document* d) { return files->save(d); });
    }

    QString path(const char* name) const { return dir.filePath(QString::fromLatin1(name)); }
    Document* doc() const { return tabs.currentDocument(); }
    Document* paintedDocument(const QSize& size = QSize(90, 70)) {
        auto* d = new Document(size, QColor(240, 230, 220));
        tabs.addDocument(d);
        (void)d->fillLayer(d->currentLayerId(), QColor(10, 120, 200));
        return d;
    }

    QTemporaryDir dir, settingsDir;
    TestTabs tabs{nullptr};
    std::unique_ptr<ScriptedFiles> files;
    QStringList messages;
};

QImage solid(const QSize& size, const QColor& c) {
    QImage img(size, QImage::Format_RGBA8888);
    img.fill(c);
    return img;
}

}

namespace {

void type(QLineEdit* edit, const QString& text) {
    edit->setText(text);
    emit edit->textEdited(text);
}

void choose(QComboBox* combo, int index) {
    combo->setCurrentIndex(index);
    emit combo->activated(index);
}

QStringList itemTexts(const QComboBox* combo) {
    QStringList out;
    for (int i = 0; i < combo->count(); ++i)
        out << combo->itemText(i);
    return out;
}

const QString kTimes = QStringLiteral(" × ");

QLabel* labelNamed(const QWidget* w, const char* name) {
    return w->findChild<QLabel*>(QString::fromLatin1(name));
}

void waitUntilIdle(const JpegQualityDialog& dlg) {
    QElapsedTimer timer;
    timer.start();
    while (!dlg.isIdle() && timer.elapsed() < 10000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    ASSERT_TRUE(dlg.isIdle());
}

QImage detailedCanvas(const QSize& size = QSize(256, 256)) {
    QImage img(size, QImage::Format_RGB888);
    img.fill(Qt::white);
    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(Qt::red, 18, Qt::SolidLine, Qt::RoundCap));
    p.drawLine(30, 40, 226, 226);
    p.setPen(QPen(Qt::blue, 18, Qt::SolidLine, Qt::RoundCap));
    p.drawLine(226, 30, 30, 226);
    return img;
}

}

TEST(NewCanvasDialogTest, HasTheExpectedFieldsLabelsAndLists) {
    NewCanvasDialog dlg(QStringLiteral("NewCanvas1"), NewCanvasValues{}, defaultCanvasPresets());
    EXPECT_EQ(dlg.windowTitle(), QStringLiteral("New Canvas"));
    EXPECT_EQ(dlg.fileNameEdit()->text(), QStringLiteral("NewCanvas1"));
    QStringList labels;
    for (const QLabel* l : dlg.findChildren<QLabel*>())
        labels << l->text();
    for (const char* wanted :
         {"File Name :", "Preset :", "Width :", "Height :", "Printing Resolution :", "Background :", "Pixels :", "Printing Metrics :"})
        EXPECT_TRUE(labels.contains(QString::fromLatin1(wanted))) << wanted;

    EXPECT_EQ(dlg.presetCombo()->currentText(), QStringLiteral("----"));
    EXPECT_EQ(itemTexts(dlg.fields()->sizeUnitCombo()), (QStringList{"pixels", "inches", "cm", "mm"}));
    EXPECT_EQ(itemTexts(dlg.fields()->resolutionUnitCombo()), (QStringList{"pixels/inch", "pixels/cm"}));
    const QComboBox* bg = dlg.fields()->backgroundCombo();
    ASSERT_EQ(bg->count(), 9);
    EXPECT_EQ(itemTexts(bg), (QStringList{"White", "Black", "Color", "", "Transparent (Light Checker)", "Transparent (Dark Checker)",
                                          "Transparent (White)", "Transparent (Black)", "Transparent (Color)"}));
    EXPECT_EQ(bg->currentText(), QStringLiteral("White"));
    EXPECT_TRUE(dlg.fields()->swatch()->isEnabled());
    EXPECT_FALSE(dlg.configureButton()->toolTip().isEmpty());
    EXPECT_EQ(dlg.presetCombo()->count(), 9);
    EXPECT_EQ(dlg.presetCombo()->itemText(1), QString::fromUtf8("512 × 512 - 72ppi"));
    EXPECT_EQ(dlg.presetCombo()->itemText(8), QStringLiteral("A4 - 350ppi"));
    auto* view = qobject_cast<QListView*>(dlg.presetCombo()->view());
    ASSERT_TRUE(view);
    EXPECT_TRUE(view->isRowHidden(0));
}

// A large canvas shows the dialog working until it's made; a small one closes at once, with no sign of it.
TEST(NewCanvasDialogTest, ShowsItIsWorkingOnlyForALargeCanvas) {
    NewCanvasValues v;
    v.pixels = QSize(16000, 16000);
    NewCanvasDialog large(QStringLiteral("NewCanvas1"), v, defaultCanvasPresets());
    std::function<void()> finish;
    large.createWhileShowing = [&finish](const NewCanvasAnswer&, std::function<void()> done) { finish = std::move(done); };
    large.show();
    large.accept();
    QCoreApplication::processEvents();
    const auto* bar = large.findChild<QProgressBar*>(QStringLiteral("newCanvasWorking"));
    ASSERT_NE(bar, nullptr);
    EXPECT_TRUE(bar->isVisible());
    ASSERT_TRUE(finish);
    EXPECT_EQ(large.result(), 0);  // still up, and pressing Cancel does nothing while it works
    large.reject();
    EXPECT_TRUE(large.isVisible());
    finish();
    EXPECT_EQ(large.result(), QDialog::Accepted);

    v.pixels = QSize(2000, 2000);
    NewCanvasDialog smallDialog(QStringLiteral("NewCanvas2"), v, defaultCanvasPresets());
    bool asked = false;
    smallDialog.createWhileShowing = [&asked](const NewCanvasAnswer&, const std::function<void()>&) { asked = true; };
    smallDialog.show();
    smallDialog.accept();
    QCoreApplication::processEvents();
    EXPECT_EQ(smallDialog.findChild<QProgressBar*>(QStringLiteral("newCanvasWorking")), nullptr);
    EXPECT_FALSE(asked);
    EXPECT_EQ(smallDialog.result(), QDialog::Accepted);
}

TEST(NewCanvasDialogTest, ShowsGivenValues) {
    NewCanvasValues v;
    v.pixels = QSize(128, 96);
    NewCanvasDialog dlg(QStringLiteral("NewCanvas1"), v, defaultCanvasPresets());
    EXPECT_EQ(dlg.fields()->widthEdit()->text(), QStringLiteral("128"));
    EXPECT_EQ(dlg.fields()->heightEdit()->text(), QStringLiteral("96"));
    EXPECT_EQ(dlg.fields()->resolutionEdit()->text(), QStringLiteral("72"));
    EXPECT_EQ(labelNamed(&dlg, "pixelsLabel")->text(), QStringLiteral("128") + kTimes + QStringLiteral("96"));
    EXPECT_EQ(labelNamed(&dlg, "metricsLabel")->text(), QString::fromUtf8("45.2mm × 33.9mm (72 pixels/inch)"));
    EXPECT_EQ(dlg.answer().values, v);
    EXPECT_EQ(dlg.answer().fileName, QStringLiteral("NewCanvas1"));
}

TEST(NewCanvasDialogTest, PresetFillsFields) {
    NewCanvasDialog dlg(QStringLiteral("NewCanvas1"), NewCanvasValues{}, defaultCanvasPresets());
    choose(dlg.presetCombo(), 8);
    EXPECT_EQ(dlg.presetCombo()->currentText(), QStringLiteral("A4 - 350ppi"));
    EXPECT_EQ(dlg.fields()->widthEdit()->text(), QStringLiteral("210"));
    EXPECT_EQ(dlg.fields()->heightEdit()->text(), QStringLiteral("297"));
    EXPECT_EQ(dlg.fields()->sizeUnitCombo()->currentText(), QStringLiteral("mm"));
    EXPECT_EQ(dlg.fields()->resolutionEdit()->text(), QStringLiteral("350"));
    EXPECT_EQ(labelNamed(&dlg, "pixelsLabel")->text(), QStringLiteral("2894") + kTimes + QStringLiteral("4093"));
    EXPECT_EQ(labelNamed(&dlg, "metricsLabel")->text(), QString::fromUtf8("210mm × 297mm (350 pixels/inch)"));
    EXPECT_EQ(dlg.answer().values.pixels, QSize(2894, 4093));
    EXPECT_EQ(dlg.fields()->backgroundCombo()->currentText(), QStringLiteral("White"));

    type(dlg.fields()->widthEdit(), QStringLiteral("100"));
    EXPECT_EQ(dlg.presetCombo()->currentIndex(), 0);
    EXPECT_EQ(dlg.presetCombo()->currentText(), QStringLiteral("----"));
    EXPECT_EQ(labelNamed(&dlg, "pixelsLabel")->text(), QStringLiteral("1378") + kTimes + QStringLiteral("4093"));

    choose(dlg.presetCombo(), 3);
    EXPECT_EQ(dlg.presetCombo()->currentIndex(), 0);
    EXPECT_EQ(labelNamed(&dlg, "pixelsLabel")->text(), QStringLiteral("1378") + kTimes + QStringLiteral("4093"));

    choose(dlg.presetCombo(), 8);
    dlg.fields()->sizeUnitCombo()->setCurrentIndex(0);
    EXPECT_EQ(dlg.presetCombo()->currentIndex(), 0);
    EXPECT_EQ(dlg.fields()->widthEdit()->text(), QStringLiteral("2894"));
}

TEST(NewCanvasDialogTest, UnitsAndResolutionConvert) {
    NewCanvasDialog dlg(QStringLiteral("NewCanvas1"), NewCanvasValues{}, defaultCanvasPresets());
    choose(dlg.presetCombo(), 8);
    dlg.fields()->sizeUnitCombo()->setCurrentIndex(0);
    type(dlg.fields()->widthEdit(), QStringLiteral("1000"));
    type(dlg.fields()->heightEdit(), QStringLiteral("500"));
    type(dlg.fields()->resolutionEdit(), QStringLiteral("300"));
    EXPECT_EQ(labelNamed(&dlg, "pixelsLabel")->text(), QStringLiteral("1000") + kTimes + QStringLiteral("500"));
    EXPECT_EQ(labelNamed(&dlg, "metricsLabel")->text(), QString::fromUtf8("84.7mm × 42.3mm (300 pixels/inch)"));
    dlg.fields()->sizeUnitCombo()->setCurrentIndex(1);
    EXPECT_EQ(dlg.fields()->widthEdit()->text(), QStringLiteral("3.333"));
    EXPECT_EQ(dlg.fields()->heightEdit()->text(), QStringLiteral("1.667"));
    dlg.fields()->sizeUnitCombo()->setCurrentIndex(2);
    EXPECT_EQ(dlg.fields()->widthEdit()->text(), QStringLiteral("8.47"));
    dlg.fields()->sizeUnitCombo()->setCurrentIndex(3);
    EXPECT_EQ(dlg.fields()->widthEdit()->text(), QStringLiteral("84.7"));
    type(dlg.fields()->widthEdit(), QStringLiteral("100"));
    type(dlg.fields()->heightEdit(), QStringLiteral("50.5"));
    EXPECT_EQ(labelNamed(&dlg, "pixelsLabel")->text(), QStringLiteral("1181") + kTimes + QStringLiteral("596"));
    EXPECT_EQ(labelNamed(&dlg, "metricsLabel")->text(), QString::fromUtf8("100mm × 50.5mm (300 pixels/inch)"));
    dlg.fields()->sizeUnitCombo()->setCurrentIndex(0);
    EXPECT_EQ(dlg.fields()->widthEdit()->text(), QStringLiteral("1181"));
    EXPECT_EQ(dlg.fields()->heightEdit()->text(), QStringLiteral("596"));

    choose(dlg.presetCombo(), 8);
    dlg.fields()->resolutionUnitCombo()->setCurrentIndex(1);
    EXPECT_EQ(dlg.fields()->resolutionEdit()->text(), QStringLiteral("137.8"));
    EXPECT_EQ(labelNamed(&dlg, "pixelsLabel")->text(), QStringLiteral("2894") + kTimes + QStringLiteral("4093"));
    EXPECT_EQ(labelNamed(&dlg, "metricsLabel")->text(), QString::fromUtf8("210mm × 297mm (137.8 pixels/cm)"));
}

TEST(NewCanvasDialogTest, BackgroundComboAndSwatch) {
    NewCanvasDialog dlg(QStringLiteral("NewCanvas1"), NewCanvasValues{}, defaultCanvasPresets());
    dlg.fields()->backgroundCombo()->setCurrentIndex(8);
    EXPECT_EQ(dlg.answer().values.background.mode, BackgroundMode::TransparencyColor);
    dlg.fields()->backgroundCombo()->setCurrentIndex(1);
    EXPECT_EQ(dlg.answer().values.background.mode, BackgroundMode::Black);
    int asked = 0;
    dlg.fields()->pickColor = [&](const QColor& current) -> std::optional<QColor> {
        ++asked;
        EXPECT_EQ(current, QColor(128, 128, 128));
        return QColor(255, 128, 0);
    };
    dlg.fields()->swatch()->click();
    EXPECT_EQ(asked, 1);
    EXPECT_EQ(dlg.answer().values.background, (CanvasBackground{BackgroundMode::Color, QColor(255, 128, 0)}))
        << "a colour picked over Black would be hidden, so it's Color";
    EXPECT_EQ(dlg.fields()->backgroundCombo()->currentData().toInt(), static_cast<int>(BackgroundMode::Color));
    dlg.fields()->pickColor = [](const QColor&) -> std::optional<QColor> { return std::nullopt; };
    dlg.fields()->backgroundCombo()->setCurrentIndex(1);
    dlg.fields()->swatch()->click();
    EXPECT_EQ(dlg.answer().values.background, (CanvasBackground{BackgroundMode::Black, QColor(255, 128, 0)})) << "Cancel changes nothing";
}

TEST(NewCanvasDialogTest, TransparencyStaysTransparent) {
    NewCanvasDialog dlg(QStringLiteral("NewCanvas1"), NewCanvasValues{}, defaultCanvasPresets());
    dlg.fields()->backgroundCombo()->setCurrentIndex(
        dlg.fields()->backgroundCombo()->findData(static_cast<int>(BackgroundMode::TransparencyBrightChecker)));
    dlg.fields()->pickColor = [](const QColor&) -> std::optional<QColor> { return QColor(10, 200, 30); };
    dlg.fields()->swatch()->click();
    EXPECT_EQ(dlg.answer().values.background, (CanvasBackground{BackgroundMode::TransparencyColor, QColor(10, 200, 30)}));
    EXPECT_EQ(dlg.fields()->backgroundCombo()->currentData().toInt(), static_cast<int>(BackgroundMode::TransparencyColor));
}

TEST(NewCanvasDialogTest, TheSwatchShowsWhatTheCanvasWillShow) {
    NewCanvasDialog dlg(QStringLiteral("NewCanvas1"), NewCanvasValues{}, defaultCanvasPresets());
    QComboBox* combo = dlg.fields()->backgroundCombo();
    const auto colours = [&](BackgroundMode mode) {
        combo->setCurrentIndex(combo->findData(static_cast<int>(mode)));
        const QImage icon = dlg.fields()->swatch()->icon().pixmap(dlg.fields()->swatch()->iconSize()).toImage();
        std::set<QRgb> seen;
        for (int y = 0; y < icon.height(); ++y)
            for (int x = 0; x < icon.width(); ++x)
                seen.insert(icon.pixel(x, y) | 0xff000000u);
        return seen;
    };
    EXPECT_EQ(colours(BackgroundMode::Black), (std::set<QRgb>{qRgb(0, 0, 0)}));
    EXPECT_EQ(colours(BackgroundMode::Color), (std::set<QRgb>{qRgb(128, 128, 128)}));
    EXPECT_EQ(colours(BackgroundMode::TransparencyBrightChecker).size(), 2u) << "its checkerboard";
    const std::set<QRgb> overWhite = colours(BackgroundMode::TransparencyWhite);
    EXPECT_TRUE(overWhite.contains(qRgb(255, 255, 255)));
    EXPECT_GE(overWhite.size(), 3u) << "the checkerboard beside the white, unlike opaque White";
}

TEST(NewCanvasDialogTest, PlusAndGearEditPresets) {
    NewCanvasValues v;
    v.pixels = QSize(1000, 700);
    NewCanvasDialog dlg(QStringLiteral("NewCanvas1"), v, defaultCanvasPresets());
    std::vector<CanvasPresetList> announced;
    QObject::connect(&dlg, &NewCanvasDialog::presetsChanged, &dlg, [&](const CanvasPresetList& p) { announced.push_back(p); });

    CanvasPreset initial;
    dlg.registerPreset = [&](const CanvasPreset& start) -> std::optional<CanvasPreset> {
        initial = start;
        CanvasPreset made = start;
        made.name = QStringLiteral("Wide");
        return made;
    };
    dlg.registerButton()->click();
    EXPECT_EQ(initial.width, 1000);
    EXPECT_EQ(initial.height, 700);
    EXPECT_EQ(initial.sizeUnit, SizeUnit::Pixels);
    EXPECT_EQ(initial.resolution, 72);
    ASSERT_EQ(dlg.presets().size(), 9u);
    EXPECT_EQ(dlg.presets().back().name, QStringLiteral("Wide"));
    ASSERT_EQ(announced.size(), 1u);
    EXPECT_EQ(announced[0], dlg.presets());
    EXPECT_EQ(dlg.presetCombo()->currentText(), QStringLiteral("Wide"));

    dlg.registerPreset = [](const CanvasPreset&) -> std::optional<CanvasPreset> { return std::nullopt; };
    dlg.registerButton()->click();
    EXPECT_EQ(dlg.presets().size(), 9u);
    EXPECT_EQ(announced.size(), 1u);

    dlg.configurePresets = [](const CanvasPresetList& current, const NewCanvasValues&) -> std::optional<CanvasPresetList> {
        CanvasPresetList edited = current;
        edited.erase(edited.begin());
        return edited;
    };
    dlg.configureButton()->click();
    EXPECT_EQ(dlg.presets().size(), 8u);
    EXPECT_EQ(announced.size(), 2u);
    EXPECT_EQ(dlg.presetCombo()->currentIndex(), 0);
    EXPECT_EQ(dlg.presetCombo()->itemText(1), QStringLiteral("1024") + kTimes + QStringLiteral("1024 - 72ppi"));
}

TEST(NewCanvasDialogTest, EmptyNameFallsBack) {
    NewCanvasDialog dlg(QStringLiteral("NewCanvas4"), NewCanvasValues{}, defaultCanvasPresets());
    dlg.fileNameEdit()->setText(QStringLiteral("  "));
    EXPECT_EQ(dlg.answer().fileName, QStringLiteral("NewCanvas4"));
    dlg.fileNameEdit()->setText(QStringLiteral(" Sketch "));
    EXPECT_EQ(dlg.answer().fileName, QStringLiteral("Sketch"));
}

TEST(NewCanvasDialogTest, TooLargeASizeGreysOk) {
    NewCanvasDialog dlg(QStringLiteral("NewCanvas1"), NewCanvasValues{}, defaultCanvasPresets());
    const auto* pixels = dlg.findChild<QLabel*>(QStringLiteral("pixelsLabel"));
    EXPECT_TRUE(dlg.okButton()->isEnabled());
    EXPECT_EQ(dlg.tip()->text(), QString());
    type(dlg.fields()->widthEdit(), QStringLiteral("99999"));
    EXPECT_FALSE(dlg.okButton()->isEnabled());
    EXPECT_EQ(dlg.tip()->text(), QStringLiteral("Canvases are at most 16384 × 16384 pixels.")) << "it says so plainly";
    EXPECT_EQ(dlg.okButton()->accessibleDescription(), dlg.tip()->text());
    emit dlg.fields()->widthEdit()->editingFinished();
    EXPECT_EQ(dlg.fields()->widthEdit()->text(), QStringLiteral("99999")) << "never changed for the user";
    EXPECT_EQ(pixels->text(), QString::fromUtf8("99999 × 1500"));
    EXPECT_EQ(dlg.answer().values.pixels.width(), kMaxCanvasSide) << "no answer holds a size no canvas can have";
    dlg.fields()->sizeUnitCombo()->setCurrentIndex(1);
    EXPECT_EQ(pixels->text(), QString::fromUtf8("99999 × 1500")) << "in inches too";
    EXPECT_FALSE(dlg.okButton()->isEnabled());
    dlg.fields()->sizeUnitCombo()->setCurrentIndex(0);
    type(dlg.fields()->widthEdit(), QStringLiteral("16384"));
    EXPECT_TRUE(dlg.okButton()->isEnabled());
    EXPECT_EQ(dlg.tip()->text(), QString());
    type(dlg.fields()->widthEdit(), QStringLiteral("16385"));
    choose(dlg.presetCombo(), 1);
    EXPECT_TRUE(dlg.okButton()->isEnabled()) << "a preset that fits";
    type(dlg.fields()->heightEdit(), QStringLiteral("abc"));
    EXPECT_GE(dlg.answer().values.pixels.height(), 1);
}

TEST(NewCanvasDialogTest, TooMuchMemoryGreysOk) {
    test::applyTheme();
    constexpr std::int64_t kRoom = std::int64_t{500} << 20;
    stroke_memory::setPolicy({stroke_memory::heldBytes() + kRoom, true});
    NewCanvasDialog dlg(QStringLiteral("NewCanvas1"), NewCanvasValues{}, defaultCanvasPresets());
    dlg.show();
    dlg.activateWindow();
    type(dlg.fields()->widthEdit(), QStringLiteral("16000"));
    type(dlg.fields()->heightEdit(), QStringLiteral("16000"));
    EXPECT_FALSE(dlg.okButton()->isEnabled());
    EXPECT_TRUE(dlg.tip()->text().startsWith(QStringLiteral("This size needs about 3.2 GB of memory."))) << dlg.tip()->text().toStdString();
    QCoreApplication::processEvents();
    EXPECT_TRUE(test::saveScreenshot(test::grabWithTip(dlg, *dlg.tip()), QStringLiteral("new-canvas-too-much-memory")));
    type(dlg.fields()->widthEdit(), QStringLiteral("99999"));
    EXPECT_EQ(dlg.tip()->text(), QStringLiteral("Canvases are at most 16384 × 16384 pixels.")) << "the limit's text alone";
    type(dlg.fields()->widthEdit(), QStringLiteral("1000"));
    type(dlg.fields()->heightEdit(), QStringLiteral("1000"));
    EXPECT_TRUE(dlg.okButton()->isEnabled());
    EXPECT_EQ(dlg.tip()->text(), QString());
    stroke_memory::setPolicy({});
}

// A preset can't be made larger than a canvas can be, as before, and says why the same way.
TEST(PresetDialogs, TooLargeAPresetGreysOk) {
    CanvasPreset start;
    start.name = QStringLiteral("Poster");
    start.width = 210;
    start.height = 297;
    start.sizeUnit = SizeUnit::Inches;
    start.resolution = 300;
    PresetEditDialog dlg(start);
    EXPECT_FALSE(dlg.okButton()->isEnabled()) << "63000 pixels wide";
    EXPECT_EQ(dlg.tip()->text(), QStringLiteral("Canvases are at most 16384 × 16384 pixels."));
    type(dlg.fields()->resolutionEdit(), QStringLiteral("50"));
    EXPECT_TRUE(dlg.okButton()->isEnabled());
    EXPECT_EQ(dlg.tip()->text(), QString());
    dlg.nameEdit()->clear();
    EXPECT_FALSE(dlg.okButton()->isEnabled()) << "it still needs a name";
    EXPECT_EQ(dlg.tip()->text(), QString());
}

TEST(PresetDialogs, RegisterNeedsAName) {
    CanvasPreset start;
    start.width = 210;
    start.height = 297;
    start.sizeUnit = SizeUnit::Millimeters;
    start.resolution = 350;
    PresetEditDialog dlg(start);
    EXPECT_EQ(dlg.windowTitle(), QStringLiteral("Register New Canvas Preset"));
    const QComboBox* bg = dlg.fields()->backgroundCombo();
    ASSERT_EQ(bg->count(), 10);
    EXPECT_EQ(itemTexts(bg),
              (QStringList{"[None]", "White", "Black", "Color", "", "Transparent (Light Checker)", "Transparent (Dark Checker)",
                           "Transparent (White)", "Transparent (Black)", "Transparent (Color)"}));
    EXPECT_EQ(bg->currentText(), QStringLiteral("[None]"));
    EXPECT_EQ(labelNamed(&dlg, "pixelsLabel")->text(), QStringLiteral("2894") + kTimes + QStringLiteral("4093"));
    EXPECT_FALSE(dlg.okButton()->isEnabled());
    dlg.nameEdit()->setText(QStringLiteral("My A4"));
    EXPECT_TRUE(dlg.okButton()->isEnabled());
    CanvasPreset made = dlg.preset();
    EXPECT_EQ(made.name, QStringLiteral("My A4"));
    EXPECT_EQ(made.width, 210);
    EXPECT_EQ(made.sizeUnit, SizeUnit::Millimeters);
    EXPECT_EQ(made.resolution, 350);
    EXPECT_FALSE(made.background.has_value());
    dlg.fields()->backgroundCombo()->setCurrentIndex(9);
    made = dlg.preset();
    ASSERT_TRUE(made.background.has_value());
    EXPECT_EQ(made.background->mode, BackgroundMode::TransparencyColor);
}

TEST(PresetDialogs, ConfigureEditsThePresets) {
    NewCanvasValues current;
    current.pixels = QSize(800, 600);
    PresetListDialog dlg(defaultCanvasPresets(), current);
    EXPECT_EQ(dlg.windowTitle(), QStringLiteral("Configure Canvas Presets"));
    EXPECT_EQ(dlg.list()->count(), 8);
    EXPECT_EQ(dlg.createButton()->toolTip(), QStringLiteral("Create a new preset and insert it to the selected position."));
    EXPECT_EQ(dlg.separatorButton()->toolTip(), QStringLiteral("Insert a separator to the selected position."));
    EXPECT_EQ(dlg.modifyButton()->toolTip(), QStringLiteral("Modify the selected preset."));
    EXPECT_EQ(dlg.deleteButton()->toolTip(), QStringLiteral("Delete the selected preset."));

    CanvasPreset seen;
    dlg.editPreset = [&](const CanvasPreset& initial) -> std::optional<CanvasPreset> {
        seen = initial;
        CanvasPreset p = initial;
        p.name = QStringLiteral("Edited");
        return p;
    };
    dlg.list()->setCurrentRow(3);
    dlg.createButton()->click();
    EXPECT_EQ(seen.width, 800);
    ASSERT_EQ(dlg.presets().size(), 9u);
    EXPECT_EQ(dlg.presets()[3].name, QStringLiteral("Edited"));
    EXPECT_EQ(dlg.presets()[4].name, QStringLiteral("A5 - 300ppi"));

    dlg.list()->setCurrentRow(0);
    dlg.separatorButton()->click();
    ASSERT_EQ(dlg.presets().size(), 10u);
    EXPECT_TRUE(dlg.presets()[0].separator);
    EXPECT_FALSE(dlg.modifyButton()->isEnabled());

    dlg.list()->setCurrentRow(1);
    dlg.modifyButton()->click();
    EXPECT_EQ(seen.name, QString::fromUtf8("512 × 512 - 72ppi"));
    EXPECT_EQ(dlg.presets()[1].name, QStringLiteral("Edited"));
    EXPECT_EQ(dlg.list()->item(1)->text(), QStringLiteral("Edited"));

    dlg.list()->setCurrentRow(0);
    dlg.deleteButton()->click();
    EXPECT_EQ(dlg.presets().size(), 9u);
    EXPECT_FALSE(dlg.presets()[0].separator);
    EXPECT_EQ(dlg.list()->count(), 9);

    dlg.editPreset = [](const CanvasPreset&) -> std::optional<CanvasPreset> { return std::nullopt; };
    dlg.list()->setCurrentRow(0);
    dlg.modifyButton()->click();
    EXPECT_EQ(dlg.presets()[0].name, QStringLiteral("Edited"));
}

TEST(JpegQualityDialogTest, OnlyJpegAsksForOptions) {
    const FormatRegistry& r = FormatRegistry::instance();
    for (const char* id : {"png", "bmp", "tga", "psd"})
        EXPECT_FALSE(JpegQualityDialog::hasOptions(r.byId(QString::fromLatin1(id))->features())) << id;
    EXPECT_TRUE(JpegQualityDialog::hasOptions(r.byId(QStringLiteral("jpeg"))->features()));
}

TEST(JpegQualityDialogTest, StartsWithTheDefaultSettings) {
    JpegQualityDialog dlg(detailedCanvas(), ExportOptions{}, 72.0);
    EXPECT_EQ(dlg.windowTitle(), QStringLiteral("JPEG Quality"));
    EXPECT_EQ(dlg.qualityBar()->value(), 90);
    EXPECT_FALSE(dlg.horizontalBox()->isChecked());
    EXPECT_FALSE(dlg.verticalBox()->isChecked());
    EXPECT_TRUE(dlg.jpegRadio()->isChecked());
    EXPECT_FALSE(dlg.originalRadio()->isChecked());
    EXPECT_EQ(dlg.scaleCombo()->currentText(), QStringLiteral("100%"));
    QStringList scales;
    for (int i = 0; i < dlg.scaleCombo()->count(); ++i)
        if (!dlg.scaleCombo()->itemText(i).isEmpty())
            scales << dlg.scaleCombo()->itemText(i);
    EXPECT_EQ(scales,
              (QStringList{"0.78%", "1.56%", "3.12%", "6.25%", "12.5%", "25%", "50%", "100%", "200%", "400%", "800%", "1600%", "3200%"}));
    EXPECT_FALSE(dlg.progress()->isTextVisible());
    waitUntilIdle(dlg);
    EXPECT_EQ(labelNamed(&dlg, "horzPixelsLabel")->text(), QStringLiteral("256"));
    EXPECT_EQ(labelNamed(&dlg, "vertPixelsLabel")->text(), QStringLiteral("256"));
    EXPECT_EQ(labelNamed(&dlg, "fileSizeLabel")->text(), dlg.compression().fileSizeText());
    EXPECT_TRUE(labelNamed(&dlg, "rateLabel")->text().startsWith(QStringLiteral("1/")));
    EXPECT_GT(dlg.compression().fileSize, 2000);
    EXPECT_EQ(dlg.options(), ExportOptions{});
    EXPECT_EQ(dlg.progress()->maximum(), 1);
}

TEST(JpegQualityDialogTest, ResultMatchesTheWrittenFile) {
    const QImage canvas = detailedCanvas();
    JpegQualityDialog dlg(canvas, ExportOptions{}, 72.0);
    dlg.setDebounceMs(0);
    waitUntilIdle(dlg);
    const qint64 q90 = dlg.compression().fileSize;
    dlg.qualityBar()->setValue(10);
    EXPECT_FALSE(dlg.isIdle());
    EXPECT_EQ(dlg.progress()->maximum(), 0);
    waitUntilIdle(dlg);
    EXPECT_LT(dlg.compression().fileSize, q90);
    EXPECT_EQ(dlg.progress()->maximum(), 1);
    io::JpegSettings s;
    s.quality = 10;
    EXPECT_EQ(dlg.compression().fileSize, io::encodeJpeg(canvas, s).value().size());
    dlg.qualityBar()->setValue(90);
    const qint64 plain = (waitUntilIdle(dlg), dlg.compression().fileSize);
    dlg.horizontalBox()->setChecked(true);
    dlg.verticalBox()->setChecked(true);
    waitUntilIdle(dlg);
    EXPECT_LT(dlg.compression().fileSize, plain);
    ExportOptions o = dlg.options();
    EXPECT_EQ(o.quality, 90);
    EXPECT_TRUE(o.chromaHorizontal);
    EXPECT_TRUE(o.chromaVertical);
}

TEST(JpegQualityDialogTest, ScaleAndImageOnlyChangeThePreview) {
    JpegQualityDialog dlg(detailedCanvas(), ExportOptions{}, 72.0);
    dlg.setDebounceMs(0);
    waitUntilIdle(dlg);
    const io::CompressionResult before = dlg.compression();
    const QImage jpegShown = dlg.preview()->image();
    EXPECT_NE(jpegShown, detailedCanvas());
    EXPECT_EQ(jpegShown.size(), QSize(256, 256));

    dlg.originalRadio()->setChecked(true);
    EXPECT_EQ(dlg.preview()->image(), detailedCanvas());
    dlg.jpegRadio()->setChecked(true);
    EXPECT_EQ(dlg.preview()->image(), jpegShown);

    dlg.scaleCombo()->setCurrentIndex(dlg.scaleCombo()->findText(QStringLiteral("200%")));
    EXPECT_DOUBLE_EQ(dlg.preview()->scalePercent(), 200.0);
    EXPECT_EQ(dlg.preview()->scaledSize(), QSize(512, 512));
    dlg.scaleCombo()->setCurrentIndex(dlg.scaleCombo()->findText(QStringLiteral("0.78%")));
    EXPECT_EQ(dlg.preview()->scaledSize(), QSize(2, 2));
    EXPECT_TRUE(dlg.isIdle());
    EXPECT_EQ(dlg.compression().fileSize, before.fileSize);
}

TEST(JpegQualityDialogTest, ZoomStepsAndFitShowsAll) {
    JpegQualityDialog dlg(detailedCanvas(), ExportOptions{}, 72.0);
    dlg.resize(test::px(640), test::px(492));
    dlg.show();
    waitUntilIdle(dlg);
    auto* zoomIn = dlg.findChild<QPushButton*>(QStringLiteral("zoomInButton"));
    auto* zoomOut = dlg.findChild<QPushButton*>(QStringLiteral("zoomOutButton"));
    auto* fit = dlg.findChild<QPushButton*>(QStringLiteral("fitButton"));
    ASSERT_TRUE(zoomIn && zoomOut && fit);
    EXPECT_EQ(dlg.scaleCombo()->currentText(), QStringLiteral("100%"));
    zoomIn->click();
    EXPECT_EQ(dlg.scaleCombo()->currentText(), QStringLiteral("200%"));
    zoomOut->click();
    zoomOut->click();
    EXPECT_EQ(dlg.scaleCombo()->currentText(), QStringLiteral("50%"));
    for (int i = 0; i < 20; ++i)
        zoomOut->click();
    EXPECT_EQ(dlg.scaleCombo()->currentText(), QStringLiteral("0.78%"));
    for (int i = 0; i < 20; ++i)
        zoomIn->click();
    EXPECT_EQ(dlg.scaleCombo()->currentText(), QStringLiteral("3200%"));
    fit->click();
    const QSize view = dlg.preview()->deviceViewportSize();
    const QSize shown = dlg.preview()->scaledSize();
    EXPECT_LE(shown.width(), view.width());
    EXPECT_LE(shown.height(), view.height());
}

void expectWholePictureShown(const JpegPreviewView* view) {
    const QSize pane = view->deviceViewportSize();
    const QSize shown = view->scaledSize();
    EXPECT_LE(shown.width(), pane.width());
    EXPECT_LE(shown.height(), pane.height());
    EXPECT_EQ(view->horizontalScrollBar()->maximum(), 0);
    EXPECT_EQ(view->verticalScrollBar()->maximum(), 0);
}

TEST(JpegQualityDialogTest, LargeCanvasOpensFitted) {
    JpegQualityDialog dlg(detailedCanvas(QSize(2000, 1500)), ExportOptions{}, 72.0);
    dlg.resize(test::px(640), test::px(492));
    dlg.show();
    JpegPreviewView* view = dlg.preview();
    expectWholePictureShown(view);
    const QString opened = dlg.scaleCombo()->currentText();
    EXPECT_EQ(opened, io::previewScaleLabel(dlg.scaleCombo()->currentData().toInt()));
    EXPECT_DOUBLE_EQ(view->scalePercent(), io::previewScales()[static_cast<std::size_t>(dlg.scaleCombo()->currentData().toInt())]);
    // The largest scale of the list that fits, not merely a small one.
    const double nextUp = io::previewScales()[static_cast<std::size_t>(dlg.scaleCombo()->currentData().toInt() + 1)] / 100.0;
    const QSize pane = view->deviceViewportSize();
    EXPECT_TRUE(2000 * nextUp > pane.width() || 1500 * nextUp > pane.height()) << opened.toStdString();

    waitUntilIdle(dlg);  // the encoded picture replacing the original keeps the scale
    EXPECT_EQ(dlg.scaleCombo()->currentText(), opened);
    expectWholePictureShown(view);

    dlg.resize(900, 700);  // only the opening fits: a resize leaves the scale alone
    QCoreApplication::processEvents();
    EXPECT_EQ(dlg.scaleCombo()->currentText(), opened);
    dlg.findChild<QPushButton*>(QStringLiteral("zoomInButton"))->click();
    EXPECT_DOUBLE_EQ(view->scalePercent(), nextUp * 100.0);
    dlg.findChild<QPushButton*>(QStringLiteral("zoomOutButton"))->click();
    EXPECT_EQ(dlg.scaleCombo()->currentText(), opened);
}

TEST(JpegQualityDialogTest, SmallCanvasOpensAt100) {
    JpegQualityDialog dlg(detailedCanvas(QSize(64, 64)), ExportOptions{}, 72.0);
    dlg.resize(test::px(640), test::px(492));
    dlg.show();
    EXPECT_EQ(dlg.scaleCombo()->currentText(), QStringLiteral("100%"));
    EXPECT_DOUBLE_EQ(dlg.preview()->scalePercent(), 100.0);
    waitUntilIdle(dlg);
}

// The preview pane of a 640 × 492 dialog when no scroll bar is up, in screen pixels.
QSize wholePreviewPane() {
    JpegQualityDialog smallDialog(detailedCanvas(QSize(64, 64)), ExportOptions{}, 72.0);
    smallDialog.resize(test::px(640), test::px(492));
    smallDialog.show();
    return smallDialog.preview()->deviceViewportSize();  // a picture this small needs no scroll bars
}

TEST(JpegQualityDialogTest, PaneSizedCanvasOpensAt100) {
    // A picture this large has scroll bars before it is fitted; the fit must measure the pane without them.
    JpegQualityDialog dlg(detailedCanvas(wholePreviewPane()), ExportOptions{}, 72.0);
    dlg.resize(test::px(640), test::px(492));
    dlg.show();
    EXPECT_EQ(dlg.scaleCombo()->currentText(), QStringLiteral("100%"));
    QCoreApplication::processEvents();  // Qt hides scroll bars that have no range left on a queued call
    expectWholePictureShown(dlg.preview());
    waitUntilIdle(dlg);
}

TEST(JpegQualityDialogTest, FitReturnsToOpeningStep) {
    JpegQualityDialog dlg(detailedCanvas(wholePreviewPane()), ExportOptions{}, 72.0);
    dlg.resize(test::px(640), test::px(492));
    dlg.show();
    QCoreApplication::processEvents();
    const QString opened = dlg.scaleCombo()->currentText();
    JpegPreviewView* view = dlg.preview();
    auto* zoomIn = dlg.findChild<QPushButton*>(QStringLiteral("zoomInButton"));
    for (int i = 0; i < 3; ++i)
        zoomIn->click();
    QCoreApplication::processEvents();
    view->horizontalScrollBar()->setValue(view->horizontalScrollBar()->maximum());
    view->verticalScrollBar()->setValue(view->verticalScrollBar()->maximum());
    ASSERT_GT(view->horizontalScrollBar()->maximum(), 0);
    ASSERT_TRUE(view->horizontalScrollBar()->isVisible() && view->verticalScrollBar()->isVisible());

    // The scroll bars are up now; "=" must measure the pane they leave once the picture fits.
    dlg.findChild<QPushButton*>(QStringLiteral("fitButton"))->click();
    EXPECT_EQ(dlg.scaleCombo()->currentText(), opened);
    QCoreApplication::processEvents();
    expectWholePictureShown(view);
    waitUntilIdle(dlg);
}

TEST(JpegQualityDialogTest, HundredPercentIsOneToOne) {
    // A picture as wide as fits the pane at 100 %, at any UI size (the pane follows it; the picture's pixels don't).
    const int wide = test::px(300);
    JpegQualityDialog dlg(detailedCanvas(QSize(wide, 40)), ExportOptions{}, 72.0);
    dlg.resize(test::px(640), test::px(492));
    dlg.show();
    waitUntilIdle(dlg);
    dlg.originalRadio()->setChecked(true);
    JpegPreviewView* view = dlg.preview();
    const QImage shown = view->viewport()->grab().toImage();
    const int row = shown.height() / 2;
    int white = 0;
    for (int x = 0; x < shown.width(); ++x)
        white += shown.pixelColor(x, row) == QColor(Qt::white);
    EXPECT_EQ(white, wide) << "device pixel ratio " << view->viewport()->devicePixelRatioF();

    dlg.scaleCombo()->setCurrentIndex(dlg.scaleCombo()->findText(QStringLiteral("800%")));
    EXPECT_EQ(view->horizontalScrollBar()->maximum(), 8 * wide - view->deviceViewportSize().width());
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    QEvent changed(QEvent::DevicePixelRatioChange);
    QCoreApplication::sendEvent(view, &changed);
    EXPECT_EQ(view->horizontalScrollBar()->maximum(), 8 * wide - view->deviceViewportSize().width());
#endif
}

TEST(JpegQualityDialogTest, QualityBarTakesAllInput) {
    QualityBar bar(90);
    bar.resize(200, 20);
    EXPECT_EQ(bar.value(), 90);
    bar.setValue(0);
    EXPECT_EQ(bar.value(), 1);
    bar.setValue(500);
    EXPECT_EQ(bar.value(), 100);
    int emitted = 0;
    QObject::connect(&bar, &QualityBar::valueChanged, &bar, [&](int) { ++emitted; });
    bar.setValue(100);
    EXPECT_EQ(emitted, 0);
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(0, 10), QPointF(0, 10), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&bar, &press);
    EXPECT_EQ(bar.value(), 1);
    QMouseEvent middle(QEvent::MouseButtonPress, QPointF(100, 10), QPointF(100, 10), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&bar, &middle);
    EXPECT_NEAR(bar.value(), 50, 2);
    QKeyEvent right(QEvent::KeyPress, Qt::Key_Right, Qt::NoModifier);
    const int before = bar.value();
    QCoreApplication::sendEvent(&bar, &right);
    EXPECT_EQ(bar.value(), before + 1);
    QKeyEvent pageUp(QEvent::KeyPress, Qt::Key_PageUp, Qt::NoModifier);
    QCoreApplication::sendEvent(&bar, &pageUp);
    EXPECT_EQ(bar.value(), before + 11);
}

TEST(JpegQualityDialogTest, QuickChangesGiveOneResult) {
    const QImage canvas = detailedCanvas();
    JpegQualityDialog dlg(canvas, ExportOptions{}, 72.0);
    dlg.setDebounceMs(20);
    waitUntilIdle(dlg);
    for (int q = 90; q >= 40; q -= 5)
        dlg.qualityBar()->setValue(q);
    waitUntilIdle(dlg);
    io::JpegSettings s;
    s.quality = 40;
    EXPECT_EQ(dlg.compression().fileSize, io::encodeJpeg(canvas, s).value().size());
}

// Save asked for during a stroke starts when the pen lifts: the stroke paints into the layers' tiles on threads of its own.
// The real boxes, which ScriptedFiles answers itself.
class ShownBoxes : public FileController {
public:
    using FileController::askLostStyles;
    using FileController::askScaleDown;
    using FileController::FileController;
    using FileController::showError;
    using FileController::showNotes;
};

// The question's words, and which button writes the file; Cancel is the one Enter presses.
TEST_F(FileUiTest, LostStylesQuestion) {
    test::applyTheme();
    ShownBoxes shown(&tabs, FormatRegistry::instance(), nullptr);
    QString text, title;
    const auto answer = [&](const QString& button) {
        QTimer::singleShot(0, [&, button] {
            auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            ASSERT_TRUE(box);
            text = box->text();
            title = box->windowTitle();
            EXPECT_EQ(box->defaultButton(), box->button(QMessageBox::Cancel));
            EXPECT_EQ(box->buttons().size(), 2);
            EXPECT_TRUE(test::saveScreenshot(box->grab(), QStringLiteral("lost_styles_question")));
            for (QAbstractButton* b : box->buttons())
                if (b->text().remove(QLatin1Char('&')) == button)
                    return b->click();
            ADD_FAILURE() << "no button " << qPrintable(button);
            box->reject();
        });
        return shown.askLostStyles(QStringLiteral("Save"), QStringLiteral("name.psd"),
                                   {QStringLiteral("Sky"), QStringLiteral("Character")});
    };
    EXPECT_FALSE(answer(QStringLiteral("Cancel")));
    EXPECT_TRUE(answer(QStringLiteral("Save Without Styles")));
    EXPECT_EQ(title, QStringLiteral("Save"));
    EXPECT_EQ(text, QStringLiteral("“name.psd” can't keep layer styles. Its layers will be saved without them:\n\nSky\nCharacter\n\n"
                                   "To keep how they look, use Rasterize on them first. A .doodle file keeps them."));
}

// Text taken from a file or a plugin (a file's notes, an error or a question naming the file, a plugin's path) is shown as the
// characters it holds: markup in it, which a box would otherwise draw as formatting, a picture or a link, shows as written.
TEST_F(FileUiTest, FileTextShowsAsWritten) {
    const QString markup = QStringLiteral(R"(<b>bold</b> <img src="x.png"> <a href="https://example.com">link</a>)");
    ASSERT_TRUE(Qt::mightBeRichText(markup)) << "a box left to decide would draw it as markup";
    QStringList texts;
    std::vector<Qt::TextFormat> formats;
    const auto readNextBox = [&] {
        QTimer::singleShot(0, [&] {
            auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            if (!box)
                return;
            texts << box->text();
            formats.push_back(box->textFormat());
            box->reject();
        });
    };
    ShownBoxes shown(&tabs, FormatRegistry::instance(), nullptr);
    readNextBox();
    shown.showNotes(QStringLiteral("Opened"), {markup});
    readNextBox();
    shown.showError(QStringLiteral("Open"), markup);
    readNextBox();
    (void)shown.askScaleDown(QStringLiteral("Open"), markup, QSize(kMaxCanvasSide + 1, kMaxCanvasSide + 1));
    readNextBox();
    (void)plugin_questions::askAboutNew(nullptr, markup);
    readNextBox();
    (void)plugin_questions::keepWaitingFor(nullptr, markup);
    readNextBox();
    (void)plugin_questions::keepOffAfterCrash(nullptr, markup);

    ASSERT_EQ(texts.size(), 6);
    for (std::size_t i = 0; i < formats.size(); ++i) {
        EXPECT_EQ(formats[i], Qt::PlainText) << "box " << i;
        // Compared as native paths: a plugin's box shows its path in the system's own form, on Windows with a backslash for every slash.
        EXPECT_TRUE(QDir::toNativeSeparators(texts[qsizetype(i)]).contains(QDir::toNativeSeparators(markup))) << "box " << i;
    }
}

TEST_F(FileUiTest, SaveWaitsForPenLift) {
    Document* d = paintedDocument();
    files->saveAnswer = path("stroke.doodle");
    files->saveFormat = QStringLiteral("doodle");
    d->setPainting(true);
    bool waited = false;
    QTimer::singleShot(0, d, [&] {
        waited = !QFile::exists(path("stroke.doodle"));
        d->setPainting(false);  // the pen lifts
    });
    ASSERT_TRUE(files->save(d));
    EXPECT_TRUE(waited);
    EXPECT_TRUE(QFile::exists(path("stroke.doodle")));
    EXPECT_FALSE(d->isModified());
}

TEST_F(FileUiTest, NewCanvasFromTheDialog) {
    NewCanvasValues values;
    values.pixels = QSize(320, 200);
    values.resolution = 300;
    values.background = CanvasBackground{BackgroundMode::Color, QColor(200, 10, 10)};
    files->newAnswer = NewCanvasAnswer{QStringLiteral("My drawing"), values};
    files->newDocument();
    ASSERT_EQ(tabs.count(), 1);
    EXPECT_EQ(doc()->size(), QSize(320, 200));
    EXPECT_EQ(doc()->background().paperColor(), QColor(200, 10, 10));
    EXPECT_DOUBLE_EQ(doc()->resolution(), 300.0);
    EXPECT_EQ(doc()->displayName(), QStringLiteral("My drawing"));
    EXPECT_TRUE(doc()->filePath().isEmpty());
    EXPECT_FALSE(doc()->isModified());
    files->newAnswer.reset();
    files->newDocument();
    EXPECT_EQ(tabs.count(), 1);
}

TEST_F(FileUiTest, NewCanvasOffersPresets) {
    files->newAnswer.reset();
    files->newDocument();
    ASSERT_TRUE(files->lastNewRequest);
    EXPECT_EQ(files->lastNewRequest->fileName, QStringLiteral("NewCanvas1"));
    EXPECT_EQ(files->lastNewRequest->presets, defaultCanvasPresets());
    files->newDocument();
    EXPECT_EQ(files->lastNewRequest->fileName, QStringLiteral("NewCanvas1"));
    NewCanvasValues values;
    values.pixels = QSize(64, 64);
    files->newAnswer = NewCanvasAnswer{QStringLiteral("NewCanvas1"), values};
    files->newDocument();
    EXPECT_EQ(files->lastNewRequest->fileName, QStringLiteral("NewCanvas1"));
    files->newDocument();
    EXPECT_EQ(files->lastNewRequest->fileName, QStringLiteral("NewCanvas2"));
    files->newDocument();
    EXPECT_EQ(files->lastNewRequest->fileName, QStringLiteral("NewCanvas3"));
}

TEST_F(FileUiTest, NewCanvasRemembersValues) {
    files->newAnswer.reset();
    files->newDocument();
    const NewCanvasValues firstOffer = files->lastNewRequest->values;
    EXPECT_EQ(firstOffer, NewCanvasValues{});

    NewCanvasValues values;
    values.pixels = QSize(2150, 3035);
    values.resolution = 300;
    values.sizeUnit = SizeUnit::Millimeters;
    values.resolutionUnit = ResolutionUnit::PerCentimeter;
    values.background = CanvasBackground{BackgroundMode::TransparencyColor, QColor(255, 128, 0)};
    files->newAnswer = NewCanvasAnswer{QStringLiteral("NewCanvas1"), values};
    files->newDocument();
    files->newAnswer.reset();
    files->newDocument();
    EXPECT_EQ(files->lastNewRequest->values, values);

    ScriptedFiles again(&tabs, FormatRegistry::instance(), nullptr);
    again.newDocument();
    EXPECT_EQ(again.lastNewRequest->values, values);
    EXPECT_EQ(again.lastNewRequest->fileName, QStringLiteral("NewCanvas1"));

    CanvasPresetList mine = defaultCanvasPresets();
    mine.erase(mine.begin());
    CanvasPreset extra;
    extra.name = QStringLiteral("Mine");
    extra.width = 640;
    extra.height = 480;
    mine.push_back(extra);
    FileController::savePresets(mine);
    EXPECT_EQ(FileController::savedPresets(), mine);
    files->newDocument();
    EXPECT_EQ(files->lastNewRequest->presets, mine);
    QSettings damaged = app_identity::settings();
    damaged.setValue(QStringLiteral("files/canvasPresets"), QStringLiteral("not json"));
    damaged.setValue(QStringLiteral("files/newCanvas"), QStringLiteral("{{{"));
    files->newDocument();
    EXPECT_EQ(files->lastNewRequest->presets, defaultCanvasPresets());
    EXPECT_EQ(files->lastNewRequest->values, NewCanvasValues{});
}

TEST_F(FileUiTest, SaveAsSaveReopenKeepsAll) {
    Document* d = paintedDocument();
    (void)d->addLayer();
    (void)d->setLayerProps(d->currentLayerId(), [&] {
        LayerProps p = d->currentLayer()->props;
        p.mode = BlendMode::Multiply;
        p.opacity = 33;
        p.name = QStringLiteral("Shadow");
        return p;
    }());
    (void)d->selectAll();
    ASSERT_TRUE(d->isModified());
    EXPECT_EQ(d->titleText(), QStringLiteral("*") + d->displayName());

    files->saveAnswer = path("picture.doodle");
    files->saveFormat = QStringLiteral("doodle");
    ASSERT_TRUE(files->save(d));
    EXPECT_EQ(files->saveAsked, 1);
    EXPECT_TRUE(QFile::exists(path("picture.doodle")));
    EXPECT_FALSE(d->isModified());
    EXPECT_FALSE(d->lostData());
    EXPECT_EQ(d->titleText(), QStringLiteral("picture.doodle"));
    EXPECT_EQ(files->optionsAsked, 0);

    (void)d->addLayer();
    EXPECT_EQ(d->titleText(), QStringLiteral("*picture.doodle"));
    ASSERT_TRUE(files->save(d));
    EXPECT_EQ(files->saveAsked, 1);
    EXPECT_FALSE(d->isModified());

    tabs.addDocument(new Document(QSize(8, 8), Qt::white));
    ASSERT_TRUE(files->openFile(path("picture.doodle")));
    EXPECT_EQ(tabs.count(), 2);
    EXPECT_EQ(doc(), d);

    const DocumentContent before = d->content();
    ASSERT_TRUE(tabs.requestCloseTab(0));
    ASSERT_TRUE(files->openFile(path("picture.doodle")));
    ASSERT_EQ(tabs.count(), 2);
    Document* again = doc();
    EXPECT_EQ(again->displayName(), QStringLiteral("picture.doodle"));
    EXPECT_FALSE(again->isModified());
    EXPECT_EQ(again->content().state.layers.layerCount(), before.state.layers.layerCount());
    EXPECT_EQ(again->content().state.current, before.state.current);
    EXPECT_TRUE(again->selection().has_value());
    EXPECT_EQ(again->background().paperColor(), QColor(240, 230, 220));
    const LayerNode* shadow = nullptr;
    again->layers().forEach([&](const LayerNode& n) {
        if (n.props.name == QStringLiteral("Shadow"))
            shadow = &n;
    });
    ASSERT_TRUE(shadow);
    EXPECT_EQ(shadow->props.mode, BlendMode::Multiply);
    EXPECT_EQ(shadow->props.opacity, 33);
}

TEST_F(FileUiTest, LossyFormatSetsBangMarker) {
    Document* d = paintedDocument();
    files->saveAnswer = path("flat.psd");
    files->saveFormat = QStringLiteral("psd");
    ASSERT_TRUE(files->saveAs(d));
    EXPECT_TRUE(QFile::exists(path("flat.psd")));
    EXPECT_TRUE(d->lostData());
    EXPECT_FALSE(d->isModified());
    EXPECT_EQ(d->titleText(), QStringLiteral("!flat.psd"));
    (void)d->addLayer();
    EXPECT_EQ(d->titleText(), QStringLiteral("*!flat.psd"));
    files->saveAsked = 0;
    ASSERT_TRUE(files->save(d));
    EXPECT_EQ(files->saveAsked, 0);
    EXPECT_EQ(d->titleText(), QStringLiteral("!flat.psd"));
    files->saveAnswer = path("flat.doodle");
    files->saveFormat = QStringLiteral("doodle");
    ASSERT_TRUE(files->saveAs(d));
    EXPECT_EQ(d->titleText(), QStringLiteral("flat.doodle"));
}

TEST_F(FileUiTest, PsdAsksBeforeCropping) {
    constexpr int kFar = 100'000;  // px: past what a PSD's layer holds (60,000 a side)
    Document* d = paintedDocument();
    const QString layer = d->currentLayer()->props.name;
    // Half of it on the canvas and half far off it.
    ASSERT_TRUE(d->setSelection(selection::rectangle(d->size(), QRectF(0, 0, d->size().width() / 2, d->size().height()), false)).ok());
    ASSERT_TRUE(d->moveLayerExactly(d->currentLayerId(), transform::Turn::None, QPoint(kFar, 0)).ok());

    files->saveAnswer = path("far.psd");
    EXPECT_FALSE(files->saveAs(d));
    EXPECT_EQ(files->cutAsked, QStringList{QStringLiteral("far.psd: ") + layer});
    EXPECT_FALSE(QFile::exists(path("far.psd"))) << "cancelled, nothing is written";
    EXPECT_TRUE(d->filePath().isEmpty());

    files->cutAnswer = true;
    EXPECT_TRUE(files->saveAs(d));
    EXPECT_TRUE(io::loadFile(path("far.psd")).ok());
    EXPECT_TRUE(files->save(d));
    EXPECT_EQ(files->cutAsked.size(), 3) << "asked again each time, as the file leaves it out each time";

    files->saveAnswer = path("far.doodle");
    EXPECT_TRUE(files->saveAs(d));
    EXPECT_EQ(files->cutAsked.size(), 3) << "a .doodle file keeps all of it";
}

// A PSD's layers have no styles: saving or exporting one asks first, naming every layer that has any, hidden or in a folder too. A .doodle
// file keeps them and a flat picture shows them, so neither asks.
TEST_F(FileUiTest, PsdAsksBeforeLosingStyles) {
    Document* d = paintedDocument();
    LayerStyles off, on;
    off.stroke.size = 9;
    on.stroke.on = true;
    const auto add = [&](const QString& name, const LayerStyles& styles, bool visible) {
        const LayerId id = d->addLayer().value();
        LayerProps p = d->layer(id)->props;
        p.name = name;
        p.styles = styles;
        p.visible = visible;
        ASSERT_TRUE(d->setLayerProps(id, p).ok());
    };
    add(QStringLiteral("Character"), on, false);
    add(QStringLiteral("Tried"), off, true);
    add(QStringLiteral("Sky"), on, true);

    files->saveAnswer = path("name.psd");
    EXPECT_FALSE(files->saveAs(d));
    EXPECT_EQ(files->stylesAsked, QStringList{QStringLiteral("name.psd: Sky,Character")});
    EXPECT_FALSE(QFile::exists(path("name.psd"))) << "cancelled, nothing is written";
    EXPECT_TRUE(d->isModified());

    files->stylesAnswer = true;
    EXPECT_TRUE(files->saveAs(d));
    EXPECT_TRUE(io::loadFile(path("name.psd")).ok());
    EXPECT_TRUE(files->save(d));
    files->exportAnswer = path("export.psd");
    EXPECT_TRUE(files->exportAs(d, *FormatRegistry::instance().byId(QStringLiteral("psd"))));
    EXPECT_EQ(files->stylesAsked.size(), 4) << "each time, as each file is without them";
    EXPECT_TRUE(d->currentLayer()->props.styles.shows()) << "the canvas keeps them";

    files->exportAnswer = path("flat.png");
    EXPECT_TRUE(files->exportAs(d, *FormatRegistry::instance().byId(QStringLiteral("png"))));
    files->saveAnswer = path("name.doodle");
    EXPECT_TRUE(files->saveAs(d));
    EXPECT_EQ(files->stylesAsked.size(), 4);
}

TEST_F(FileUiTest, SaveAsPicksTheFormat) {
    const FormatRegistry& r = FormatRegistry::instance();
    EXPECT_EQ(FileController::resolveSaveTarget(r, QStringLiteral("/a/b.PNG"), r.byId(QStringLiteral("doodle"))).second,
              r.byId(QStringLiteral("png")));
    const auto bare = FileController::resolveSaveTarget(r, QStringLiteral("/a/b"), r.byId(QStringLiteral("psd")));
    EXPECT_EQ(bare.first, QStringLiteral("/a/b.psd"));
    EXPECT_EQ(bare.second, r.byId(QStringLiteral("psd")));
    EXPECT_EQ(FileController::resolveSaveTarget(r, QStringLiteral("/a/b"), nullptr).second, nullptr);
    Document* d = paintedDocument();
    files->saveAnswer = path("noext");
    files->saveFormat = QStringLiteral("doodle");
    ASSERT_TRUE(files->saveAs(d));
    EXPECT_TRUE(QFile::exists(path("noext.doodle")));
}

TEST_F(FileUiTest, PictureOptionsAskedOnce) {
    Document* d = paintedDocument();
    files->saveAnswer = path("shot.jpg");
    files->saveFormat = QStringLiteral("jpeg");
    ExportOptions q;
    q.quality = 20;
    files->optionsAnswer = q;
    ASSERT_TRUE(files->saveAs(d));
    EXPECT_EQ(files->optionsAsked, 1);
    QFile f(path("shot.jpg"));
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    const qint64 smallSize = f.size();
    f.close();
    EXPECT_TRUE(d->lostData());

    (void)d->addLayer();
    ASSERT_TRUE(files->save(d));
    EXPECT_EQ(files->optionsAsked, 1);
    EXPECT_EQ(files->saveAsked, 1);
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    EXPECT_EQ(f.size(), smallSize);
    f.close();

    files->saveAnswer = path("other.jpg");
    files->optionsAnswer.reset();
    EXPECT_FALSE(files->saveAs(d));
    EXPECT_FALSE(QFile::exists(path("other.jpg")));
    EXPECT_EQ(d->filePath(), path("shot.jpg"));
}

#ifdef Q_OS_WIN
// Windows takes a path in any letter case for the same file: opened twice, the two tabs would save over each other.
TEST_F(FileUiTest, OtherLetterCaseIsTheSameFile) {
    const Document saved(QSize(8, 8), Qt::white);
    ASSERT_TRUE(
        io::saveFile(saved.content(), path("picture.doodle"), *FormatRegistry::instance().byId(QStringLiteral("doodle"))).ok());
    ASSERT_TRUE(files->openFile(path("picture.doodle")));
    ASSERT_TRUE(files->openFile(path("PICTURE.doodle")));
    EXPECT_EQ(tabs.count(), 1);
    ASSERT_TRUE(tabs.requestCloseTab(0));
    ASSERT_TRUE(files->openFile(path("PICTURE.doodle")));
    EXPECT_EQ(files->recentFiles().filter(QStringLiteral("picture.doodle"), Qt::CaseInsensitive).size(), 1);
}

// And by its short name: found where it is open, opened as the canvas of its file, and saved over under its long name.
TEST_F(FileUiTest, ShortNameIsTheSameFile) {
    const QString name = QStringLiteral("Walk animation.doodle");
    const Document saved(QSize(8, 8), Qt::white);
    ASSERT_TRUE(io::saveFile(saved.content(), dir.filePath(name), *FormatRegistry::instance().byId(QStringLiteral("doodle"))).ok());
    const QString shortPath = doodlebold::test::shortNameOf(dir.filePath(name));
    if (shortPath.isEmpty())
        GTEST_SKIP() << "this drive gives files no short names";
    ASSERT_TRUE(files->openFile(dir.filePath(name)));
    ASSERT_TRUE(files->openFile(shortPath));
    EXPECT_EQ(tabs.count(), 1);
    ASSERT_TRUE(tabs.requestCloseTab(0));
    ASSERT_TRUE(files->openFile(shortPath));
    EXPECT_EQ(QFileInfo(doc()->filePath()).fileName(), name);
    EXPECT_EQ(files->recentFiles().size(), 1);
    files->saveAnswer = shortPath;
    ASSERT_TRUE(files->saveAs(doc()));
    EXPECT_EQ(QFileInfo(doc()->filePath()).fileName(), name);
    EXPECT_EQ(QDir(dir.path()).entryList(QDir::Files), QStringList{name});
    EXPECT_EQ(files->recentFiles().size(), 1);
}
#endif

// A file open already is found by any path of it.
TEST_F(FileUiTest, OtherPathIsTheSameFile) {
    ASSERT_TRUE(QDir(dir.path()).mkdir(QStringLiteral("art")));
    const Document saved(QSize(8, 8), Qt::white);
    ASSERT_TRUE(io::saveFile(saved.content(), path("art/walk.doodle"), *FormatRegistry::instance().byId(QStringLiteral("doodle"))).ok());
    QStringList others = {path("art/../art/walk.doodle")};
#ifdef Q_OS_UNIX
    ASSERT_TRUE(QFile::link(path("art"), path("linked")));
    others << path("linked/walk.doodle");
#endif
    ASSERT_TRUE(files->openFile(path("art/walk.doodle")));
    for (const QString& other : others)
        ASSERT_TRUE(files->openFile(other));
    EXPECT_EQ(tabs.count(), 1);
    EXPECT_EQ(files->recentFiles().size(), 1);
}

TEST_F(FileUiTest, OpenedPictureIsUnsaved) {
    const QImage img = solid(QSize(40, 30), QColor(30, 60, 90));
    ASSERT_TRUE(img.save(path("photo.png")));
    ASSERT_TRUE(files->openFile(path("photo.png")));
    ASSERT_EQ(tabs.count(), 1);
    EXPECT_EQ(doc()->size(), QSize(40, 30));
    EXPECT_EQ(doc()->displayName(), QStringLiteral("photo.png"));
    EXPECT_FALSE(doc()->isModified());
    EXPECT_TRUE(doc()->filePath().isEmpty());
    const auto px = doc()->currentLayer()->pixels.pixel(5, 5);
    EXPECT_EQ(px[0], fromUnorm8(30));
    EXPECT_EQ(px[3], kChannelOne);

    files->saveAnswer = path("photo.doodle");
    files->saveFormat = QStringLiteral("doodle");
    ASSERT_TRUE(files->save(doc()));
    EXPECT_EQ(files->saveAsked, 1);
    EXPECT_TRUE(QFile::exists(path("photo.doodle")));
}

// Canvases are at most 16384 × 16384: a larger picture opens scaled down to fit, if the user wants.
TEST_F(FileUiTest, HugePictureOffersScaling) {
    const QImage img = solid(QSize(kMaxCanvasSide + 4000, 50), QColor(30, 60, 90));
    ASSERT_TRUE(img.save(path("panorama.png")));

    files->scaleDownAnswer = false;
    EXPECT_FALSE(files->openFile(path("panorama.png")));
    EXPECT_EQ(files->scaleDownAsked, QStringList{QStringLiteral("“panorama.png” 20384x50")});
    EXPECT_EQ(tabs.count(), 0);
    EXPECT_TRUE(files->errors.isEmpty()) << "the question said why; declining opens nothing";

    files->scaleDownAnswer = true;
    ASSERT_TRUE(files->openFile(path("panorama.png")));
    EXPECT_EQ(files->scaleDownAsked.size(), 2);
    ASSERT_EQ(tabs.count(), 1);
    EXPECT_EQ(doc()->size(), QSize(kMaxCanvasSide, 40));
    EXPECT_EQ(doc()->displayName(), QStringLiteral("panorama.png"));
    EXPECT_TRUE(doc()->filePath().isEmpty()) << "a save never writes the scaled picture over the original";
    const auto px = doc()->currentLayer()->pixels.pixel(kMaxCanvasSide / 2, 20);
    EXPECT_EQ(px[0], fromUnorm8(30));
}

TEST_F(FileUiTest, HugeLayeredFileSaysSo) {
    Document wide(QSize(kMaxCanvasSide + 1, 8), QColor(240, 230, 220));
    ASSERT_TRUE(io::saveFile(wide.content(), path("wide.doodle"), *FormatRegistry::instance().byId(QStringLiteral("doodle"))).ok());
    EXPECT_FALSE(files->openFile(path("wide.doodle")));
    EXPECT_TRUE(files->scaleDownAsked.isEmpty()) << "a layered file isn't scaled";
    ASSERT_EQ(files->errors.size(), 1);
    EXPECT_TRUE(files->errors[0].contains(QStringLiteral("16385 × 8 pixels; canvases are at most 16384 × 16384")))
        << qPrintable(files->errors[0]);
    EXPECT_EQ(tabs.count(), 0);
}

TEST_F(FileUiTest, HugeClipboardOffersScaling) {
    const QImage tall = solid(QSize(30, kMaxCanvasSide * 2), QColor(200, 100, 0));
    files->scaleDownAnswer = false;
    files->newDocumentFromPicture(tall);
    EXPECT_EQ(tabs.count(), 0);
    ASSERT_EQ(files->scaleDownAsked.size(), 1);
    EXPECT_EQ(files->scaleDownAsked[0], QStringLiteral("The picture on the clipboard 30x32768"));

    files->scaleDownAnswer = true;
    files->newDocumentFromPicture(tall);
    ASSERT_EQ(tabs.count(), 1);
    EXPECT_EQ(doc()->size(), QSize(15, kMaxCanvasSide));

    files->newDocumentFromPicture(solid(QSize(kMaxCanvasSide, 3), Qt::red));
    EXPECT_EQ(files->scaleDownAsked.size(), 2) << "a picture at the limit is not asked about";
    EXPECT_EQ(doc()->size(), QSize(kMaxCanvasSide, 3));
}

TEST_F(FileUiTest, ExportLeavesDocumentAlone) {
    Document* d = paintedDocument();
    (void)d->addLayer();
    const QString name = d->displayName();
    const FormatRegistry& r = FormatRegistry::instance();

    files->exportAnswer = path("out.png");
    ASSERT_TRUE(files->exportAs(d, *r.byId(QStringLiteral("png"))));
    QImage png(path("out.png"));
    ASSERT_FALSE(png.isNull());
    EXPECT_EQ(png.size(), d->size());
    EXPECT_EQ(png.pixelColor(3, 3), QColor(10, 120, 200));
    EXPECT_TRUE(d->isModified());
    EXPECT_FALSE(d->lostData());
    EXPECT_TRUE(d->filePath().isEmpty());
    EXPECT_EQ(d->displayName(), name);
    EXPECT_EQ(files->optionsAsked, 0);

    files->exportAnswer = path("plain");
    ASSERT_TRUE(files->exportAs(d, *r.byId(QStringLiteral("tga"))));
    EXPECT_TRUE(QFile::exists(path("plain.tga")));

    files->exportAnswer = path("out.bmp");
    ASSERT_TRUE(files->exportAs(d, *r.byId(QStringLiteral("bmp"))));
    EXPECT_EQ(QImage(path("out.bmp")).pixelColor(1, 1), QColor(10, 120, 200));

    files->exportAnswer = path("out.psd");
    ASSERT_TRUE(files->exportAs(d, *r.byId(QStringLiteral("psd"))));
    EXPECT_TRUE(io::loadFile(path("out.psd")).ok());

    files->exportAnswer.clear();
    EXPECT_FALSE(files->exportAs(d, *r.byId(QStringLiteral("png"))));
    files->exportAnswer = path("never.jpg");
    files->optionsAnswer.reset();
    EXPECT_FALSE(files->exportAs(d, *r.byId(QStringLiteral("jpeg"))));
    EXPECT_FALSE(QFile::exists(path("never.jpg")));
}

TEST_F(FileUiTest, JpegOptionsKeptOnOk) {
    Document* d = paintedDocument();
    const DocumentFormat& jpeg = *FormatRegistry::instance().byId(QStringLiteral("jpeg"));
    ExportOptions chosen;
    chosen.quality = 33;
    chosen.chromaHorizontal = true;
    files->optionsAnswer = chosen;
    files->exportAnswer = path("a.jpg");
    ASSERT_TRUE(files->exportAs(d, jpeg));
    ASSERT_TRUE(files->lastOptionsShown);
    EXPECT_EQ(*files->lastOptionsShown, ExportOptions{});

    files->exportAnswer = path("b.jpg");
    ASSERT_TRUE(files->exportAs(d, jpeg));
    EXPECT_EQ(*files->lastOptionsShown, chosen);

    ExportOptions other;
    other.quality = 7;
    files->optionsAnswer.reset();
    files->exportAnswer = path("c.jpg");
    EXPECT_FALSE(files->exportAs(d, jpeg));
    files->optionsAnswer = other;
    files->exportAnswer = path("d.jpg");
    ASSERT_TRUE(files->exportAs(d, jpeg));
    EXPECT_EQ(*files->lastOptionsShown, chosen);
    Document* second = paintedDocument();
    files->exportAnswer = path("e.jpg");
    ASSERT_TRUE(files->exportAs(second, jpeg));
    EXPECT_EQ(*files->lastOptionsShown, ExportOptions{});
    QFile f(path("a.jpg"));
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    const QByteArray bytes = f.readAll();
    const qsizetype sof = bytes.indexOf(QByteArray("\xff\xc0", 2));
    ASSERT_GT(sof, 0);
    EXPECT_EQ(std::uint8_t(bytes[sof + 11]), 0x21);
}

// The options are kept by the canvas's address, which a canvas made later can be given once the first is closed. The two are made in
// one place here, so they always share it.
TEST_F(FileUiTest, ClosedCanvasOptionsForgotten) {
    const DocumentFormat& jpeg = *FormatRegistry::instance().byId(QStringLiteral("jpeg"));
    const QSize size(90, 70);
    ExportOptions chosen;
    chosen.quality = 33;
    files->optionsAnswer = chosen;
    std::optional<Document> canvas;
    canvas.emplace(size, QColor(Qt::white));
    files->exportAnswer = path("closed.jpg");
    ASSERT_TRUE(files->exportAs(&*canvas, jpeg));

    canvas.emplace(size, QColor(Qt::white));
    files->exportAnswer = path("new.jpg");
    ASSERT_TRUE(files->exportAs(&*canvas, jpeg));
    EXPECT_EQ(*files->lastOptionsShown, ExportOptions{});
}

TEST_F(FileUiTest, JpegExportUsesTheChosenQuality) {
    Document* d = paintedDocument(QSize(200, 200));
    for (int y = 0; y < 200; y += 3)
        (void)d->fillLayer(d->currentLayerId(), QColor((y * 7) % 256, y % 256, 99));
    const DocumentFormat& jpeg = *FormatRegistry::instance().byId(QStringLiteral("jpeg"));
    qint64 sizes[2];
    int i = 0;
    for (int quality : {5, 95}) {
        ExportOptions o;
        o.quality = quality;
        files->optionsAnswer = o;
        files->exportAnswer = path(quality == 5 ? "low.jpg" : "high.jpg");
        ASSERT_TRUE(files->exportAs(d, jpeg));
        QFile f(files->exportAnswer);
        ASSERT_TRUE(f.open(QIODevice::ReadOnly));
        EXPECT_TRUE(f.read(2) == QByteArray("\xff\xd8", 2));
        sizes[i++] = f.size();
    }
    EXPECT_LT(sizes[0], sizes[1]);
}

TEST_F(FileUiTest, ErrorsAreShownAndNothingIsCreated) {
    EXPECT_FALSE(files->openFile(path("missing.doodle")));
    ASSERT_EQ(files->errors.size(), 1);
    EXPECT_TRUE(files->errors[0].contains(QStringLiteral("missing.doodle")));

    Document* d = paintedDocument();
    files->saveAnswer = path("good.doodle");
    files->saveFormat = QStringLiteral("doodle");
    ASSERT_TRUE(files->saveAs(d));
    QFile f(path("good.doodle"));
    ASSERT_TRUE(f.open(QIODevice::ReadWrite));
    QByteArray bytes = f.readAll();
    f.resize(bytes.size() / 2);
    f.close();
    tabs.requestCloseTab(0);
    EXPECT_FALSE(files->openFile(path("good.doodle")));
    ASSERT_EQ(files->errors.size(), 2);
    EXPECT_TRUE(files->errors[1].contains(QStringLiteral("incomplete")));
    EXPECT_EQ(tabs.count(), 0);

    QFile junk(path("junk.doodle"));
    ASSERT_TRUE(junk.open(QIODevice::WriteOnly));
    junk.write("this is no canvas at all");
    junk.close();
    EXPECT_FALSE(files->openFile(path("junk.doodle")));
    EXPECT_TRUE(files->errors[2].contains(QStringLiteral("not an Doodlebold file")));

    Document* e = paintedDocument();
    (void)e->addLayer();
    files->saveAnswer = path("no/such/folder/x.doodle");
    EXPECT_FALSE(files->saveAs(e));
    EXPECT_EQ(files->errors.size(), 4);
    EXPECT_TRUE(e->isModified());
    EXPECT_TRUE(e->filePath().isEmpty());
}

TEST_F(FileUiTest, NotesOfAnImportAreShown) {
    ASSERT_TRUE(files->openFile(QStringLiteral(DOODLEBOLD_FIXTURE_DIR "/imagemagick-8bit.psd")));
    EXPECT_FALSE(files->notes.isEmpty());
    EXPECT_EQ(doc()->layers().layerCount(), 2);
}

// An older file with a hidden track's layer on the canvas (test_older_files.cpp) says once where the layer went, and, saved, no more.
TEST_F(FileUiTest, OpenTellsOfHiddenLayer) {
    const QString older = path("older.doodle");
    ASSERT_TRUE(QFile::copy(QStringLiteral(DOODLEBOLD_FIXTURE_DIR "/older-doodle/0.1.52/hidden-layer.doodle"), older));
    ASSERT_TRUE(files->openFile(older));
    ASSERT_EQ(files->notes.size(), 1);
    EXPECT_TRUE(files->notes[0].contains(QStringLiteral("“Track 2” was hidden"))) << qPrintable(files->notes[0]);
    files->saveAnswer = path("saved.doodle");
    ASSERT_TRUE(files->saveAs(doc()));
    ASSERT_TRUE(QFile::copy(path("saved.doodle"), path("again.doodle")));  // under another name: the saved one is open
    ASSERT_TRUE(files->openFile(path("again.doodle")));
    EXPECT_EQ(files->notes.size(), 1);
}

TEST_F(FileUiTest, RecentFilesNewestFirst) {
    EXPECT_TRUE(files->recentFiles().isEmpty());
    for (int i = 0; i < FileController::kMaxRecent + 3; ++i) {
        const QString p = path(qPrintable(QStringLiteral("p%1.png").arg(i)));
        ASSERT_TRUE(solid(QSize(4, 4), Qt::red).save(p));
        ASSERT_TRUE(files->openFile(p));
    }
    const QStringList recent = files->recentFiles();
    ASSERT_EQ(recent.size(), FileController::kMaxRecent);
    EXPECT_TRUE(recent.first().endsWith(QStringLiteral("p12.png")));
    EXPECT_TRUE(recent.last().endsWith(QStringLiteral("p3.png")));
    files->clearRecent();
    EXPECT_TRUE(files->recentFiles().isEmpty());
}

TEST_F(FileUiTest, CloseCanSaveFirst) {
    Document* d = paintedDocument();
    (void)d->addLayer();
    tabs.choice = DocumentTabs::UnsavedChoice::Save;
    files->saveAnswer.clear();
    files->saveFormat = QStringLiteral("doodle");
    EXPECT_FALSE(tabs.requestCloseTab(0));
    EXPECT_EQ(tabs.count(), 1);
    EXPECT_TRUE(d->isModified());

    files->saveAnswer = path("closing.doodle");
    EXPECT_TRUE(tabs.requestCloseTab(0));
    EXPECT_EQ(tabs.count(), 0);
    EXPECT_TRUE(QFile::exists(path("closing.doodle")));
    EXPECT_TRUE(io::loadFile(path("closing.doodle")).ok());
}

class FileMenuTest : public testing::Test {
protected:
    void SetUp() override {
        QStandardPaths::setTestModeEnabled(true);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir.path());
        test::applyTheme();
        QFile::remove(ToolBoxStore::defaultPath());
        window = std::make_unique<MainWindow>();
        window->newDocument();  // before show(): the offscreen platform cannot paint a canvas added to a visible window
        window->show();
        QCoreApplication::processEvents();
    }
    void TearDown() override { QFile::remove(ToolBoxStore::defaultPath()); }

    QAction* command(const char* id) const { return window->command(QString::fromLatin1(id)); }

    QTemporaryDir dir, settingsDir;
    std::unique_ptr<MainWindow> window;
};

TEST_F(FileMenuTest, ActionsThatNeedACanvasFollowTheTabs) {
    QAction* save = command("file.save");
    QAction* exportPng = command("file.export.png");
    ASSERT_TRUE(save && exportPng);
    EXPECT_TRUE(save->isEnabled());
    EXPECT_TRUE(exportPng->isEnabled());
    window->tabs()->requestCloseTab(0);
    EXPECT_EQ(window->tabs()->count(), 0);
    EXPECT_FALSE(save->isEnabled());
    EXPECT_FALSE(exportPng->isEnabled());
    EXPECT_TRUE(command("file.open")->isEnabled());
    EXPECT_TRUE(command("file.new")->isEnabled());
    EXPECT_EQ(window->windowTitle(), QStringLiteral("Doodlebold"));
}

TEST_F(FileMenuTest, StartsWithoutADocument) {
    MainWindow fresh;
    EXPECT_EQ(fresh.tabs()->count(), 0);
    EXPECT_EQ(fresh.tabs()->currentDocument(), nullptr);
    EXPECT_EQ(fresh.windowTitle(), QStringLiteral("Doodlebold"));
}

TEST_F(FileMenuTest, TitleMarksModifiedFiles) {
    Document* d = window->tabs()->currentDocument();
    ASSERT_TRUE(d);
    EXPECT_EQ(window->windowTitle(), d->displayName() + QStringLiteral(" — Doodlebold"));
    (void)d->addLayer();
    EXPECT_EQ(window->windowTitle(), QStringLiteral("*") + d->displayName() + QStringLiteral(" — Doodlebold"));
    d->markSaved(dir.filePath(QStringLiteral("t.psd")), true);
    EXPECT_EQ(window->windowTitle(), QStringLiteral("!t.psd — Doodlebold"));
    d->markSaved(dir.filePath(QStringLiteral("t.doodle")), false);
    EXPECT_EQ(window->windowTitle(), QStringLiteral("t.doodle — Doodlebold"));
}

TEST_F(FileMenuTest, DroppedFilesOpen) {
    ASSERT_TRUE(solid(QSize(24, 16), Qt::blue).save(dir.filePath(QStringLiteral("dropped.png"))));
    ASSERT_TRUE(solid(QSize(12, 12), Qt::green).save(dir.filePath(QStringLiteral("second.png"))));
    ASSERT_EQ(window->tabs()->count(), 1);  // the canvas made by SetUp (the offscreen platform cannot paint a first tab)

    QMimeData mime;
    mime.setUrls({QUrl::fromLocalFile(dir.filePath(QStringLiteral("dropped.png"))),
                  QUrl::fromLocalFile(dir.filePath(QStringLiteral("second.png")))});
    QDragEnterEvent enter(QPoint(10, 10), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(window.get(), &enter);
    EXPECT_TRUE(enter.isAccepted());
    QDropEvent drop(QPointF(10, 10), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(window.get(), &drop);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    QCoreApplication::processEvents();
    ASSERT_EQ(window->tabs()->count(), 3);
    EXPECT_EQ(window->tabs()->currentDocument()->displayName(), QStringLiteral("second.png"));
    EXPECT_EQ(window->windowTitle(), QStringLiteral("second.png — Doodlebold"));
    EXPECT_EQ(window->tabs()->canvasAt(1)->document()->size(), QSize(24, 16));

    QMimeData text;
    text.setText(QStringLiteral("hello"));
    QDragEnterEvent other(QPoint(10, 10), Qt::CopyAction, &text, Qt::LeftButton, Qt::NoModifier);
    other.setAccepted(false);
    QCoreApplication::sendEvent(window.get(), &other);
    EXPECT_FALSE(other.isAccepted());
}

// Dragged with Shift held, a file is offered to be moved. Told that it was, Windows' Explorer deletes it, though it was only read.
TEST_F(FileMenuTest, DroppedFilesAreNeverMoved) {
    ASSERT_TRUE(solid(QSize(24, 16), Qt::blue).save(dir.filePath(QStringLiteral("dropped.png"))));
    QMimeData mime;
    mime.setUrls({QUrl::fromLocalFile(dir.filePath(QStringLiteral("dropped.png")))});
    const Qt::DropActions offered = Qt::CopyAction | Qt::MoveAction | Qt::LinkAction;
    QDragEnterEvent enter(QPoint(10, 10), offered, &mime, Qt::LeftButton, Qt::ShiftModifier);
    enter.setDropAction(Qt::MoveAction);
    QCoreApplication::sendEvent(window.get(), &enter);
    EXPECT_TRUE(enter.isAccepted());
    EXPECT_EQ(enter.dropAction(), Qt::CopyAction);
    QDropEvent drop(QPointF(10, 10), offered, &mime, Qt::LeftButton, Qt::ShiftModifier);
    drop.setDropAction(Qt::MoveAction);
    QCoreApplication::sendEvent(window.get(), &drop);
    EXPECT_TRUE(drop.isAccepted());
    EXPECT_EQ(drop.dropAction(), Qt::CopyAction);
}

TEST_F(FileMenuTest, OpenRecentListsTheLatestFiles) {
    ASSERT_TRUE(solid(QSize(8, 8), Qt::red).save(dir.filePath(QStringLiteral("recent1.png"))));
    window->openFiles({dir.filePath(QStringLiteral("recent1.png"))});
    QAction* recent = window->findChild<QAction*>(QStringLiteral("file.recent"));
    ASSERT_TRUE(recent && recent->menu());
    emit recent->menu()->aboutToShow();
    EXPECT_TRUE(recent->isEnabled());
    ASSERT_GE(recent->menu()->actions().size(), 1);
    EXPECT_TRUE(recent->menu()->actions().first()->text().startsWith(QStringLiteral("&1 ")));
    EXPECT_TRUE(recent->menu()->actions().first()->text().contains(QStringLiteral("recent1.png")));
    const int tabs = window->tabs()->count();
    recent->menu()->actions().first()->trigger();
    EXPECT_EQ(window->tabs()->count(), tabs + 1);
}

namespace {

QMenu* canvasBackgroundMenu(const MainWindow& window) {
    const QAction* a = window.findChild<QAction*>(QStringLiteral("canvas.background"));
    return a ? a->menu() : nullptr;
}

QAction* backgroundAction(QMenu* menu, const QString& label) {
    for (QAction* a : menu->actions())
        if (a->text().remove('&') == label)
            return a;
    return nullptr;
}

}

TEST_F(FileMenuTest, CanvasMenuSitsAfterEdit) {
    QStringList tops;
    for (const QAction* a : window->menuBar()->actions())
        tops << a->text().remove('&');
    const int canvas = int(tops.indexOf(QStringLiteral("Canvas")));
    ASSERT_GE(canvas, 0);
    EXPECT_EQ(tops.at(canvas - 1), QStringLiteral("Edit"));
    EXPECT_EQ(tops.at(canvas + 1), QStringLiteral("Animation"));

    QMenu* menu = canvasBackgroundMenu(*window);
    ASSERT_TRUE(menu);
    QStringList labels;
    for (const QAction* a : menu->actions())
        labels << (a->isSeparator() ? QStringLiteral("---") : a->text().remove('&'));
    EXPECT_EQ(labels, (QStringList{"Background Color…", "---", "White", "Black", "Color", "Transparent (White)", "Transparent (Black)",
                                   "Transparent (Color)", "Transparent (Light Checker)", "Transparent (Dark Checker)"}));
    for (const QAction* a : menu->actions()) {
        if (!a->isSeparator() && a->text() != QStringLiteral("Background Color…")) {
            EXPECT_TRUE(a->isCheckable()) << qPrintable(a->text());
        }
    }
}

TEST_F(FileMenuTest, BackgroundIsCheckedUndoable) {
    Document* d = window->tabs()->currentDocument();
    ASSERT_TRUE(d);
    QMenu* menu = canvasBackgroundMenu(*window);
    ASSERT_TRUE(menu);
    emit menu->aboutToShow();
    EXPECT_TRUE(backgroundAction(menu, QStringLiteral("White"))->isChecked());
    EXPECT_FALSE(backgroundAction(menu, QStringLiteral("Black"))->isChecked());

    const int steps = d->undoStack()->count();
    backgroundAction(menu, QStringLiteral("Transparent (Dark Checker)"))->trigger();
    EXPECT_EQ(d->background().mode, BackgroundMode::TransparencyDarkChecker);
    EXPECT_EQ(d->undoStack()->count(), steps + 1);
    EXPECT_EQ(d->projection().pixel(0, 0), d->background().backdrop(d->size()).a);
    emit menu->aboutToShow();
    EXPECT_TRUE(backgroundAction(menu, QStringLiteral("Transparent (Dark Checker)"))->isChecked());
    EXPECT_FALSE(backgroundAction(menu, QStringLiteral("White"))->isChecked());

    backgroundAction(menu, QStringLiteral("Black"))->trigger();
    EXPECT_EQ(d->background().mode, BackgroundMode::Black);
    EXPECT_EQ(d->projection().pixelColor(0, 0), QColor(Qt::black));
    d->undoStack()->undo();
    EXPECT_EQ(d->background().mode, BackgroundMode::TransparencyDarkChecker);
    d->undoStack()->undo();
    EXPECT_EQ(d->background().mode, BackgroundMode::White);
    const int count = d->undoStack()->count();
    backgroundAction(menu, QStringLiteral("White"))->trigger();
    EXPECT_EQ(d->undoStack()->count(), count);
}

TEST_F(FileMenuTest, CanvasBackgroundActionsNeedACanvas) {
    window->tabs()->requestCloseTab(0);
    ASSERT_EQ(window->tabs()->count(), 0);
    QMenu* menu = canvasBackgroundMenu(*window);
    ASSERT_TRUE(menu);
    for (const QAction* a : menu->actions()) {
        if (!a->isSeparator()) {
            EXPECT_FALSE(a->isEnabled()) << qPrintable(a->text());
        }
    }
}

TEST(DialogScreenshots, NewCanvasAndJpegQualityRender) {
    test::applyTheme();
    {
        NewCanvasValues v;
        v.pixels = QSize(2894, 4093);
        v.resolution = 350;
        v.sizeUnit = SizeUnit::Millimeters;
        NewCanvasDialog dlg(QStringLiteral("NewCanvas1"), v, defaultCanvasPresets());
        dlg.show();
        EXPECT_TRUE(test::saveScreenshot(dlg.grab(), QStringLiteral("new_canvas_dialog")));
    }
    {
        CanvasPreset start;
        start.width = 210;
        start.height = 297;
        start.sizeUnit = SizeUnit::Millimeters;
        start.resolution = 350;
        PresetEditDialog dlg(start);
        dlg.show();
        EXPECT_TRUE(test::saveScreenshot(dlg.grab(), QStringLiteral("register_preset_dialog")));
    }
    {
        PresetListDialog dlg(defaultCanvasPresets(), NewCanvasValues{});
        dlg.show();
        EXPECT_TRUE(test::saveScreenshot(dlg.grab(), QStringLiteral("configure_presets_dialog")));
    }
    {
        JpegQualityDialog dlg(detailedCanvas(), ExportOptions{}, 72.0);
        dlg.show();
        waitUntilIdle(dlg);
        EXPECT_TRUE(test::saveScreenshot(dlg.grab(), QStringLiteral("jpeg_quality_dialog")));
    }
}

TEST(NewCanvasLink, KeepsProportionRemembered) {
    QStandardPaths::setTestModeEnabled(true);
    AppOptions::settings().remove(QStringLiteral("newCanvas/linkSize"));
    const NewCanvasValues values;
    {
        NewCanvasDialog dlg(QStringLiteral("a"), values, defaultCanvasPresets());
        auto* fields = dlg.fields();
        QToolButton* link = fields->linkSizeButton();
        ASSERT_TRUE(link);
        EXPECT_FALSE(link->isChecked()) << "off until the user turns it on";
        type(fields->widthEdit(), QStringLiteral("200"));
        type(fields->heightEdit(), QStringLiteral("100"));
        type(fields->widthEdit(), QStringLiteral("300"));
        EXPECT_EQ(fields->heightEdit()->text(), QStringLiteral("100"));
        type(fields->widthEdit(), QStringLiteral("200"));

        link->click();
        type(fields->widthEdit(), QStringLiteral("400"));
        EXPECT_EQ(fields->heightEdit()->text(), QStringLiteral("200"));
        type(fields->heightEdit(), QStringLiteral("50"));
        EXPECT_EQ(fields->widthEdit()->text(), QStringLiteral("100"));
        EXPECT_DOUBLE_EQ(fields->model().width(), 100.0);
    }
    NewCanvasDialog again(QStringLiteral("a"), values, defaultCanvasPresets());
    EXPECT_TRUE(again.fields()->linkSizeButton()->isChecked()) << "the choice is saved";
    again.fields()->linkSizeButton()->click();
    NewCanvasDialog third(QStringLiteral("a"), values, defaultCanvasPresets());
    EXPECT_FALSE(third.fields()->linkSizeButton()->isChecked());
    AppOptions::settings().remove(QStringLiteral("newCanvas/linkSize"));
}

TEST(NewCanvasLink, TheDialogAsksWindowsForAFixedFrame) {
    NewCanvasDialog dlg(QStringLiteral("a"), NewCanvasValues{}, defaultCanvasPresets());
    EXPECT_TRUE(dlg.windowFlags() & Qt::MSWindowsFixedSizeDialogHint);
}
