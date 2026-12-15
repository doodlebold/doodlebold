#include "../unit/FfmpegTestSupport.h"
#include "../unit/GifTestSupport.h"
#include "ScreenshotSupport.h"

#include "core/animation/AnimationGif.h"
#include "core/document/Document.h"
#include "core/io/FormatRegistry.h"
#include "core/options/AppOptions.h"
#include "ui/DocumentTabs.h"
#include "ui/FileController.h"
#include "ui/MainWindow.h"
#include "ui/animation/AnimationController.h"
#include "ui/animation/AnimationDialogs.h"
#include "ui/animation/TimelinePanel.h"

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QDoubleSpinBox>
#include <QImageReader>
#include <QLabel>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>

#include <gtest/gtest.h>

#include <memory>

using namespace doodlebold;

namespace {

// Three pictures of 8 × 6, red, green and blue, shown 0.1, 0.2 and 0.1 s, looping forever.
QString threePictureGif(const QTemporaryDir& dir, const char* name = "walk.gif") {
    test::GifTestFile f;
    f.width = 8;
    f.height = 6;
    f.palette = {QColor(255, 0, 0), QColor(0, 255, 0), QColor(0, 0, 255), QColor(255, 255, 255)};
    f.loop = 0;
    f.pictures = {test::filledPicture(8, 6, 0, 10), test::filledPicture(8, 6, 1, 20), test::filledPicture(8, 6, 2, 10)};
    const QString path = dir.filePath(QString::fromLatin1(name));
    EXPECT_TRUE(test::writeGif(path, f));
    return path;
}

class ScriptedGifFiles : public FileController {
public:
    using FileController::FileController;
    std::optional<GifOpenChoice> gifAnswer;
    int gifAsked = 0;
    QStringList errors;

protected:
    std::optional<GifOpenChoice> askOpenGif(const QString&, const GifInfo&) override {
        ++gifAsked;
        return gifAnswer;
    }
    void showError(const QString&, const QString& text) override { errors << text; }
};

class GifFileTest : public testing::Test {
protected:
    void SetUp() override {
        QStandardPaths::setTestModeEnabled(true);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir.path());
        files = std::make_unique<ScriptedGifFiles>(&tabs, FormatRegistry::instance(), nullptr);
        QObject::connect(files.get(), &FileController::documentCreated, &tabs, [this](Document* d, bool) { tabs.addDocument(d); });
    }
    QTemporaryDir dir, settingsDir;
    DocumentTabs tabs{nullptr};
    std::unique_ptr<ScriptedGifFiles> files;
};

}

TEST_F(GifFileTest, AGifOfSeveralPicturesOpensAsAnAnimationAfterItsDialog) {
    const QString path = threePictureGif(dir);
    GifOpenChoice choice;
    choice.fps = 10.0;
    choice.loop = false;
    files->gifAnswer = choice;
    ASSERT_TRUE(files->openFile(path)) << files->errors.join(QLatin1Char('\n')).toStdString();
    EXPECT_EQ(files->gifAsked, 1);
    Document* doc = tabs.currentDocument();
    ASSERT_TRUE(doc);
    const Animation& a = doc->animation();
    ASSERT_EQ(a.trackCount(), 1);
    EXPECT_EQ(a.frameCount(), 3);
    EXPECT_EQ(a.totalBeats(), 4);  // the green picture held two beats
    EXPECT_FALSE(a.loop);
    EXPECT_TRUE(a.view.timelineShown);
    EXPECT_EQ(doc->size(), QSize(8, 6));
    EXPECT_EQ(doc->displayName(), QStringLiteral("walk.gif"));
    EXPECT_TRUE(doc->filePath().isEmpty());  // Save asks where it goes, as for a JPEG
    EXPECT_FALSE(doc->undoStack()->canUndo());
    EXPECT_EQ(files->recentFiles().value(0), QFileInfo(path).canonicalFilePath());
}

TEST_F(GifFileTest, CancelOpensNothingAndOnePictureOpensAsAPicture) {
    const QString path = threePictureGif(dir);
    ASSERT_FALSE(files->openFile(path));  // no answer: Cancel
    EXPECT_EQ(files->gifAsked, 1);
    EXPECT_EQ(tabs.count(), 0);

    test::GifTestFile one;
    one.width = 5;
    one.height = 4;
    one.palette = {QColor(10, 20, 30)};
    one.pictures = {test::filledPicture(5, 4, 0, 10)};
    const QString still = dir.filePath(QStringLiteral("still.gif"));
    ASSERT_TRUE(test::writeGif(still, one));
    ASSERT_TRUE(files->openFile(still));
    EXPECT_EQ(files->gifAsked, 1);  // no dialog
    ASSERT_TRUE(tabs.currentDocument());
    EXPECT_FALSE(tabs.currentDocument()->animation().isAnimation());
    EXPECT_EQ(tabs.currentDocument()->size(), QSize(5, 4));
}

TEST(GifDialogs, OpenGifStartsAtTheGifsOwnTimingRateAndLoop) {
    QTemporaryDir dir;
    const auto info = readGifInfo(threePictureGif(dir));
    ASSERT_TRUE(info);
    OpenGifDialog dialog(QStringLiteral("walk.gif"), info.value());
    const GifOpenChoice c = dialog.choice();
    EXPECT_EQ(c.timing, GifTiming::OwnDelays);
    EXPECT_DOUBLE_EQ(c.fps, 10.0);
    EXPECT_TRUE(c.loop);
    EXPECT_EQ(dialog.summary(), QStringLiteral("<b>3 frames</b> on one track, each a layer of the whole picture."));
    auto* about = dialog.findChild<QLabel*>(QStringLiteral("gifAbout"));
    ASSERT_TRUE(about);
    EXPECT_EQ(about->text(), QStringLiteral("<b>walk.gif</b> · 8 × 6 · 3 pictures · 0.4 s · loops forever"));
    EXPECT_EQ(dialog.findChild<QDoubleSpinBox*>(QStringLiteral("gifRate"))->text(), QStringLiteral("10 fps"));
    test::applyTheme();
    dialog.show();
    QApplication::processEvents();
    EXPECT_TRUE(test::saveScreenshot(dialog.grab(), QStringLiteral("gif-open-dialog")));
    dialog.findChild<QAbstractButton*>(QStringLiteral("gifTimingEach"))->click();
    dialog.findChild<QDoubleSpinBox*>(QStringLiteral("gifRate"))->setValue(24.0);
    EXPECT_EQ(dialog.choice().timing, GifTiming::OneFrameEach);
    EXPECT_DOUBLE_EQ(dialog.choice().fps, 24.0);
}

TEST(GifDialogs, ExportGifSaysTheFramesLengthAndAboutHowLarge) {
    Animation a;
    a.tracks.resize(1);
    a.tracks[0].frames.resize(48);
    a.fps = 24.0;
    ExportGifDialog dialog(a, QSize(480, 360));
    GifExportSettings s = dialog.settings();
    EXPECT_FALSE(s.playRange);
    EXPECT_DOUBLE_EQ(s.fps, 24.0);
    EXPECT_EQ(s.scale, 100);
    EXPECT_EQ(s.loop, GifLoop::Forever);
    EXPECT_TRUE(s.dither);
    EXPECT_FALSE(s.transparent);
    EXPECT_TRUE(dialog.summary().startsWith(QStringLiteral("<b>48 frames</b> at 24 fps, 2.0 s. About ")));
    dialog.findChild<QAbstractButton*>(QStringLiteral("gifRateLighter"))->click();
    dialog.findChild<QAbstractButton*>(QStringLiteral("gifScale50"))->click();
    dialog.findChild<QAbstractButton*>(QStringLiteral("gifLoopTimes"))->click();
    dialog.findChild<QCheckBox*>(QStringLiteral("gifTransparent"))->setChecked(true);
    s = dialog.settings();
    EXPECT_DOUBLE_EQ(s.fps, 12.0);
    EXPECT_EQ(s.scale, 50);
    EXPECT_EQ(s.loop, GifLoop::Times);
    EXPECT_EQ(s.times, GifExportSettings::kLeastTimes);
    EXPECT_TRUE(s.transparent);
    EXPECT_TRUE(dialog.summary().startsWith(QStringLiteral("<b>24 frames</b> at 12 fps, 2.0 s. About ")));
    test::applyTheme();
    ExportGifDialog fresh(a, QSize(480, 360));
    fresh.show();
    QApplication::processEvents();
    EXPECT_TRUE(test::saveScreenshot(fresh.grab(), QStringLiteral("gif-export-dialog")));
}

namespace {

class ScriptedGifExport : public AnimationController {
public:
    using AnimationController::AnimationController;
    std::optional<GifExportSettings> settings;
    QString path;
    QStringList errors;

protected:
    std::optional<GifExportSettings> askExportGif(const Document&) override { return settings; }
    QString askGifPath(const QString&) override { return path; }
    void showError(const QString&, const QString& text) override { errors << text; }
};

}

TEST(GifExportUi, ExportGifWritesTheAnimationAndItOpensAgain) {
    if (!test::systemFfmpeg())
        GTEST_SKIP() << "no FFmpeg on this machine";
    QStandardPaths::setTestModeEnabled(true);
    QTemporaryDir dir;
    TimelinePanel panel;
    ScriptedGifExport controller(&panel, [](bool) { return test::systemFfmpeg(); }, nullptr);
    Document doc(QSize(32, 24), Qt::white);
    ASSERT_TRUE(doc.fillLayer(doc.currentLayerId(), QColor(200, 30, 30)));
    ASSERT_TRUE(doc.newFrame());
    ASSERT_TRUE(doc.fillLayer(doc.currentLayerId(), QColor(30, 30, 200)));
    ASSERT_TRUE(doc.changeHold({1}, +1));
    controller.setDocument(&doc);
    GifExportSettings s;
    s.fps = doc.animation().fps;
    s.loop = GifLoop::Once;
    controller.settings = s;
    controller.path = dir.filePath(QStringLiteral("anim"));  // the suffix is added
    ASSERT_TRUE(controller.exportGif()) << controller.errors.join(QLatin1Char('\n')).toStdString();
    const QString written = controller.path + QStringLiteral(".gif");
    const auto info = readGifInfo(written);
    ASSERT_TRUE(info) << info.error().toStdString();
    EXPECT_EQ(info.value().size, QSize(32, 24));
    EXPECT_EQ(info.value().pictureCount(), 2);
    EXPECT_EQ(info.value().loopCount, 0);
    // The pictures' folder in the cache is gone with the export.
    const QDir cache(QStandardPaths::writableLocation(QStandardPaths::CacheLocation));
    EXPECT_TRUE(cache.entryList({QStringLiteral("gif-export-*")}, QDir::Dirs).isEmpty());
    controller.setDocument(nullptr);
}

TEST(GifMainWindow, OpenFilesOnAGifShowsItsTimelineAndTheExportCommandIsInTheMenu) {
    QStandardPaths::setTestModeEnabled(true);
    test::applyTheme();
    AppOptions::settings().clear();
    QTemporaryDir dir;
    const QString path = threePictureGif(dir);
    MainWindow window;
    window.resize(test::px(1400), test::px(900));
    window.show();
    QApplication::processEvents();
    ASSERT_TRUE(window.command(QStringLiteral("file.exportGif")));
    // Drag and drop and Open Recent open their files as Open does: the dialog shows, and Open is clicked.
    bool shown = false;
    QTimer::singleShot(0, [&] {
        auto* dialog = qobject_cast<OpenGifDialog*>(QApplication::activeModalWidget());
        shown = dialog != nullptr;
        if (dialog)
            dialog->accept();
    });
    window.openFiles({path});
    QApplication::processEvents();
    EXPECT_TRUE(shown);
    Document* doc = window.tabs()->currentDocument();
    ASSERT_TRUE(doc);
    EXPECT_EQ(doc->frameCount(), 3);
    EXPECT_TRUE(window.animation()->timelineShown());
    EXPECT_TRUE(window.tabs()->timelinePanel()->isVisible());
}
