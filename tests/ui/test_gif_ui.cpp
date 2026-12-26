#include "../unit/FfmpegTestSupport.h"
#include "../unit/GifTestSupport.h"
#include "ProgressCancel.h"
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
#include <QDir>
#include <QDoubleSpinBox>
#include <QFile>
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

// A controller that answers its questions without dialogs, and has no FFmpeg: a GIF never needs it.
class ScriptedGifs : public AnimationController {
public:
    using AnimationController::AnimationController;
    QString file;
    std::optional<AddVideoChoice> answer;
    std::optional<VideoInto> asked;
    QStringList errors;

protected:
    QString askVideoFile() override { return file; }
    std::optional<AddVideoChoice> askAddGif(const QString&, const GifInfo&, const Animation&, const QSize&, VideoInto into) override {
        asked = into;
        return answer;
    }
    void showError(const QString&, const QString& text) override { errors << text; }
};

AddVideoChoice atRate(double fps) {
    AddVideoChoice c;
    c.fps = fps;
    c.opacity = AddVideoChoice::kDefaultOpacity;
    return c;
}

struct GifRig {
    TimelinePanel panel;
    ScriptedGifs controller{&panel, [](bool) { return std::optional<FfmpegTools>(); }, nullptr};
    std::vector<std::unique_ptr<Document>> made;
    GifRig() {
        QStandardPaths::setTestModeEnabled(true);
        QObject::connect(&controller, &AnimationController::documentCreated, [this](Document* d) { made.emplace_back(d); });
    }
    ~GifRig() { controller.setDocument(nullptr); }
};

}

// File › New from File… on a GIF: the dialog for a new canvas, then the GIF's pictures as the frames of a track of their own, at the
// rate chosen, its length kept: a picture on several beats is one frame held for them. No FFmpeg.
TEST(GifNewFromFile, GifKeepsItsLength) {
    QTemporaryDir dir;
    GifRig rig;
    rig.controller.file = threePictureGif(dir);
    struct Expected {
        double fps;
        int frames;
        std::vector<int> holds;
    };
    // Its pictures show 0.1, 0.2 and 0.1 s: at 5 fps the first is skipped, at 10 the green one is held, at 20 every one.
    for (const auto& [fps, frames, holds] : {Expected{5.0, 2, {1, 1}}, Expected{10.0, 3, {1, 2, 1}}, Expected{20.0, 3, {2, 4, 2}}}) {
        AddVideoChoice choice = atRate(fps);
        choice.loop = false;
        rig.controller.answer = choice;
        ASSERT_TRUE(rig.controller.newFromFile()) << rig.controller.errors.join(QLatin1Char('\n')).toStdString();
        EXPECT_EQ(rig.controller.asked, VideoInto::NewCanvas);
        ASSERT_FALSE(rig.made.empty());
        const Document& doc = *rig.made.back();
        const Animation& a = doc.animation();
        EXPECT_EQ(doc.size(), QSize(8, 6));
        EXPECT_DOUBLE_EQ(a.fps, fps);
        EXPECT_FALSE(a.loop);
        EXPECT_TRUE(a.view.timelineShown);
        const AnimationTrack& gif = a.tracks.front();  // under the drawings, as a video's
        EXPECT_EQ(gif.name, QStringLiteral("walk"));
        ASSERT_EQ(gif.frameCount(), frames) << fps;
        for (int f = 0; f < frames; ++f)
            EXPECT_EQ(gif.holdOf(f), holds[std::size_t(f)]) << fps << " frame " << f;
        EXPECT_DOUBLE_EQ(gif.totalBeats() / fps, 0.4);  // the GIF's length, at every rate
    }
    EXPECT_TRUE(rig.controller.errors.isEmpty());
}

TEST(GifNewFromFile, CancelMakesNoCanvas) {
    QTemporaryDir dir;
    GifRig rig;
    const QString path = threePictureGif(dir);
    rig.controller.file = path;
    EXPECT_FALSE(rig.controller.newFromFile());  // no answer: Cancel
    EXPECT_TRUE(rig.made.empty());

    // Add Video on a GIF: the same dialog, for this canvas; its pictures under the drawings, at the animation's rate when fitted.
    Document doc(QSize(16, 12), Qt::white);
    rig.controller.setDocument(&doc);
    AddVideoChoice fit = atRate(10.0);
    fit.follow = false;
    rig.controller.answer = fit;
    ASSERT_TRUE(rig.controller.addVideoFile(&doc, path)) << rig.controller.errors.join(QLatin1Char('\n')).toStdString();
    EXPECT_EQ(rig.controller.asked, VideoInto::ThisCanvas);
    const Animation& a = doc.animation();
    EXPECT_DOUBLE_EQ(a.fps, 12.0);  // the animation's own, kept
    ASSERT_EQ(a.trackCount(), 2);
    EXPECT_EQ(a.tracks.front().totalBeats(), 4);  // 0.4 s at 12 fps: 4.8 beats, 4 whole ones
    // Middles at 0.04, 0.12, 0.21 and 0.29 s: red, then green held three beats; blue, from 0.3 s, falls past the last whole beat.
    EXPECT_EQ(a.tracks.front().frameCount(), 2);
    EXPECT_EQ(a.tracks.front().holdOf(1), 3);
    EXPECT_EQ(doc.layers().root().children.front().props.name, QStringLiteral("walk.gif · 1"));
}

TEST(GifNewFromFile, OpenHandsGifToNewFromFile) {
    QTemporaryDir dir, settingsDir;
    QStandardPaths::setTestModeEnabled(true);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir.path());
    DocumentTabs tabs(nullptr);
    FileController files(&tabs, FormatRegistry::instance(), nullptr);
    QObject::connect(&files, &FileController::documentCreated, &tabs, [&](Document* d, bool) { tabs.addDocument(d); });
    QStringList handed;
    bool opens = false;
    files.setAnimationOpener([&](const QString& path) {
        handed << path;
        return opens;
    });
    const QString path = threePictureGif(dir);
    EXPECT_FALSE(files.openFile(path));  // cancelled there
    EXPECT_EQ(handed, QStringList{path});
    EXPECT_TRUE(files.recentFiles().isEmpty());
    opens = true;
    EXPECT_TRUE(files.openFile(path));
    EXPECT_EQ(files.recentFiles().value(0), QFileInfo(path).canonicalFilePath());

    test::GifTestFile one;
    one.width = 5;
    one.height = 4;
    one.palette = {QColor(10, 20, 30)};
    one.pictures = {test::filledPicture(5, 4, 0, 10)};
    const QString still = dir.filePath(QStringLiteral("still.gif"));
    ASSERT_TRUE(test::writeGif(still, one));
    ASSERT_TRUE(files.openFile(still));
    EXPECT_EQ(handed.size(), 2);  // not handed on
    ASSERT_TRUE(tabs.currentDocument());
    EXPECT_FALSE(tabs.currentDocument()->animation().isAnimation());
    EXPECT_EQ(tabs.currentDocument()->size(), QSize(5, 4));
}

namespace {

// A GIF of 261 pictures of 30 fps, 8.7 s, as the approved mock's.
GifInfo mockGif() {
    GifInfo info;
    info.size = QSize(480, 852);
    info.delaysMs.assign(261, 30);
    for (std::size_t i = 2; i < info.delaysMs.size(); i += 3)
        info.delaysMs[i] = 40;  // 1/30 s in whole hundredths: 3, 3, 4 …
    info.loopCount = -1;
    return info;
}

std::unique_ptr<AddVideoDialog> gifDialog(const GifInfo& info, VideoInto into, const Animation& animation = {}) {
    VideoInfo shown;
    shown.size = info.size;
    shown.fps = gifFrameRate(info);
    shown.seconds = info.seconds();
    FrameCosts estimate;
    estimate.jpeg = {{4.2e5, 3.1e5}, {2.8e5, 2.1e5}, {1.6e5, 1.2e5}};
    estimate.lossless = estimate.jpeg;
    return std::make_unique<AddVideoDialog>(QStringLiteral("m2-res_852p.gif"), shown, animation, into == VideoInto::NewCanvas ? info.size : QSize(2000, 1500),
                                            nullptr, estimate, into, &info);
}

bool shown(QWidget* parent, const char* name) {
    auto* w = parent->findChild<QWidget*>(QString::fromLatin1(name));
    return w && w->isVisibleTo(parent);
}

}

TEST(GifDialogs, GifDialogRowsForGif) {
    test::applyTheme();
    const GifInfo info = mockGif();
    auto dialog = gifDialog(info, VideoInto::NewCanvas);
    EXPECT_EQ(dialog->windowTitle(), QStringLiteral("New from File"));
    auto* own = dialog->findChild<QPushButton*>(QStringLiteral("videoRateSource"));
    ASSERT_TRUE(own);
    EXPECT_EQ(own->text(), QStringLiteral("GIF's own 30"));
    EXPECT_TRUE(own->isChecked());
    for (const char* hidden : {"videoKeepSound", "videoSpliceStart", "videoCacheJpeg", "videoOpacity", "videoFollow", "videoAddAt"})
        EXPECT_FALSE(shown(dialog.get(), hidden)) << hidden;
    ASSERT_TRUE(shown(dialog.get(), "videoLoop"));
    auto* loop = dialog->findChild<QCheckBox*>(QStringLiteral("videoLoop"));
    EXPECT_EQ(loop->text(), QStringLiteral("Play in a loop, as the GIF does"));
    EXPECT_TRUE(loop->isChecked());
    EXPECT_TRUE(dialog->summary().startsWith(QStringLiteral("<b>261 frames</b> at 30 fps, 8.7 s as the GIF plays.")))
        << dialog->summary().toStdString();
    auto* about = dialog->findChild<QLabel*>(QStringLiteral("videoAbout"));
    EXPECT_EQ(about->text(), QStringLiteral("<b>m2-res_852p.gif</b> · 480 × 852 · 261 pictures · 8.7 s · 30 fps · loops forever"));
    dialog->show();
    QApplication::processEvents();
    EXPECT_TRUE(test::saveScreenshot(dialog->grab(), QStringLiteral("new-from-file-gif")));
    // Add Video on a GIF: no Loop; Timing, Add at and Opacity as for a video.
    auto add = gifDialog(info, VideoInto::ThisCanvas);
    EXPECT_EQ(add->windowTitle(), QStringLiteral("Add Video"));
    EXPECT_FALSE(add->findChild<QCheckBox*>(QStringLiteral("videoLoop")));
    for (const char* kept : {"videoOpacity", "videoFollow", "videoAddAt"})
        EXPECT_TRUE(shown(add.get(), kept)) << kept;
    EXPECT_FALSE(shown(add.get(), "videoKeepSound"));
}

TEST(GifDialogs, SummaryFollowsRate) {
    test::applyTheme();
    for (const VideoInto into : {VideoInto::NewCanvas, VideoInto::ThisCanvas}) {
        auto dialog = gifDialog(mockGif(), into);
        dialog->show();
        QApplication::processEvents();
        const QSize size = dialog->size();
        const auto click = [&](const char* name) {
            auto* b = dialog->findChild<QAbstractButton*>(QString::fromLatin1(name));
            ASSERT_TRUE(b) << name;
            b->click();
            QApplication::processEvents();
            EXPECT_EQ(dialog->size(), size) << name;
        };
        click("videoRate12");
        EXPECT_TRUE(dialog->summary().startsWith(
            QStringLiteral("<b>104 frames</b> at 12 fps, 8.7 s as the GIF plays; 157 of its 261 pictures are skipped.")))
            << dialog->summary().toStdString();
        if (into == VideoInto::NewCanvas)
            EXPECT_TRUE(test::saveScreenshot(dialog->grab(), QStringLiteral("new-from-file-gif-12fps")));
        click("videoRate24");
        EXPECT_TRUE(dialog->summary().startsWith(QStringLiteral("<b>208 frames</b> at 24 fps")));
        click("videoRateSource");
        EXPECT_TRUE(dialog->summary().startsWith(QStringLiteral("<b>261 frames</b> at 30 fps, 8.7 s as the GIF plays.")));
        click("videoRateCustom");
        dialog->findChild<QDoubleSpinBox*>(QStringLiteral("videoCustomRate"))->setValue(Animation::kMaxFps);
        QApplication::processEvents();
        // Above its own rate: a frame a picture, held (its 30, 30 and 40 ms pictures, 1/30 s rounded to hundredths, two beats each).
        EXPECT_TRUE(dialog->summary().startsWith(QStringLiteral("<b>261 frames</b> at 60 fps, held 2 beats each, 8.7 s as the GIF plays.")))
            << dialog->summary().toStdString();
        EXPECT_EQ(dialog->size(), size);
        click("videoScale50");
        if (into == VideoInto::ThisCanvas) {
            click("videoKeepTiming");
            click("videoFollow");
        }
    }
}

TEST(GifDialogs, ExportSaysFramesAndSize) {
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

TEST(GifExportUi, ExportedGifOpensAgain) {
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

// Cancel on Export GIF's progress stops the export: no part of a file is left beside it or in the cache, it is no error, and the canvas can
// be exported again.
TEST(GifExportUi, CancelStopsTheGifExport) {
    if (!test::systemFfmpeg())
        GTEST_SKIP() << "no FFmpeg on this machine";
    QStandardPaths::setTestModeEnabled(true);
    QTemporaryDir dir;
    TimelinePanel panel;
    ScriptedGifExport controller(&panel, [](bool) { return test::systemFfmpeg(); }, nullptr);
    Document doc(QSize(32, 24), Qt::white);
    ASSERT_TRUE(doc.newFrame());
    ASSERT_TRUE(doc.fillLayer(doc.currentLayerId(), QColor(30, 30, 200)));
    ASSERT_TRUE(doc.makeComposite({{0, 0}, {0, 1}}));
    ASSERT_TRUE(doc.setFramesHold({0}, AnimationFrame::kMaxBlockBeats));  // seconds of writing: Cancel comes long before the end
    controller.setDocument(&doc);
    QStringList messages;
    QObject::connect(&controller, &AnimationController::message, [&](const QString& text) { messages << text; });
    GifExportSettings s;
    s.fps = doc.animation().fps;
    controller.settings = s;
    controller.path = dir.filePath(QStringLiteral("anim.gif"));
    {
        const test::ProgressCancel cancel(controller.path);
        EXPECT_FALSE(controller.exportGif());
        EXPECT_TRUE(cancel.pressed);
        EXPECT_EQ(cancel.title, QStringLiteral("Export GIF"));
        EXPECT_EQ(cancel.text, QStringLiteral("Writing the GIF …"));
    }
    EXPECT_EQ(messages, QStringList{QStringLiteral("Export cancelled")});
    EXPECT_TRUE(controller.errors.isEmpty());
    EXPECT_TRUE(QDir(dir.path()).isEmpty()) << "part of a file was left";
    const QDir cache(QStandardPaths::writableLocation(QStandardPaths::CacheLocation));
    EXPECT_TRUE(cache.entryList({QStringLiteral("gif-export-*")}, QDir::Dirs).isEmpty());
    ASSERT_TRUE(doc.setFramesHold({0}, 2));
    EXPECT_TRUE(controller.exportGif()) << controller.errors.join(QLatin1Char('\n')).toStdString();
    controller.setDocument(nullptr);
}

// With a composite open the whole canvas is still what is written: the same file, open or closed.
TEST(GifExportUi, AnOpenCompositeExportsTheCanvas) {
    if (!test::systemFfmpeg())
        GTEST_SKIP() << "no FFmpeg on this machine";
    QStandardPaths::setTestModeEnabled(true);
    QTemporaryDir dir;
    TimelinePanel panel;
    ScriptedGifExport controller(&panel, [](bool) { return test::systemFfmpeg(); }, nullptr);
    Document doc(QSize(32, 24), Qt::white);
    for (const QColor& c : {QColor(200, 30, 30), QColor(30, 30, 200), QColor(30, 160, 30)}) {
        if (!doc.currentLayer()->pixels.isEmpty()) {
            ASSERT_TRUE(doc.newFrame());
        }
        ASSERT_TRUE(doc.fillLayer(doc.currentLayerId(), c));
    }
    const auto made = doc.makeComposite({{0, 0}, {0, 1}});
    ASSERT_TRUE(made);
    ASSERT_TRUE(doc.repeatComposite(0, 0, 2));
    controller.setDocument(&doc);
    GifExportSettings s;
    s.fps = doc.animation().fps;
    controller.settings = s;
    const auto written = [&](const QString& name) {
        controller.path = dir.filePath(name);
        EXPECT_TRUE(controller.exportGif()) << controller.errors.join(QLatin1Char('\n')).toStdString();
        QFile file(controller.path);
        EXPECT_TRUE(file.open(QIODevice::ReadOnly));
        return file.readAll();
    };
    const QByteArray closed = written(QStringLiteral("closed.gif"));
    const auto info = readGifInfo(controller.path);
    ASSERT_TRUE(info) << info.error().toStdString();
    EXPECT_EQ(info.value().pictureCount(), 5);
    ASSERT_TRUE(doc.openComposite(made.value()));
    EXPECT_EQ(written(QStringLiteral("open.gif")), closed);
    EXPECT_EQ(doc.openCompositeId(), made.value());
    controller.setDocument(nullptr);
}

TEST(GifMainWindow, OpenGifShowsDialogThenTimeline) {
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
    EXPECT_EQ(window.command(QStringLiteral("file.newFromVideo"))->text(), QStringLiteral("New from File…"));
    // Drag and drop and Open Recent open their files as Open does: New from File's dialog shows, and Create is clicked.
    QString title;
    QTimer::singleShot(0, [&] {
        auto* dialog = qobject_cast<AddVideoDialog*>(QApplication::activeModalWidget());
        if (dialog) {
            title = dialog->windowTitle();
            dialog->accept();
        }
    });
    window.openFiles({path});
    QApplication::processEvents();
    EXPECT_EQ(title, QStringLiteral("New from File"));
    Document* doc = window.tabs()->currentDocument();
    ASSERT_TRUE(doc);
    EXPECT_EQ(doc->animation().tracks.front().frameCount(), 3);  // 0.4 s at the GIF's own 10 fps, the green picture held two beats
    EXPECT_EQ(doc->animation().tracks.front().totalBeats(), 4);
    EXPECT_TRUE(window.animation()->timelineShown());
    EXPECT_TRUE(window.tabs()->timelinePanel()->isVisible());
}
