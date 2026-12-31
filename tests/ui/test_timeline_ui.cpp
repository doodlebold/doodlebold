#include "../unit/FfmpegTestSupport.h"
#include "ProgressCancel.h"
#include "ScreenshotSupport.h"

#include "core/animation/AnimationVideo.h"
#include "core/animation/FrameStore.h"
#include "core/document/Document.h"
#include "core/io/FileLimits.h"
#include "core/options/AppOptions.h"
#include "core/raster/TiledImage.h"
#include "core/util/CanvasIdle.h"
#include "ui/ValueBar.h"
#include "ui/CanvasView.h"
#include "ui/DocumentTabs.h"
#include "ui/DoodleboldStyle.h"
#include "ui/MainWindow.h"
#include "ui/PanelCard.h"
#include "ui/Theme.h"
#include "ui/animation/AnimationController.h"
#include "ui/animation/AnimationDialogs.h"
#include "ui/animation/FrameStrip.h"
#include "ui/animation/SoundPlayback.h"
#include "ui/animation/TimelinePanel.h"
#include "ui/animation/TimelineTitleButtons.h"
#include "ui/animation/TimeRuler.h"
#include "ui/animation/FoldedTrackHeaders.h"
#include "ui/animation/TrackHeaders.h"
#include "ui/animation/TrackLabels.h"
#include "core/animation/AnimationOps.h"
#include "ui/panels/LayerPanel.h"
#include "ui/panels/LayerTreeModel.h"
#include "ui/panels/NavigatorPanel.h"

#include <QDataStream>
#include <QDir>
#include <QAbstractButton>
#include <QAction>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QTime>
#include <QTimeEdit>
#include <QApplication>
#include <QDialog>
#include <QPointingDevice>
#include <QTabletEvent>
#include <QElapsedTimer>
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QMdiArea>
#include <QMdiSubWindow>
#include <QPushButton>
#include <QPointer>
#include <QMessageBox>
#include <QRadioButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QWheelEvent>
#include <QWidgetAction>
#include <QStandardPaths>
#include <QSlider>
#include <QContextMenuEvent>
#include <QMenu>
#include <QTimer>

#include <atomic>
#include <thread>
#include <QSpinBox>
#include <QStatusBar>
#include <QKeyEvent>
#include <QSplitter>
#include <QTemporaryDir>
#include <QThread>
#include <QMouseEvent>
#include <QEnterEvent>
#include <QToolButton>
#include <QTreeView>

#include <algorithm>
#include <set>

#include <gtest/gtest.h>

#include <cstdio>
#include <functional>
#include <memory>

using namespace doodlebold;

namespace {

// Add Video's track of `pictures` frames, their pictures not read (none): as many frames as a long video's, quickly.
animation_ops::PictureTrack videoOf(int pictures, bool follow) {
    animation_ops::PictureTrack spec;
    spec.name = QStringLiteral("long");
    spec.pictureName = QStringLiteral("long.mp4");
    spec.pictures = pictures;
    spec.follow = follow;
    spec.fps = 12.0;
    return spec;
}

QImage noPictures(int) {
    return {};
}

void settle() {
    for (int i = 0; i < 5; ++i) {
        QCoreApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    }
}

bool waitFor(const std::function<bool()>& done, int ms) {
    QElapsedTimer clock;
    clock.start();
    while (!done() && clock.elapsed() < ms)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    return done();
}

void mouse(QWidget* w, QEvent::Type type, const QPoint& pos, Qt::KeyboardModifiers mods = {}) {
    const Qt::MouseButtons held = type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::MouseButtons(Qt::LeftButton);
    const Qt::MouseButton button = type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton;
    QMouseEvent e(type, QPointF(pos), w->mapToGlobal(QPointF(pos)), button, held, mods);
    QCoreApplication::sendEvent(w, &e);
}
void press(QWidget* w, const QPoint& pos, Qt::KeyboardModifiers mods = {}) {
    mouse(w, QEvent::MouseButtonPress, pos, mods);
}
void move(QWidget* w, const QPoint& pos) {
    mouse(w, QEvent::MouseMove, pos);
}
void release(QWidget* w, const QPoint& pos, Qt::KeyboardModifiers mods = {}) {
    mouse(w, QEvent::MouseButtonRelease, pos, mods);
}
void click(QWidget* w, const QPoint& pos, Qt::KeyboardModifiers mods = {}) {
    press(w, pos, mods);
    release(w, pos, mods);
}
void click(QAbstractButton* b) {
    b->click();
}

// A control of the timeline by name: an item of one of its menus is triggered, a button pressed and released.
void use(TimelinePanel* panel, const char* name) {
    if (QAction* a = panel->action(QString::fromLatin1(name))) {
        a->trigger();
        return;
    }
    QAbstractButton* b = panel->button(QString::fromLatin1(name));
    ASSERT_TRUE(b) << name;
    click(static_cast<QWidget*>(b), b->rect().center());
}

std::vector<int> holds(const Animation& a) {
    std::vector<int> out;
    for (const AnimationFrame& f : a.track()->frames)
        out.push_back(f.hold);
    return out;
}

// A controller that answers its questions without dialogs.
class ScriptedAnimation : public AnimationController {
public:
    using AnimationController::AnimationController;
    bool keepAnswer = true;
    int keepAsked = 0;
    QString videoFile;
    std::optional<AddVideoChoice> videoChoice;
    std::optional<VideoInto> videoInto;  // where the dialog was asked to put it
    QString exportPath;
    QStringList errors;
    std::optional<int> frameCount;           // Add Multiple's answer
    std::optional<int> repeatTimes;          // Repeat …'s answer
    std::pair<int, int> repeatAsked;         // the frames and tracks it was asked with
    std::optional<TimelineView> onionView;   // Onion Skin's answer
    std::optional<TimelineView> onionAsked;  // what it was asked with

protected:
    bool confirmKeepOnly(int, int) override {
        ++keepAsked;
        return keepAnswer;
    }
    QString askVideoFile() override { return videoFile; }
    std::optional<AddVideoChoice> askAddVideo(const QString&, const VideoInfo&, const FfmpegTools&, const Document&,
                                              VideoInto into) override {
        videoInto = into;
        return videoChoice;
    }
    QString askExportPath(const QString&) override { return exportPath; }
    void showError(const QString&, const QString& text) override { errors << text; }
    std::optional<int> askFrameCount() override { return frameCount; }
    std::optional<int> askRepeatTimes(int frames, int tracks) override {
        repeatAsked = {frames, tracks};
        return repeatTimes;
    }
    std::optional<TimelineView> askOnionSkin(const TimelineView& now) override {
        onionAsked = now;
        return onionView;
    }
};

class TimelineUiTest : public testing::Test {
protected:
    void SetUp() override {
        QStandardPaths::setTestModeEnabled(true);
        test::applyTheme();
        AppOptions::settings().clear();
        window = std::make_unique<MainWindow>();
        window->resize(test::px(1400), test::px(900));
        window->show();
        settle();
        window->newDocument();
        settle();
        doc = window->tabs()->currentDocument();
    }
    QAction* command(const char* id) { return window->command(QString::fromLatin1(id)); }
    TimelinePanel* panel() { return window->animation()->panel(); }
    FrameStrip* strip() { return panel()->strip(); }
    QWidget* card() { return window->tabs()->timelinePanel(); }
    TimelineTitleButtons* titleButtons() { return window->tabs()->timelineButtonsOf(doc); }
    void showTimeline() {
        if (!command("canvas.showTimeline")->isChecked())
            command("canvas.showTimeline")->trigger();
        settle();
    }
    void frames(int count) {
        while (doc->frameCount() < count)
            command("canvas.newFrame")->trigger();
        settle();
    }
    std::unique_ptr<MainWindow> window;
    Document* doc = nullptr;
};

// A controller of its own, on a panel of its own, for the dialogs' answers.
// A second of a 200 Hz square wave: a WAV file of 16-bit mono at 8 kHz.
QByteArray squareWave() {
    constexpr quint32 kRate = 8000;
    constexpr quint16 kSampleBytes = 2;
    constexpr quint32 kDataBytes = kRate * kSampleBytes;
    constexpr quint32 kHeaderBytes = 36;  // what follows the file's length, without the samples
    constexpr quint32 kHalfWave = kRate / 400;
    constexpr qint16 kLoudness = 8000;
    QByteArray wav;
    QDataStream out(&wav, QIODevice::WriteOnly);
    out.setByteOrder(QDataStream::LittleEndian);
    out.writeRawData("RIFF", 4);
    out << quint32(kHeaderBytes + kDataBytes);
    out.writeRawData("WAVEfmt ", 8);
    out << quint32(16) << quint16(1) << quint16(1) << kRate << quint32(kDataBytes) << kSampleBytes << quint16(8 * kSampleBytes);
    out.writeRawData("data", 4);
    out << kDataBytes;
    for (quint32 i = 0; i < kRate; ++i)
        out << qint16(i / kHalfWave % 2 ? kLoudness : -kLoudness);
    return wav;
}

struct ControllerRig {
    TimelinePanel panel;
    ScriptedAnimation controller{&panel, [](bool) { return test::systemFfmpeg(); }, nullptr};
    Document doc{QSize(64, 48), Qt::white};
    ControllerRig() {
        panel.resize(test::px(900), test::px(360));  // the bars over and under the lanes, and the lanes' least height
        controller.setDocument(&doc);
        controller.setTimelineShown(true);
    }
};

}

TEST_F(TimelineUiTest, ShowTimelineOpensBelow) {
    ASSERT_TRUE(card());
    EXPECT_FALSE(card()->isVisible());
    QAction* show = command("canvas.showTimeline");
    ASSERT_TRUE(show);
    EXPECT_TRUE(show->isCheckable());
    EXPECT_EQ(show->shortcut(), QKeySequence(QStringLiteral("Shift+T")));
    ASSERT_TRUE(titleButtons());
    EXPECT_FALSE(titleButtons()->timelineButton()->isChecked());
    show->trigger();
    settle();
    EXPECT_TRUE(card()->isVisible());
    EXPECT_TRUE(titleButtons()->timelineButton()->isChecked());
    EXPECT_GT(card()->geometry().top(), window->tabs()->area()->geometry().top());  // under the canvases
    // The title bar's button hides it again.
    click(titleButtons()->timelineButton());
    settle();
    EXPECT_FALSE(card()->isVisible());
    EXPECT_FALSE(show->isChecked());
}

// With no canvas open there is no timeline to show, so Show Timeline is greyed out, Shift+T with it; its check mark still
// follows the canvas's timeline as canvases close and open.
TEST_F(TimelineUiTest, ShowTimelineNeedsACanvas) {
    QAction* show = command("canvas.showTimeline");
    EXPECT_TRUE(show->isEnabled());
    showTimeline();
    ASSERT_TRUE(show->isChecked());
    ASSERT_TRUE(window->tabs()->requestCloseTab(0));
    settle();
    ASSERT_EQ(window->tabs()->currentDocument(), nullptr);
    EXPECT_FALSE(show->isEnabled());
    EXPECT_FALSE(show->isChecked()) << "no canvas, no timeline shown";
    window->newDocument();
    settle();
    EXPECT_TRUE(show->isEnabled());
    EXPECT_FALSE(show->isChecked()) << "a new canvas starts with its timeline closed";
    show->trigger();
    settle();
    EXPECT_TRUE(show->isChecked());
    EXPECT_TRUE(card()->isVisible());
}

TEST_F(TimelineUiTest, FrameCommandsHaveKeys) {
    EXPECT_EQ(command("canvas.newFrame")->shortcut(), QKeySequence(QStringLiteral("Shift+N")));
    EXPECT_FALSE(command("canvas.deleteFrame")->isEnabled());
    EXPECT_FALSE(command("canvas.keepOnlyFrame")->isEnabled());
    command("canvas.newFrame")->trigger();
    settle();
    EXPECT_EQ(doc->frameCount(), 2);
    EXPECT_TRUE(command("canvas.deleteFrame")->isEnabled());
    EXPECT_TRUE(command("canvas.keepOnlyFrame")->isEnabled());
    command("canvas.duplicateFrame")->trigger();
    EXPECT_EQ(doc->frameCount(), 3);
    command("canvas.deleteFrame")->trigger();
    EXPECT_EQ(doc->frameCount(), 2);
    EXPECT_EQ(command("animation.previousFrame")->shortcut(), QKeySequence(QStringLiteral(",")));
    EXPECT_EQ(command("animation.nextFrame")->shortcut(), QKeySequence(QStringLiteral(".")));
    const int now = doc->currentFrame();
    command("animation.previousFrame")->trigger();
    EXPECT_EQ(doc->currentFrame(), now - 1);
    command("animation.nextFrame")->trigger();
    EXPECT_EQ(doc->currentFrame(), now);
}

TEST_F(TimelineUiTest, TitleShowsFrameWhenHidden) {
    frames(3);
    ASSERT_TRUE(titleButtons()->frameChip()->isVisible());
    EXPECT_EQ(titleButtons()->frameText(), QStringLiteral("Frame 03 / 03"));
    click(titleButtons()->findChild<QToolButton*>(QStringLiteral("frameChipPrevious")));
    EXPECT_EQ(doc->currentFrame(), 1);
    EXPECT_EQ(titleButtons()->frameText(), QStringLiteral("Frame 02 / 03"));
    EXPECT_EQ(window->findChild<QLabel*>(QStringLiteral("frameStatus"))->text(), QStringLiteral("Frame 2 of 3"));
    showTimeline();
    EXPECT_FALSE(titleButtons()->frameChip()->isVisible());
}

TEST_F(TimelineUiTest, TheButtonsAddHoldAndDeleteFrames) {
    showTimeline();
    use(panel(), "timelineNewFrame");
    use(panel(), "timelineNewFrame");
    EXPECT_EQ(doc->frameCount(), 3);
    // One Hold item (it asks for the beats) in place of Hold +1, Hold −1 and a field, in the Frame menu.
    EXPECT_FALSE(panel()->action(QStringLiteral("timelineHoldMore")));
    EXPECT_FALSE(panel()->action(QStringLiteral("timelineHoldLess")));
    ASSERT_TRUE(panel()->action(QStringLiteral("timelineHoldFrame")));
    EXPECT_EQ(panel()->action(QStringLiteral("timelineHoldFrame"))->text(), QStringLiteral("Hold …"));
    emit panel() -> holdSetRequested(2);  // what its question answers
    EXPECT_EQ(doc->animation().holdOf(2), 2);
    use(panel(), "timelineDuplicate");
    EXPECT_EQ(doc->frameCount(), 4);
    EXPECT_EQ(doc->animation().holdOf(3), 2);
    use(panel(), "timelineDelete");
    EXPECT_EQ(doc->frameCount(), 3);
}

TEST_F(TimelineUiTest, ClickGoesBoxSelects) {
    showTimeline();
    frames(4);
    settle();
    const QRect first = strip()->cellRect(0);
    click(strip(), first.center());
    EXPECT_EQ(doc->currentFrame(), 0);
    // A box from below the second frame's label to the fourth.
    const QPoint from(strip()->cellRect(1).left() + 4, strip()->cellRect(1).bottom() + FrameStrip::kLabelHeight + 4);
    const QPoint to(strip()->cellRect(3).center());
    press(strip(), QPoint(from.x(), strip()->height() - 2));
    move(strip(), to);
    release(strip(), to);
    EXPECT_EQ(panel()->selectedFrames(), (std::vector<int>{1, 2, 3}));
    EXPECT_EQ(window->findChild<QLabel*>(QStringLiteral("frameStatus"))->text(), QStringLiteral("3 frames selected"));
    emit panel() -> holdSetRequested(2);
    EXPECT_EQ(doc->animation().totalBeats(), 7);
}

TEST_F(TimelineUiTest, SelectedFramesMoveAsAGroup) {
    showTimeline();
    frames(4);
    std::vector<int> ids;
    for (const AnimationFrame& f : doc->animation().track()->frames)
        ids.push_back(f.id);
    click(strip(), strip()->cellRect(0).center());
    click(strip(), strip()->cellRect(1).center(), Qt::ShiftModifier);
    ASSERT_EQ(panel()->selectedFrames(), (std::vector<int>{0, 1}));
    const QPoint grab = strip()->cellRect(0).center();
    const QPoint drop(strip()->cellRect(3).right() + 3, grab.y());
    press(strip(), grab);
    move(strip(), grab + QPoint(20, 0));
    move(strip(), drop);
    release(strip(), drop);
    std::vector<int> now;
    for (const AnimationFrame& f : doc->animation().track()->frames)
        now.push_back(f.id);
    EXPECT_EQ(now, (std::vector<int>{ids[2], ids[3], ids[0], ids[1]}));
}

TEST_F(TimelineUiTest, EdgeDragHoldsInOneStep) {
    showTimeline();
    frames(2);
    const QRect cell = strip()->cellRect(0);
    const QPoint edge(cell.right(), cell.center().y());
    ASSERT_TRUE(strip()->onRightEdge(0, edge));
    press(strip(), edge);
    move(strip(), edge + QPoint(strip()->beatWidth(), 0));
    move(strip(), edge + QPoint(strip()->beatWidth() * 2, 0));
    release(strip(), edge + QPoint(strip()->beatWidth() * 2, 0));
    EXPECT_EQ(doc->animation().holdOf(0), 3);
    ASSERT_TRUE(doc->undo());
    EXPECT_EQ(doc->animation().holdOf(0), 1);
}

TEST_F(TimelineUiTest, PlaybackLoops) {
    showTimeline();
    frames(3);
    ASSERT_TRUE(doc->setPlayback(30, true));
    ASSERT_TRUE(doc->goToFrame(0));
    AnimationController* c = window->animation();
    c->togglePlay();
    ASSERT_TRUE(c->isPlaying());
    EXPECT_EQ(panel()->button(QStringLiteral("timelinePlay"))->text(), QStringLiteral("Stop"));
    EXPECT_FALSE(doc->hasUnderlay());  // no onion skins while it plays
    std::set<int> seen;
    bool looped = false;
    int last = 0;
    waitFor(
        [&] {
            const int f = doc->currentFrame();
            looped = looped || f < last;
            last = f;
            seen.insert(f);
            return looped && seen.size() == 3;
        },
        3000);
    EXPECT_EQ(seen.size(), 3u);
    EXPECT_TRUE(looped);
    c->togglePlay();
    EXPECT_FALSE(c->isPlaying());
    EXPECT_TRUE(doc->hasUnderlay());
    ASSERT_TRUE(doc->setPlayback(30, false));
    (void)doc->goToFrame(0);
    c->togglePlay();
    EXPECT_TRUE(waitFor([&] { return !c->isPlaying(); }, 3000));  // without a loop it stops at the end
    EXPECT_EQ(doc->currentFrame(), 2);
}

TEST_F(TimelineUiTest, OnionSkinButtonTogglesTheNeighbours) {
    showTimeline();
    frames(2);
    QAction* onion = panel()->action(QStringLiteral("timelineOnionSkin"));
    ASSERT_TRUE(onion->isChecked());
    EXPECT_TRUE(doc->hasUnderlay());
    onion->trigger();
    EXPECT_FALSE(doc->animation().view.onionSkin);
    EXPECT_FALSE(doc->hasUnderlay());
    EXPECT_FALSE(doc->isModified() && doc->undoStack()->undoText() == QStringLiteral("Onion skin"));
}

TEST_F(TimelineUiTest, KeepOnlyThisFrameAsksFirst) {
    ControllerRig rig;
    ASSERT_TRUE(rig.doc.newFrame());
    ASSERT_TRUE(rig.doc.newFrame());
    rig.controller.keepAnswer = false;
    EXPECT_FALSE(rig.controller.keepOnlyThisFrame());
    EXPECT_EQ(rig.doc.frameCount(), 3);
    rig.controller.keepAnswer = true;
    EXPECT_TRUE(rig.controller.keepOnlyThisFrame());
    EXPECT_EQ(rig.doc.frameCount(), 1);
    EXPECT_EQ(rig.controller.keepAsked, 2);
    EXPECT_EQ(keepOnlyQuestion(4, 2),
              QStringLiteral("Delete the other 3 frames and keep frame 03 as an ordinary picture?\n\nYou can undo this."));
    EXPECT_EQ(keepOnlyButtonText(2), QStringLiteral("Keep Frame 03"));
}

TEST_F(TimelineUiTest, SoundGetsItsOwnTrack) {
    ControllerRig rig;
    ASSERT_TRUE(rig.doc.newFrame());
    ASSERT_TRUE(rig.controller.addSoundFile(QStringLiteral("/sounds/a.wav"), QByteArray("RIFF"), 0.5));
    ASSERT_EQ(rig.doc.animation().sounds.size(), 1u);
    const SoundClip& clip = rig.doc.animation().sounds.front();
    EXPECT_EQ(clip.name, QStringLiteral("a.wav"));
    EXPECT_EQ(clip.startBeat, 1);
    rig.panel.show();
    settle();
    const QRect r = rig.panel.strip()->soundRect(clip.id);
    EXPECT_GT(r.top(), rig.panel.strip()->cellRect(0).bottom());  // its track is at the bottom, under the frames track
    EXPECT_EQ(r.left(), rig.panel.strip()->cellRect(1).left());
    EXPECT_EQ(rig.doc.animation().tracks[0].kind, TrackKind::Sound);
}

TEST_F(TimelineUiTest, AddVideoOffersChoices) {
    VideoInfo info;
    info.size = QSize(1920, 1080);
    info.fps = 30;
    info.seconds = 9.4;
    info.hasSound = true;
    Animation a;
    AddVideoDialog dialog(QStringLiteral("walk-cycle.mp4"), info, a, QSize(2000, 1125));
    for (const char* name :
         {"videoFollow", "videoKeepTiming", "videoRate12", "videoRate15", "videoRate16", "videoRate24", "videoRateSource",
          "videoRateCustom", "videoAddAt", "videoOpacity", "videoKeepSound", "videoCacheJpeg", "videoCacheLossless", "addVideoButton"})
        EXPECT_TRUE(dialog.findChild<QWidget*>(QString::fromLatin1(name))) << name;
    dialog.setRate(16);
    EXPECT_EQ(dialog.pictureCount(), 150);
    EXPECT_TRUE(dialog.summary().contains(QStringLiteral("150 frames")));
    EXPECT_DOUBLE_EQ(dialog.choice().fps, 16.0);
    EXPECT_TRUE(dialog.choice().follow);
    EXPECT_TRUE(dialog.choice().keepSound);
    dialog.setFollow(false);
    EXPECT_DOUBLE_EQ(dialog.choice().fps, a.fps);  // keeps the animation's timing
}

// The owner's names for the two timings, with tips that say what each changes; the stale sentence about a video under the
// drawings is gone, its pictures being ordinary layers.
TEST_F(TimelineUiTest, AddVideoTimingNames) {
    VideoInfo info;
    info.size = QSize(1920, 1080);
    info.fps = 30;
    info.seconds = 9.4;
    Animation a;
    AddVideoDialog dialog(QStringLiteral("walk-cycle.mp4"), info, a, QSize(2000, 1125));
    auto* match = dialog.findChild<QRadioButton*>(QStringLiteral("videoFollow"));
    auto* fit = dialog.findChild<QRadioButton*>(QStringLiteral("videoKeepTiming"));
    ASSERT_TRUE(match && fit);
    EXPECT_EQ(match->text(), QStringLiteral("Match my animation to the video"));
    EXPECT_EQ(fit->text(), QStringLiteral("Fit the video to my animation"));
    EXPECT_TRUE(match->toolTip().contains(QStringLiteral("switches to the frame rate below")));
    EXPECT_TRUE(match->toolTip().contains(QStringLiteral("current drawing track grows to the video's length")));
    EXPECT_TRUE(fit->toolTip().contains(QStringLiteral("keeps its 12 fps")));
    EXPECT_TRUE(fit->toolTip().contains(QStringLiteral("sampled at that rate, so it still plays at its real speed")));
    for (const QLabel* label : dialog.findChildren<QLabel*>())
        EXPECT_FALSE(label->text().contains(QStringLiteral("never painted on"))) << label->text().toStdString();
}

// Fit the video to my animation: the rate row shows the animation's rate chosen and greyed out, the rate the video is sampled
// at, and Match shows the rate picked for it again.
TEST_F(TimelineUiTest, FitShowsRateGreyed) {
    VideoInfo info;
    info.size = QSize(1920, 1080);
    info.fps = 30;
    info.seconds = 2.0;
    Animation a;  // 12 fps
    AddVideoDialog dialog(QStringLiteral("walk.mp4"), info, a, QSize(1920, 1080));
    const auto rate = [&](const char* name) { return dialog.findChild<QPushButton*>(QString::fromLatin1(name)); };
    dialog.setRate(16);
    dialog.setFollow(false);
    EXPECT_TRUE(rate("videoRate12")->isChecked());
    for (QPushButton* b : dialog.findChildren<QPushButton*>())
        if (b->objectName().startsWith(QStringLiteral("videoRate")))
            EXPECT_FALSE(b->isEnabled()) << b->objectName().toStdString();
    EXPECT_DOUBLE_EQ(dialog.choice().fps, 12.0);
    EXPECT_EQ(dialog.pictureCount(), 24);
    EXPECT_TRUE(dialog.summary().contains(QStringLiteral("24 frames</b> at 12 fps")));
    EXPECT_TRUE(dialog.summary().contains(QStringLiteral("sampled at your animation's rate")));
    dialog.setFollow(true);
    EXPECT_TRUE(rate("videoRate16")->isChecked());
    EXPECT_TRUE(rate("videoRate16")->isEnabled());
    EXPECT_DOUBLE_EQ(dialog.choice().fps, 16.0);
    EXPECT_FALSE(dialog.summary().contains(QStringLiteral("sampled at")));
    // A rate no button has: Custom, at it, greyed out too.
    a.fps = 10;
    AddVideoDialog other(QStringLiteral("walk.mp4"), info, a, QSize(1920, 1080));
    other.setRate(24);
    other.setFollow(false);
    auto* custom = other.findChild<QDoubleSpinBox*>(QStringLiteral("videoCustomRate"));
    EXPECT_TRUE(other.findChild<QPushButton*>(QStringLiteral("videoRateCustom"))->isChecked());
    EXPECT_DOUBLE_EQ(custom->value(), 10.0);
    EXPECT_FALSE(custom->isEnabled());
    other.setFollow(true);
    EXPECT_TRUE(other.findChild<QPushButton*>(QStringLiteral("videoRate24"))->isChecked());
}

// Add at: the animation's start, its end, or a frame, the frame you're on at first, typed in a field with "of N" beside it that
// shows only for Frame. Each choice's beat is where the video's first picture goes.
TEST_F(TimelineUiTest, AddVideoAddAtChoices) {
    VideoInfo info;
    info.size = QSize(1920, 1080);
    info.fps = 24;
    info.seconds = 2.0;
    Document d(QSize(64, 48), Qt::white);
    for (int i = 0; i < 4; ++i)
        ASSERT_TRUE(d.newFrame());  // five frames
    ASSERT_TRUE(d.setFramesHold({1}, 3));  // frame 2 holds 3 beats: frame 3 starts on beat 4, the animation ends after beat 7
    ASSERT_TRUE(d.goToFrame(2));
    AddVideoDialog dialog(QStringLiteral("walk.mp4"), info, d.animation(), QSize(64, 48));
    auto* addAt = dialog.findChild<QComboBox*>(QStringLiteral("videoAddAt"));
    auto* frame = dialog.findChild<QSpinBox*>(QStringLiteral("videoAddAtFrame"));
    auto* of = dialog.findChild<QLabel*>(QStringLiteral("videoAddAtOf"));
    ASSERT_TRUE(addAt && frame && of);
    ASSERT_EQ(addAt->count(), 3);
    EXPECT_EQ(addAt->itemText(0), QStringLiteral("Animation Start"));
    EXPECT_EQ(addAt->itemText(1), QStringLiteral("Animation End"));
    EXPECT_EQ(addAt->itemText(2), QStringLiteral("Frame"));
    EXPECT_EQ(addAt->currentText(), QStringLiteral("Frame"));
    EXPECT_FALSE(frame->isHidden());
    EXPECT_EQ(frame->value(), 3);
    EXPECT_EQ(frame->minimum(), 1);
    EXPECT_EQ(frame->maximum(), 5);
    EXPECT_EQ(of->text(), QStringLiteral("of 5"));
    EXPECT_EQ(dialog.choice().at, VideoAt::Frame);
    EXPECT_EQ(dialog.choice().atFrame, 2);
    EXPECT_EQ(dialog.choice().startBeat(d.animation()), 4);
    EXPECT_TRUE(test::saveScreenshot(dialog.grab(), QStringLiteral("dialog_add_video_add_at_frame")));
    frame->setValue(1);
    EXPECT_EQ(dialog.choice().startBeat(d.animation()), 0);
    addAt->setCurrentIndex(1);
    EXPECT_TRUE(frame->isHidden());
    EXPECT_TRUE(of->isHidden());
    EXPECT_EQ(dialog.choice().at, VideoAt::AnimationEnd);
    EXPECT_EQ(dialog.choice().startBeat(d.animation()), 7);
    EXPECT_TRUE(test::saveScreenshot(dialog.grab(), QStringLiteral("dialog_add_video_add_at_end")));
    addAt->setCurrentIndex(0);
    EXPECT_EQ(dialog.choice().at, VideoAt::AnimationStart);
    EXPECT_EQ(dialog.choice().startBeat(d.animation()), 0);
}

// The Pictures row (every picture, every 2nd or 3rd) is gone, and the video's pictures are at full strength at first.
TEST_F(TimelineUiTest, AddVideoFullOpacity) {
    VideoInfo info;
    info.size = QSize(1920, 1080);
    info.fps = 24;
    info.seconds = 2.0;
    Animation a;
    AddVideoDialog dialog(QStringLiteral("walk.mp4"), info, a, QSize(1920, 1080));
    for (const char* name : {"videoStep1", "videoStep2", "videoStep3"})
        EXPECT_FALSE(dialog.findChild<QWidget*>(QString::fromLatin1(name))) << name;
    for (const QLabel* label : dialog.findChildren<QLabel*>())
        EXPECT_NE(label->text(), QStringLiteral("Pictures"));
    EXPECT_EQ(dialog.findChild<QSlider*>(QStringLiteral("videoOpacity"))->value(), 100);
    EXPECT_EQ(dialog.choice().opacity, 100);
    EXPECT_EQ(AddVideoChoice{}.opacity, 100);
}

// Splice: the whole video at first; a part picked counts its frames and what they take, and its start and end can't cross or go
// past the video's length.
TEST_F(TimelineUiTest, AddVideoSplices) {
    VideoInfo info;
    info.size = QSize(1920, 1080);
    info.fps = 30;
    info.seconds = 9.4;
    Animation a;
    FrameCosts estimate;
    estimate.jpeg = {{2e6, 1e6}, {1e6, 5e5}, {5e5, 2.5e5}};
    estimate.lossless = estimate.jpeg;
    for (const VideoInto into : {VideoInto::ThisCanvas, VideoInto::NewCanvas}) {
        AddVideoDialog dialog(QStringLiteral("walk.mp4"), info, a, QSize(1920, 1080), nullptr, estimate, into);
        dialog.setRate(12);
        auto* start = dialog.findChild<QTimeEdit*>(QStringLiteral("videoSpliceStart"));
        auto* end = dialog.findChild<QTimeEdit*>(QStringLiteral("videoSpliceEnd"));
        ASSERT_TRUE(start && end);
        EXPECT_FALSE(start->isHidden());
        EXPECT_EQ(start->text(), QStringLiteral("00:00:00:000"));
        EXPECT_EQ(end->text(), QStringLiteral("00:00:09:400"));
        EXPECT_FALSE(dialog.choice().spliced);  // the whole video, read as before there was a Splice
        EXPECT_DOUBLE_EQ(dialog.choice().start, 0.0);
        EXPECT_DOUBLE_EQ(dialog.choice().end, 9.4);
        EXPECT_EQ(dialog.pictureCount(), 112);
        start->setTime(QTime(0, 0, 2, 0));
        end->setTime(QTime(0, 0, 5, 500));
        EXPECT_TRUE(dialog.choice().spliced);
        EXPECT_DOUBLE_EQ(dialog.choice().start, 2.0);
        EXPECT_DOUBLE_EQ(dialog.choice().end, 5.5);
        EXPECT_EQ(dialog.pictureCount(), 42);  // 3.5 s at 12 fps
        EXPECT_TRUE(dialog.summary().contains(QStringLiteral("42 frames")));
        EXPECT_TRUE(dialog.summary().contains(dialog.locale().formattedDataSize(qint64(42 * 2e6)))) << dialog.summary().toStdString();
        // Limits: the start stops a picture of the video (34 ms at 30 fps) before the end, the end as far after the start and at
        // the video's length.
        start->setTime(QTime(0, 0, 7, 0));
        EXPECT_EQ(start->text(), QStringLiteral("00:00:05:466"));
        start->setTime(QTime(0, 0, 2, 0));
        end->setTime(QTime(0, 0, 1, 0));
        EXPECT_EQ(end->text(), QStringLiteral("00:00:02:034"));
        EXPECT_EQ(dialog.pictureCount(), 1);  // the least part: one picture
        end->setTime(QTime(0, 0, 12, 0));
        EXPECT_EQ(end->text(), QStringLiteral("00:00:09:400"));
        EXPECT_DOUBLE_EQ(dialog.choice().end, 9.4);
        EXPECT_TRUE(dialog.choice().spliced);  // from 2 s
        start->setTime(QTime(0, 0, 0, 0));
        EXPECT_FALSE(dialog.choice().spliced);  // the whole video again
    }
}

// A video's length is what its file claims. One past a day shows as the Splice fields' last time, rather than wrapping to a
// negative length; the whole video is still the choice.
TEST_F(TimelineUiTest, AnOverlongVideoKeepsItsSplice) {
    VideoInfo info;
    info.size = QSize(64, 48);
    info.fps = 12;
    constexpr double kThirtyDays = 30.0 * 24 * 60 * 60;  // s: past an int's milliseconds (24.8 days)
    info.seconds = kThirtyDays;
    AddVideoDialog dialog(QStringLiteral("long.mp4"), info, Animation(), QSize(64, 48));
    auto* end = dialog.findChild<QTimeEdit*>(QStringLiteral("videoSpliceEnd"));
    ASSERT_TRUE(end);
    EXPECT_EQ(end->text(), QStringLiteral("23:59:59:999"));
    EXPECT_FALSE(dialog.choice().spliced);
    EXPECT_DOUBLE_EQ(dialog.choice().end, kThirtyDays);
}

// New from File: the new canvas always matches the video, at its own rate unless another is picked; no timing to choose and no
// frame to add at.
TEST_F(TimelineUiTest, NewFromVideoUsesItsRate) {
    VideoInfo info;
    info.size = QSize(1920, 1080);
    info.fps = 24;  // a rate a button has too: Source is still the one chosen
    info.seconds = 2.0;
    Animation a;
    AddVideoDialog dialog(QStringLiteral("walk.mp4"), info, a, QSize(1920, 1080), nullptr, {}, VideoInto::NewCanvas);
    for (const char* name : {"videoFollow", "videoKeepTiming", "videoAddAt", "videoAddAtFrame", "videoAddAtOf"})
        EXPECT_TRUE(dialog.findChild<QWidget*>(QString::fromLatin1(name))->isHidden()) << name;
    for (const QLabel* label : dialog.findChildren<QLabel*>())
        EXPECT_TRUE(label->text() != QStringLiteral("Timing") && label->text() != QStringLiteral("Add at")) << label->text().toStdString();
    EXPECT_TRUE(dialog.findChild<QPushButton*>(QStringLiteral("videoRateSource"))->isChecked());
    EXPECT_FALSE(dialog.findChild<QPushButton*>(QStringLiteral("videoRate24"))->isChecked());
    EXPECT_TRUE(dialog.choice().follow);
    EXPECT_DOUBLE_EQ(dialog.choice().fps, 24.0);
    EXPECT_EQ(dialog.choice().at, VideoAt::AnimationStart);
    // Titled by the command that opened it, the window and its heading.
    const auto titled = [](const QDialog& d, const QString& title) {
        const auto labels = d.findChildren<QLabel*>();
        return d.windowTitle() == title && std::ranges::any_of(labels, [&](const QLabel* l) { return l->text() == title; });
    };
    EXPECT_TRUE(titled(dialog, QStringLiteral("New from File")));
    EXPECT_FALSE(titled(dialog, QStringLiteral("Add Video")));
    dialog.setRate(12);
    EXPECT_DOUBLE_EQ(dialog.choice().fps, 12.0);
    // A video faster than a timeline plays: Source is the fastest it takes.
    info.fps = 120;
    AddVideoDialog fast(QStringLiteral("slow-motion.mp4"), info, a, QSize(1920, 1080), nullptr, {}, VideoInto::NewCanvas);
    EXPECT_DOUBLE_EQ(fast.choice().fps, Animation::kMaxFps);
    EXPECT_EQ(fast.findChild<QPushButton*>(QStringLiteral("videoRateSource"))->text(), QStringLiteral("Source 60"));
    info.fps = 24;
    // Add Video keeps both, at the animation's rate.
    AddVideoDialog add(QStringLiteral("walk.mp4"), info, a, QSize(1920, 1080));
    for (const char* name : {"videoFollow", "videoKeepTiming", "videoAddAt"})
        EXPECT_FALSE(add.findChild<QWidget*>(QString::fromLatin1(name))->isHidden()) << name;
    EXPECT_TRUE(titled(add, QStringLiteral("Add Video")));
    EXPECT_TRUE(add.findChild<QPushButton*>(QStringLiteral("videoRate12"))->isChecked());
}

TEST_F(TimelineUiTest, AddVideoOffersSizes) {
    VideoInfo info;
    info.size = QSize(1920, 1080);
    info.fps = 24;
    info.seconds = 2.0;
    Animation a;
    // Bytes a frame at 100, 75 and 50 %: in the store, in the file; the lossless cache's twice the JPEG's.
    FrameCosts estimate;
    estimate.jpeg = {{2e6, 1e6}, {1e6, 5e5}, {5e5, 2.5e5}};
    estimate.lossless = {{4e6, 2e6}, {2e6, 1e6}, {1e6, 5e5}};
    AddVideoDialog dialog(QStringLiteral("walk.mp4"), info, a, QSize(1920, 1080), nullptr, estimate);
    for (const char* name : {"videoScale100", "videoScale75", "videoScale50"})
        ASSERT_TRUE(dialog.findChild<QPushButton*>(QString::fromLatin1(name))) << name;
    // What each choice does is its tip (the dialog has no room for hints on a small screen).
    EXPECT_TRUE(dialog.findChild<QPushButton*>(QStringLiteral("videoScale50"))->toolTip().contains(QStringLiteral("scaled up")));
    dialog.setRate(24);
    EXPECT_EQ(dialog.choice().scale, 100);
    EXPECT_EQ(dialog.pictureCount(), 48);
    const auto bytes = [&](double b) { return dialog.locale().formattedDataSize(qint64(b)); };
    EXPECT_TRUE(dialog.summary().contains(bytes(48 * 2e6))) << dialog.summary().toStdString();
    dialog.findChild<QPushButton*>(QStringLiteral("videoScale50"))->click();
    EXPECT_EQ(dialog.choice().scale, 50);
    EXPECT_DOUBLE_EQ(dialog.choice().fps, 24.0);  // the timeline keeps its rate
    EXPECT_EQ(dialog.pictureCount(), 48);
    EXPECT_TRUE(dialog.summary().contains(QStringLiteral("48 frames")));
    EXPECT_TRUE(dialog.summary().contains(bytes(48 * 5e5)));
    EXPECT_TRUE(dialog.summary().contains(bytes(48 * 2.5e5)));
    dialog.findChild<QPushButton*>(QStringLiteral("videoCacheLossless"))->click();
    EXPECT_TRUE(dialog.summary().contains(bytes(48 * 1e6)));
    EXPECT_TRUE(dialog.summary().contains(bytes(48 * 5e5)));
    AddVideoDialog unestimated(QStringLiteral("walk.mp4"), info, a, QSize(1920, 1080));
    EXPECT_FALSE(unestimated.summary().contains(QStringLiteral("About")));
}

// The estimate comes after the dialog opens: it says it is working one out, then shows it; an estimate that fails shows none.
TEST_F(TimelineUiTest, AddVideoEstimateFollows) {
    VideoInfo info;
    info.size = QSize(1920, 1080);
    info.fps = 24;
    info.seconds = 2.0;
    Animation a;
    AddVideoDialog dialog(QStringLiteral("walk.mp4"), info, a, QSize(1920, 1080));
    dialog.setRate(24);
    std::atomic<bool> release{false};
    dialog.estimateWith([&release]() -> std::optional<FrameCosts> {
        while (!release)
            std::this_thread::yield();
        FrameCosts costs;
        costs.jpeg = {{2e6, 1e6}, {1e6, 5e5}, {5e5, 2.5e5}};
        costs.lossless = costs.jpeg;
        return costs;
    });
    EXPECT_TRUE(dialog.estimating());
    EXPECT_TRUE(dialog.summary().contains(QStringLiteral("Working out")));
    EXPECT_FALSE(dialog.summary().contains(QStringLiteral("frame store")));
    const int waiting = dialog.height();
    release = true;
    constexpr int kArrivesWithinMs = 5000;  // ms: the estimates given here return at once, so this is only a busy machine's room
    ASSERT_TRUE(waitFor([&] { return !dialog.estimating(); }, kArrivesWithinMs));
    EXPECT_TRUE(dialog.summary().contains(dialog.locale().formattedDataSize(qint64(48 * 2e6)))) << dialog.summary().toStdString();
    // Disk space, not the frame store (decided 2026-12-15).
    EXPECT_TRUE(dialog.summary().contains(QStringLiteral(" of disk space while you work, until the canvas is saved, and at most ")))
        << dialog.summary().toStdString();
    EXPECT_FALSE(dialog.summary().contains(QStringLiteral("frame store")));
    EXPECT_EQ(dialog.height(), waiting);  // placed for its height as it opened, it doesn't grow past a small screen
    AddVideoDialog failed(QStringLiteral("walk.mp4"), info, a, QSize(1920, 1080));
    failed.estimateWith([] { return std::optional<FrameCosts>(); });
    ASSERT_TRUE(waitFor([&] { return !failed.estimating(); }, kArrivesWithinMs));
    EXPECT_FALSE(failed.summary().contains(QStringLiteral("About")));
    EXPECT_FALSE(failed.summary().contains(QStringLiteral("Working out")));
}

// A video at half the size, with its sound: a picture for each beat at the timeline's rate, each starting on the beat whose
// picture it is, under the sound at its place.
TEST_F(TimelineUiTest, HalfSizeVideoKeepsTiming) {
    if (!test::systemFfmpeg())
        GTEST_SKIP() << "no FFmpeg on this machine";
    QTemporaryDir dir;
    const auto file = test::movingPatternVideo(*test::systemFfmpeg(), dir.path());
    ASSERT_TRUE(file);
    ControllerRig rig;
    rig.controller.videoFile = *file;
    AddVideoChoice choice;
    choice.fps = 12;
    choice.scale = 50;
    choice.opacity = 100;
    choice.keepSound = true;
    rig.controller.videoChoice = choice;
    ASSERT_TRUE(rig.controller.addVideo()) << rig.controller.errors.join(QLatin1Char('\n')).toStdString();
    EXPECT_EQ(rig.controller.videoInto, VideoInto::ThisCanvas);
    const Animation& a = rig.doc.animation();
    EXPECT_DOUBLE_EQ(a.fps, 12.0);
    const auto video = std::ranges::find_if(a.tracks, [](const AnimationTrack& t) { return t.name == QStringLiteral("pattern"); });
    ASSERT_NE(video, a.tracks.end());
    ASSERT_EQ(video->frameCount(), 25);
    for (int i = 0; i < 25; ++i)
        EXPECT_EQ(video->startBeat(i), i) << "frame " << i;  // picture i is the video at i / 12 s
    EXPECT_EQ(video->totalBeats(), 25);
    ASSERT_EQ(a.sounds.size(), 1u);
    EXPECT_EQ(a.sounds.front().startBeat, 0);
    EXPECT_NEAR(a.sounds.front().seconds, 2.1, 0.05);
    EXPECT_EQ(rig.doc.frameCount(), 25);  // the drawings followed it, beat for beat
    rig.controller.setDocument(nullptr);
}

// A spliced part added at a chosen frame: its frames are the part's, from that frame's beat, and its sound is cut to the same part.
TEST_F(TimelineUiTest, SpliceCutsTheSound) {
    if (!test::systemFfmpeg())
        GTEST_SKIP() << "no FFmpeg on this machine";
    QTemporaryDir dir;
    const auto file = test::movingPatternVideo(*test::systemFfmpeg(), dir.path());
    ASSERT_TRUE(file);
    ControllerRig rig;
    for (int i = 0; i < 2; ++i)
        ASSERT_TRUE(rig.doc.newFrame());  // three frames
    rig.controller.videoFile = *file;
    AddVideoChoice choice;
    choice.fps = 12;
    choice.atFrame = 2;
    choice.spliced = true;
    choice.start = 0.5;
    choice.end = 1.5;
    choice.opacity = 100;
    choice.keepSound = true;
    rig.controller.videoChoice = choice;
    ASSERT_TRUE(rig.controller.addVideo()) << rig.controller.errors.join(QLatin1Char('\n')).toStdString();
    const Animation& a = rig.doc.animation();
    const auto video = std::ranges::find_if(a.tracks, [](const AnimationTrack& t) { return t.name == QStringLiteral("pattern"); });
    ASSERT_NE(video, a.tracks.end());
    EXPECT_EQ(video->totalBeats(), 2 + 12);  // from frame 3's beat, a second at 12 fps
    ASSERT_EQ(a.sounds.size(), 1u);
    EXPECT_EQ(a.sounds.front().startBeat, 2);
    EXPECT_DOUBLE_EQ(a.sounds.front().seconds, 1.0);
    constexpr double kWavBytesASecond = 48000 * 2 * 2;  // extractVideoSound's 48 kHz, 16-bit stereo
    constexpr double kLengthWithin = 0.03;              // s: AAC's frames, about 21 ms each, round a cut
    EXPECT_NEAR(a.sounds.front().data->size() / kWavBytesASecond, 1.0, kLengthWithin);
    rig.controller.setDocument(nullptr);
}

// With a composite open the whole canvas is still what is written, its sounds too: the same file, open or closed.
TEST_F(TimelineUiTest, AnOpenCompositeExportsVideo) {
    if (!test::systemFfmpeg())
        GTEST_SKIP() << "no FFmpeg on this machine";
    QTemporaryDir dir;
    ControllerRig rig;
    ASSERT_TRUE(rig.doc.fillLayer(rig.doc.currentLayerId(), QColor(200, 30, 30)));
    for (const QColor& c : {QColor(30, 30, 200), QColor(30, 160, 30)}) {
        ASSERT_TRUE(rig.doc.newFrame());
        ASSERT_TRUE(rig.doc.fillLayer(rig.doc.currentLayerId(), c));
    }
    ASSERT_TRUE(rig.controller.addSoundFile(QStringLiteral("/sounds/a.wav"), squareWave(), 1.0));
    const auto drawn = std::ranges::find_if(rig.doc.animation().tracks, &AnimationTrack::isDrawn);
    const int track = static_cast<int>(drawn - rig.doc.animation().tracks.begin());
    const auto made = rig.doc.makeComposite({{track, 0}, {track, 1}});
    ASSERT_TRUE(made);
    ASSERT_TRUE(rig.doc.repeatComposite(track, 0, 6));
    const auto written = [&](const QString& name) {
        rig.controller.exportPath = dir.filePath(name);
        EXPECT_TRUE(rig.controller.exportVideo()) << rig.controller.errors.join(QLatin1Char('\n')).toStdString();
        QFile file(rig.controller.exportPath);
        EXPECT_TRUE(file.open(QIODevice::ReadOnly));
        return file.readAll();
    };
    const QByteArray closed = written(QStringLiteral("closed.mp4"));
    const auto info = probeVideo(*test::systemFfmpeg(), rig.controller.exportPath);
    ASSERT_TRUE(info);
    EXPECT_TRUE(info.value().hasSound);
    ASSERT_TRUE(rig.doc.openComposite(made.value()));
    EXPECT_TRUE(rig.doc.animation().sounds.empty()) << "the canvas's sounds are set aside meanwhile";
    EXPECT_EQ(written(QStringLiteral("open.mp4")), closed);
    rig.controller.setDocument(nullptr);
}

// Cancel on Export Video's progress stops the export: no part of a file is left, it is no error, and the canvas can be exported again.
TEST_F(TimelineUiTest, CancelStopsTheVideoExport) {
    if (!test::systemFfmpeg())
        GTEST_SKIP() << "no FFmpeg on this machine";
    QTemporaryDir dir;
    ControllerRig rig;
    ASSERT_TRUE(rig.doc.newFrame());
    ASSERT_TRUE(rig.doc.makeComposite({{0, 0}, {0, 1}}));
    // Four of the longest blocks, seconds of writing: Cancel comes long before the end.
    ASSERT_TRUE(rig.doc.setFramesHold({0}, AnimationFrame::kMaxBlockBeats));
    for (int i = 0; i < 3; ++i)
        ASSERT_TRUE(rig.doc.duplicateFrames({0}));
    QStringList messages;
    QObject::connect(&rig.controller, &AnimationController::message, [&](const QString& text) { messages << text; });
    rig.controller.exportPath = dir.filePath(QStringLiteral("anim.mp4"));
    {
        const test::ProgressCancel cancel(rig.controller.exportPath);
        EXPECT_FALSE(rig.controller.exportVideo());
        EXPECT_TRUE(cancel.pressed);
        EXPECT_EQ(cancel.title, QStringLiteral("Export Video"));
        EXPECT_EQ(cancel.text, QStringLiteral("Writing the video …"));
    }
    EXPECT_EQ(messages, QStringList{QStringLiteral("Export cancelled")});
    EXPECT_TRUE(rig.controller.errors.isEmpty());
    EXPECT_TRUE(QDir(dir.path()).isEmpty()) << "part of a file was left";
    ASSERT_TRUE(rig.doc.deleteFrames({1, 2, 3}));
    ASSERT_TRUE(rig.doc.setFramesHold({0}, 2));
    EXPECT_TRUE(rig.controller.exportVideo()) << rig.controller.errors.join(QLatin1Char('\n')).toStdString();
    rig.controller.setDocument(nullptr);
}

// Cancel while Add Video reads the pictures: the canvas stays as it was, none of the pictures read stay in the cache, and it is no error.
TEST_F(TimelineUiTest, CancelStopsReadingAVideo) {
    const auto& tools = test::systemFfmpeg();
    if (!tools)
        GTEST_SKIP() << "no FFmpeg on this machine";
    QTemporaryDir dir;
    // Few pictures in a long clip, read at many a second: quick to make, seconds to read. Read to its end it would be refused, with more
    // frames than a canvas can have.
    const QString clip = dir.filePath(QStringLiteral("long.mp4"));
    ASSERT_TRUE(runProcess(tools->ffmpeg,
                           {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-f"), QStringLiteral("lavfi"),
                            QStringLiteral("-i"), QStringLiteral("testsrc2=s=64x48:rate=1"), QStringLiteral("-t"), QStringLiteral("1200"),
                            QStringLiteral("-pix_fmt"), QStringLiteral("yuv420p"), clip},
                           test::kPatternVideoTimeoutMs)
                    .succeeded());
    ControllerRig rig;
    rig.controller.videoFile = clip;
    AddVideoChoice choice;
    choice.fps = 60;
    rig.controller.videoChoice = choice;
    QStringList refusals;
    QObject::connect(&rig.controller, &AnimationController::refused, [&](const QString& text) { refusals << text; });
    const QDir cache(VideoFrames::defaultCacheRoot());
    const QStringList cachedBefore = cache.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    {
        const test::ProgressCancel cancel;
        EXPECT_FALSE(rig.controller.addVideo());
        EXPECT_TRUE(cancel.pressed);
        EXPECT_EQ(cancel.title, QStringLiteral("Add Video"));
        EXPECT_EQ(cancel.text, QStringLiteral("Reading the video …"));
    }
    EXPECT_TRUE(rig.controller.errors.isEmpty()) << rig.controller.errors.join(QLatin1Char('\n')).toStdString();
    EXPECT_TRUE(refusals.isEmpty()) << "it read on: " << refusals.join(QLatin1Char('\n')).toStdString();
    EXPECT_EQ(cache.entryList(QDir::Dirs | QDir::NoDotAndDotDot), cachedBefore) << "pictures were left in the cache";
    EXPECT_TRUE(rig.doc.animation().tracks.empty());
    EXPECT_TRUE(rig.doc.newFrame()) << "and the canvas can be worked on";
    rig.controller.setDocument(nullptr);
}

TEST_F(TimelineUiTest, VideoUnderFramesExports) {
    if (!test::systemFfmpeg())
        GTEST_SKIP() << "no FFmpeg on this machine";
    QTemporaryDir dir;
    ControllerRig rig;
    ASSERT_TRUE(rig.doc.fillLayer(rig.doc.currentLayerId(), QColor(200, 30, 30)));
    ASSERT_TRUE(rig.doc.newFrame());
    ASSERT_TRUE(rig.doc.fillLayer(rig.doc.currentLayerId(), QColor(30, 30, 200)));
    rig.controller.exportPath = dir.filePath(QStringLiteral("anim.mp4"));
    ASSERT_TRUE(rig.controller.exportVideo()) << rig.controller.errors.join(QLatin1Char('\n')).toStdString();
    const auto info = probeVideo(*test::systemFfmpeg(), rig.controller.exportPath);
    ASSERT_TRUE(info);
    EXPECT_EQ(info.value().size, QSize(64, 48));

    // New from File makes a canvas of the video's size, the video's pictures the frames of a track under its drawings: ordinary
    // raster layers, the canvas's own.
    Document* made = nullptr;
    QObject::connect(&rig.controller, &AnimationController::documentCreated, [&](Document* d) { made = d; });
    rig.controller.videoFile = rig.controller.exportPath;
    AddVideoChoice choice;
    choice.fps = 12;
    choice.opacity = 100;
    choice.keepSound = false;
    rig.controller.videoChoice = choice;
    ASSERT_TRUE(rig.controller.newFromFile());
    EXPECT_EQ(rig.controller.videoInto, VideoInto::NewCanvas);
    ASSERT_TRUE(made);
    std::unique_ptr<Document> owned(made);
    EXPECT_EQ(made->size(), QSize(64, 48));
    ASSERT_EQ(made->animation().trackCount(), 2);
    const AnimationTrack& video = made->animation().tracks.front();
    EXPECT_EQ(video.frameCount(), 2);
    EXPECT_EQ(made->frameCount(), 2);  // the drawings followed the video
    EXPECT_GT(qRed(made->projection().pixel(32, 24)), 150);
    ASSERT_TRUE(made->goToFrame(1));
    EXPECT_GT(qBlue(made->projection().pixel(32, 24)), 150);
    ASSERT_TRUE(made->undo());  // Add Video is one step
    EXPECT_TRUE(made->animation().tracks.empty());
    rig.controller.setDocument(nullptr);
}

// For looking at by hand (DOODLEBOLD_SCREENSHOT_DIR): a ball over a sky, held frames, a sound clip, with the timeline
// shown, then hidden with the frame chip in the title bar.
TEST_F(TimelineUiTest, ScreenshotsOfTheTimeline) {
    const LayerId sky = doc->currentLayerId();
    ASSERT_TRUE(doc->fillLayer(sky, QColor(208, 226, 246)));
    ASSERT_TRUE(doc->addLayer());
    for (int i = 0; i < 8; ++i) {
        if (i > 0) {
            ASSERT_TRUE(doc->newFrame());
        }
        auto target = doc->paintTarget(doc->currentLayerId());
        ASSERT_TRUE(target);
        const QRect ball(200 + i * 120, 150 + (i % 3) * 60, 120, 80);
        target.value()->fill(ball, QColor(232, 86, 72));
        doc->notifyPixelsChanged(doc->currentLayerId(), ball);
    }
    ASSERT_TRUE(doc->changeHold({0, 1, 2}, +1));
    ASSERT_TRUE(doc->changeHold({4}, +2));
    SoundClip clip;
    clip.name = QStringLiteral("a.wav");
    clip.data = std::make_shared<const QByteArray>("RIFF");
    clip.seconds = 0.5;
    clip.startBeat = 3;
    ASSERT_TRUE(doc->addSound(clip));
    ASSERT_TRUE(doc->goToFrame(4));
    showTimeline();
    waitFor([] { return false; }, 400);  // the thumbnails fill in
    EXPECT_TRUE(test::saveScreenshot(window->grab(), QStringLiteral("timeline_window")));
    EXPECT_TRUE(test::saveScreenshot(card()->grab(), QStringLiteral("timeline_panel")));
    command("canvas.showTimeline")->trigger();
    settle();
    EXPECT_TRUE(test::saveScreenshot(window->grab(), QStringLiteral("timeline_hidden_chip")));
    // A second track over the first: a still frame held for the first three beats; the playhead on beat 6.
    command("canvas.showTimeline")->trigger();
    ASSERT_TRUE(doc->addTrack());
    ASSERT_TRUE(doc->fillLayer(doc->currentLayerId(), QColor(60, 160, 90, 120)));
    ASSERT_TRUE(doc->changeHold({0}, +2));
    ASSERT_TRUE(doc->renameTrack(1, QStringLiteral("Grass")));
    ASSERT_TRUE(doc->goToBeat(5));
    window->tabs()->setTimelineHeight(380);
    waitFor([] { return false; }, 400);
    EXPECT_TRUE(test::saveScreenshot(card()->grab(), QStringLiteral("timeline_tracks")));
}

// The test: a song-length video followed by the drawings (thousands of frames) must not make the timeline slow. Only
// what is on screen is painted and frames' places are kept, so painting, clicking and dragging a box cost the same as for a
// few frames (before, each mouse move of a box took over 20 ms here).
TEST_F(TimelineUiTest, ThousandsOfFramesStayQuick) {
    ControllerRig rig;
    ASSERT_TRUE(rig.doc.addPictureTrack(videoOf(250 * 12, true), noPictures));  // 250 s at 12 a second
    ASSERT_GE(rig.doc.frameCount(), 3000);
    rig.panel.resize(test::px(1200), test::px(300));
    rig.panel.show();
    settle();
    FrameStrip* s = rig.panel.strip();
    s->setBeatWidth(40);
    s->setLaneScale(100);  // the beats' labels shown: the box below starts on them
    settle();
    QElapsedTimer clock;
    clock.start();
    for (int i = 0; i < 10; ++i) {
        s->repaint();
        EXPECT_EQ(s->frameAt(s->cellRect(2500).center()), 2500);
        click(s, s->cellRect(i * 2).center());
    }
    const QPoint start(5, s->cellRect(0).bottom() + FrameStrip::kLabelHeight / 2);
    press(s, start);
    for (int i = 1; i <= 50; ++i) {
        move(s, start + QPoint(i * 20, -40));
        s->repaint();
    }
    release(s, start + QPoint(1000, -40));
    // A shared CI runner runs the UI tests side by side, so its clock measures the load more than the timeline.
    if (!qEnvironmentVariableIsSet("CI"))
        EXPECT_LT(clock.elapsed(), 600);
    EXPECT_GE(s->selectedFrames().size(), 20u);
}

namespace {

QKeyEvent key(QEvent::Type type, int code, Qt::KeyboardModifiers mods = {}) {
    return QKeyEvent(type, code, mods);
}

// Space typed as Qt delivers it to the widget with the keyboard: offered to the shortcuts first, then pressed and released, each
// through the application, which its event filters hear.
void typeSpace(QWidget* to) {
    for (const QEvent::Type type : {QEvent::ShortcutOverride, QEvent::KeyPress, QEvent::KeyRelease}) {
        QKeyEvent e(type, Qt::Key_Space, Qt::NoModifier, QStringLiteral(" "));
        QCoreApplication::sendEvent(to, &e);
    }
}

// A 16-bit mono WAV of `seconds`: silent for its first half, a loud square wave for the rest.
QByteArray halfLoudWav(double seconds) {
    const int rate = 8000;
    const int count = static_cast<int>(seconds * rate);
    QByteArray pcm;
    for (int i = 0; i < count; ++i) {
        const qint16 v = static_cast<qint16>(i < count / 2 ? 0 : (i % 20 < 10 ? 30000 : -30000));
        pcm.append(reinterpret_cast<const char*>(&v), 2);
    }
    QByteArray wav("RIFF");
    const auto u32 = [&](quint32 v) { wav.append(reinterpret_cast<const char*>(&v), 4); };
    const auto u16 = [&](quint16 v) { wav.append(reinterpret_cast<const char*>(&v), 2); };
    u32(static_cast<quint32>(36 + pcm.size()));
    wav.append("WAVEfmt ");
    u32(16);
    u16(1);
    u16(1);
    u32(rate);
    u32(rate * 2);
    u16(2);
    u16(16);
    wav.append("data");
    u32(static_cast<quint32>(pcm.size()));
    return wav + pcm;
}

}

// The timeline showed for every canvas at once. Each canvas keeps its own open or closed.
TEST_F(TimelineUiTest, EachCanvasHasItsOwnTimeline) {
    showTimeline();
    Document* first = doc;
    EXPECT_TRUE(card()->isVisible());
    window->newDocument();
    settle();
    Document* second = window->tabs()->currentDocument();
    ASSERT_NE(second, first);
    EXPECT_FALSE(card()->isVisible());
    EXPECT_FALSE(command("canvas.showTimeline")->isChecked());
    EXPECT_FALSE(window->tabs()->timelineButtonsOf(second)->timelineButton()->isChecked());
    EXPECT_TRUE(window->tabs()->timelineButtonsOf(first)->timelineButton()->isChecked());
    window->tabs()->setCurrentIndex(0);
    settle();
    EXPECT_EQ(window->tabs()->currentDocument(), first);
    EXPECT_TRUE(card()->isVisible());
    EXPECT_TRUE(command("canvas.showTimeline")->isChecked());
}

TEST_F(TimelineUiTest, HandleSetsTheHeight) {
    showTimeline();
    auto* splitter = window->findChild<QSplitter*>(QStringLiteral("timelineSplitter"));
    ASSERT_TRUE(splitter);
    EXPECT_EQ(splitter->widget(1), card());
    window->tabs()->setTimelineHeight(test::px(420));
    settle();
    EXPECT_NEAR(card()->height(), test::px(420), 2);
    window->tabs()->setTimelineHeight(test::px(190));
    settle();
    EXPECT_NEAR(card()->height(), test::px(190), 2);
    EXPECT_GT(strip()->parentWidget()->height(), 0);
}

// The handle between the canvas and the timeline was a band of border colour across the window. It is the tool tray's grip now,
// in a gap that shows what is behind it, in the accent colour while the pointer is on it.
TEST_F(TimelineUiTest, HandleIsTheTrayGrip) {
    showTimeline();
    auto* splitter = window->findChild<QSplitter*>(QStringLiteral("timelineSplitter"));
    ASSERT_TRUE(splitter);
    QSplitterHandle* handle = splitter->handle(1);
    const auto shot = [&] { return window->grab(QRect(handle->mapTo(window.get(), QPoint(0, 0)), handle->size())).toImage(); };
    const QPoint middle(handle->width() / 2, handle->height() / 2);
    const QPoint end(1, handle->height() / 2);
    // The grab has the screen's device pixels, more than the handle's own on a scaled screen.
    const auto at = [](const QImage& image, QPoint p) { return image.pixelColor((QPointF(p) * image.devicePixelRatio()).toPoint()); };
    QImage before = shot();
    EXPECT_NE(at(before, end), Theme::color(Theme::Token::Border)) << "no band across the gap";
    EXPECT_EQ(at(before, middle), Theme::color(Theme::Token::BorderStrong)) << "the grip";
    QEnterEvent enter(QPointF(middle), QPointF(middle), handle->mapToGlobal(QPointF(middle)));
    QCoreApplication::sendEvent(handle, &enter);
    EXPECT_EQ(at(shot(), middle), Theme::color(Theme::Token::Accent)) << "hovered";
}

// The canvas card and the timeline card were 19 px apart, the canvas window's resize band and the handle's 8 px between them; the
// gap is the workspace's one gap now, with the grip in it.
TEST_F(TimelineUiTest, TimelineGapIsTheWorkspaceGap) {
    showTimeline();
    auto* canvasWindow = window->findChild<QMdiSubWindow*>();
    ASSERT_TRUE(canvasWindow);
    const int frame = DoodleboldStyle::frameMargin();
    const int canvasBottom = canvasWindow->mapTo(window.get(), QPoint(0, canvasWindow->height() - frame)).y();
    auto* timeline = static_cast<PanelCard*>(card());
    const QRect lanes(timeline->mapTo(window.get(), timeline->cardRect().topLeft()), timeline->cardRect().size());
    EXPECT_EQ(lanes.top() - canvasBottom, Theme::kWorkspaceGap);
}

// Clips always looked selected. Only the clicked one is drawn in the accent colour, and Delete removes it.
TEST_F(TimelineUiTest, ClickedClipDeletes) {
    ControllerRig rig;
    ASSERT_TRUE(rig.controller.addSoundFile(QStringLiteral("/sounds/a.wav"), QByteArray("RIFF"), 2.0));
    const int id = rig.doc.animation().sounds.front().id;
    rig.panel.show();
    settle();
    FrameStrip* s = rig.panel.strip();
    const QRect r = s->soundRect(id);
    const QPoint inside(r.center().x(), r.bottom() - 3);
    const QRgb before = s->grab().toImage().pixel(inside);
    EXPECT_TRUE(s->selectedSounds().empty());
    click(s, r.center());
    EXPECT_EQ(s->selectedSounds(), std::vector<int>{id});
    EXPECT_NE(s->grab().toImage().pixel(inside), before);
    auto overrideDelete = key(QEvent::ShortcutOverride, Qt::Key_Delete);
    QCoreApplication::sendEvent(s, &overrideDelete);
    EXPECT_TRUE(overrideDelete.isAccepted());  // the timeline's, not the menus'
    auto press = key(QEvent::KeyPress, Qt::Key_Delete);
    QCoreApplication::sendEvent(s, &press);
    EXPECT_TRUE(rig.doc.animation().sounds.empty());
    EXPECT_TRUE(s->selectedSounds().empty());
}

TEST_F(TimelineUiTest, DraggingASoundClipsEndsTrimsIt) {
    ControllerRig rig;
    ASSERT_TRUE(rig.controller.addSoundFile(QStringLiteral("/sounds/a.wav"), QByteArray("RIFF"), 2.0));
    const int id = rig.doc.animation().sounds.front().id;
    rig.panel.show();
    settle();
    FrameStrip* s = rig.panel.strip();
    const int beat = s->beatWidth();
    QRect r = s->soundRect(id);
    QPoint end(r.right() - 2, r.center().y());
    press(s, end);
    move(s, end - QPoint(6 * beat, 0));
    release(s, end - QPoint(6 * beat, 0));
    const auto clip = [&] { return rig.doc.animation().sounds.front(); };
    EXPECT_NEAR(clip().trimEnd, 0.5, 0.01);
    EXPECT_NEAR(clip().playedSeconds(), 1.5, 0.01);
    r = s->soundRect(id);
    const QPoint start(r.left() + 2, r.center().y());
    press(s, start);
    move(s, start + QPoint(2 * beat, 0));
    release(s, start + QPoint(2 * beat, 0));
    EXPECT_EQ(clip().startBeat, 2);
    EXPECT_NEAR(clip().trimStart, 2.0 / 12.0, 1e-9);
    EXPECT_EQ(s->soundRect(id).left(), r.left() + 2 * beat);
    ASSERT_TRUE(rig.doc.undo());
    EXPECT_EQ(rig.doc.animation().sounds.front().startBeat, 0);
}

TEST_F(TimelineUiTest, ASoundClipCanStartAtAnExactSecond) {
    ControllerRig rig;
    ASSERT_TRUE(rig.controller.addSoundFile(QStringLiteral("/sounds/a.wav"), QByteArray("RIFF"), 1.0));
    const int id = rig.doc.animation().sounds.front().id;
    rig.controller.setSoundStart(id, 4.0);
    EXPECT_EQ(rig.doc.animation().sounds.front().startBeat, 48);
    EXPECT_DOUBLE_EQ(rig.doc.animation().sounds.front().startSeconds(12.0), 4.0);
}

TEST_F(TimelineUiTest, ASoundClipShowsItsWaveform) {
    if (!test::systemFfmpeg())
        GTEST_SKIP() << "no FFmpeg on this machine";
    ControllerRig rig;
    ASSERT_TRUE(rig.controller.addSoundFile(QStringLiteral("/sounds/a.wav"), halfLoudWav(1.0), 1.0));
    const SoundClip clip = rig.doc.animation().sounds.front();
    rig.panel.show();
    settle();
    EXPECT_FALSE(rig.controller.soundPeaks(clip));  // measured on a thread, the first time it is asked for
    rig.controller.waitForPeaks();
    const SoundPeaks* peaks = rig.controller.soundPeaks(clip);
    ASSERT_TRUE(peaks);
    EXPECT_LT(peaks->loudest(0.1, 0.4), 5);
    EXPECT_GT(peaks->loudest(0.6, 0.9), 200);
    // Drawn: the loud half has lines reaching near the clip's edges, the quiet half only a hairline.
    const QRect r = rig.panel.strip()->soundRect(clip.id);
    const QImage shot = rig.panel.strip()->grab().toImage();
    const QColor body = shot.pixelColor(r.left() + r.width() / 4, r.top() + 8);
    EXPECT_NE(shot.pixelColor(r.left() + r.width() * 3 / 4, r.top() + 8), body);
}

TEST_F(TimelineUiTest, CtrlASelectsAllFrames) {
    showTimeline();
    frames(5);
    panel()->findChild<QSlider*>(QStringLiteral("timelineTrackHeight"))->setValue(100);  // the beats' labels shown
    auto override = key(QEvent::ShortcutOverride, Qt::Key_A, Qt::ControlModifier);
    QCoreApplication::sendEvent(strip(), &override);
    EXPECT_TRUE(override.isAccepted());
    auto selectAll = key(QEvent::KeyPress, Qt::Key_A, Qt::ControlModifier);
    QCoreApplication::sendEvent(strip(), &selectAll);
    EXPECT_EQ(panel()->selectedFrames().size(), 5u);
    // A box can start on the beat numbers under the frames …
    const QPoint from = strip()->labelRect(1).center();
    press(strip(), from);
    move(strip(), strip()->cellRect(3).center());
    release(strip(), strip()->cellRect(3).center());
    EXPECT_EQ(panel()->selectedFrames(), (std::vector<int>{1, 2, 3}));
    // … and a click on one still picks its frame.
    click(strip(), strip()->labelRect(4).center());
    EXPECT_EQ(doc->currentFrame(), 4);
    EXPECT_EQ(panel()->selectedFrames(), (std::vector<int>{4}));
}

TEST_F(TimelineUiTest, HoldTakesExactNumber) {
    showTimeline();
    frames(3);
    click(strip(), strip()->cellRect(0).center());
    click(strip(), strip()->cellRect(1).center(), Qt::ShiftModifier);
    emit panel() -> holdSetRequested(5);  // Hold Frame …'s answer, for every selected frame
    EXPECT_EQ(holds(doc->animation()), (std::vector<int>{5, 5, 1}));
    QAction* loop = panel()->action(QStringLiteral("timelineLoop"));
    ASSERT_TRUE(loop);
    EXPECT_TRUE(loop->isCheckable());
    EXPECT_EQ(loop->isChecked(), doc->animation().loop);
    const bool was = doc->animation().loop;
    loop->trigger();
    EXPECT_EQ(doc->animation().loop, !was);
    EXPECT_EQ(loop->isChecked(), !was);
}

// The tracks: frames on one track draw over another's; each has a row with an eye, its name, Clear and a menu.
TEST_F(TimelineUiTest, TracksHaveTheirOwnLanesAndHeaders) {
    showTimeline();
    frames(3);
    use(panel(), "timelineAddTrackButton");
    settle();
    ASSERT_EQ(doc->animation().trackCount(), 2);
    EXPECT_EQ(doc->currentTrack(), 1);
    EXPECT_LT(strip()->laneTop(1), strip()->laneTop(0));  // the upper track on top
    TrackHeaders* headers = panel()->headers();
    ASSERT_TRUE(headers);
    EXPECT_EQ(headers->trackRow(1).top(), strip()->slotRect(1).top());
    // A frame of the lower track makes it current; Ctrl+A then selects its frames only.
    click(strip(), strip()->cellRect(0, 1).center());
    EXPECT_EQ(doc->currentTrack(), 0);
    EXPECT_EQ(doc->currentFrame(), 1);
    auto selectAll = QKeyEvent(QEvent::KeyPress, Qt::Key_A, Qt::ControlModifier);
    QCoreApplication::sendEvent(strip(), &selectAll);
    EXPECT_EQ(panel()->selectedFrames(), (std::vector<int>{0, 1, 2}));
    // New Frame goes on the current track.
    use(panel(), "timelineNewFrame");
    EXPECT_EQ(doc->animation().tracks[0].frameCount(), 4);
    EXPECT_EQ(doc->animation().tracks[1].frameCount(), 1);
    // Clicking the upper track's row chooses it. It has ended at the playhead (one frame of one beat), so the playhead goes back to
    // its frame; clicking a track that shows at the playhead leaves the playhead where it is.
    ASSERT_GT(doc->beat(), 0);
    click(headers, headers->trackRow(1).center());
    EXPECT_EQ(doc->currentTrack(), 1);
    EXPECT_EQ(doc->beat(), 0);
    click(headers, headers->trackRow(0).center());
    EXPECT_EQ(doc->currentTrack(), 0);
    EXPECT_EQ(doc->beat(), 0);
}

// Tracks, sound and video can be hidden; what is hidden doesn't play or show.
TEST_F(TimelineUiTest, HeadersHideAndLock) {
    ControllerRig rig;
    ASSERT_TRUE(rig.doc.fillLayer(rig.doc.currentLayerId(), QColor(200, 30, 30)));
    ASSERT_TRUE(rig.doc.addTrack());
    ASSERT_TRUE(rig.doc.fillLayer(rig.doc.currentLayerId(), QColor(30, 30, 200)));
    ASSERT_TRUE(rig.controller.addSoundFile(QStringLiteral("/sounds/a.wav"), QByteArray("RIFF"), 1.0));
    ASSERT_TRUE(rig.doc.addPictureTrack(videoOf(12, false), noPictures));
    const Animation& a = rig.doc.animation();
    // Imports go to the bottom: the video's track under the sound's, then the frames tracks.
    ASSERT_EQ(a.trackCount(), 4);
    EXPECT_EQ(a.tracks[0].kind, TrackKind::Frames);  // the video's: a drawn track like any
    EXPECT_EQ(a.tracks[1].kind, TrackKind::Sound);
    EXPECT_EQ(a.tracks[2].kind, TrackKind::Frames);
    EXPECT_EQ(a.tracks[3].kind, TrackKind::Frames);
    rig.panel.resize(test::px(1000), test::px(520));
    rig.panel.show();
    settle();
    TrackHeaders* h = rig.panel.headers();
    // Square rows that touch, the eye with the lock beside it (the redesign's one row of controls per track).
    for (int t = 1; t < 4; ++t)
        EXPECT_EQ(h->trackRow(t).bottom() + 1, h->trackRow(t - 1).top()) << t;
    EXPECT_LT(h->lockRect(h->trackRow(2)).right(), h->eyeRect(h->trackRow(2)).left());
    EXPECT_EQ(h->lockRect(h->trackRow(2)).top(), h->eyeRect(h->trackRow(2)).top());
    EXPECT_GT(qBlue(rig.doc.projection().pixel(10, 10)), 150);
    click(h, h->eyeRect(h->trackRow(3)).center());
    EXPECT_TRUE(rig.doc.animation().tracks[3].hidden);
    EXPECT_GT(qRed(rig.doc.projection().pixel(10, 10)), 150);
    click(h, h->eyeRect(h->trackRow(0)).center());  // the video's track: a drawn track, hidden as any
    EXPECT_TRUE(rig.doc.animation().tracks[0].hidden);
    click(h, h->eyeRect(h->trackRow(2)).center());  // the only frames track shown stays shown
    EXPECT_FALSE(rig.doc.animation().tracks[2].hidden);
    click(h, h->eyeRect(h->trackRow(3)).center());
    click(h, h->eyeRect(h->trackRow(1)).center());
    EXPECT_TRUE(rig.doc.animation().tracks[1].hidden);
    EXPECT_FALSE(rig.doc.animation().heard(rig.doc.animation().sounds.front()));
    // Locked: its frames can't change and its layers can't be painted.
    click(h, h->trackRow(3).center());
    click(h, h->lockRect(h->trackRow(3)).center());
    EXPECT_TRUE(rig.doc.animation().tracks[3].locked);
    EXPECT_EQ(rig.doc.currentTrack(), 3);
    EXPECT_FALSE(rig.doc.newFrame());
    EXPECT_FALSE(rig.doc.paintTarget(rig.doc.currentLayerId()));
    click(h, h->lockRect(h->trackRow(3)).center());
    EXPECT_TRUE(rig.doc.newFrame());
}

// Tracks can be dragged up and down.
TEST_F(TimelineUiTest, DraggingATrackRowMovesTheTrack) {
    ControllerRig rig;
    ASSERT_TRUE(rig.doc.addTrack());
    ASSERT_TRUE(rig.doc.renameTrack(1, QStringLiteral("Top")));
    rig.panel.resize(test::px(1000), test::px(420));
    rig.panel.show();
    settle();
    TrackHeaders* h = rig.panel.headers();
    const QPoint from = h->trackRow(1).center();
    const QPoint to = h->trackRow(0).center();
    press(h, from);
    move(h, from + QPoint(0, 10));
    move(h, to);
    release(h, to);
    EXPECT_EQ(rig.doc.animation().tracks[0].name, QStringLiteral("Top"));
    // A click without dragging chooses the track.
    click(h, h->trackRow(1).center());
    EXPECT_EQ(rig.doc.currentTrack(), 1);
}

// Dragging a clip upwards made its track vanish while it still played. It stays on a sound track.
TEST_F(TimelineUiTest, ClipStaysOnSoundTrack) {
    ControllerRig rig;
    ASSERT_TRUE(rig.controller.addSoundFile(QStringLiteral("/sounds/a.wav"), QByteArray("RIFF"), 1.0));
    ASSERT_TRUE(rig.controller.addSoundFile(QStringLiteral("/sounds/b.wav"), QByteArray("RIFF"), 1.0));
    rig.panel.resize(test::px(1000), test::px(420));
    rig.panel.show();
    settle();
    FrameStrip* s = rig.panel.strip();
    const Animation& a = rig.doc.animation();
    const int b = a.sounds[1].id;
    const int track = a.sounds[1].track;
    QRect r = s->soundRect(b);
    // Upwards past the top: onto no sound track, so it stays where it is.
    press(s, r.center());
    move(s, r.center() + QPoint(s->beatWidth() * 3, -4));
    move(s, QPoint(r.center().x() + s->beatWidth() * 3, 1));
    release(s, QPoint(r.center().x() + s->beatWidth() * 3, 1));
    EXPECT_EQ(rig.doc.animation().sounds[1].track, track);
    EXPECT_EQ(rig.doc.animation().sounds[1].startBeat, 3);
    // Down onto the other clip's sound track, past the end of the clip there: it goes onto it.
    r = s->soundRect(b);
    const QPoint below(r.center().x() + s->beatWidth() * 12, s->soundRect(a.sounds[0].id).center().y());
    press(s, r.center());
    move(s, r.center() + QPoint(s->beatWidth() * 12, 8));
    move(s, below);
    release(s, below);
    EXPECT_EQ(rig.doc.animation().sounds[1].track, rig.doc.animation().sounds[0].track);
    EXPECT_EQ(rig.doc.animation().sounds[1].startBeat, 15);
    // Over the frames track it keeps to its own.
    r = s->soundRect(b);
    const QPoint frames(r.center().x() + s->beatWidth() * 2, s->cellRect(0).center().y());
    press(s, r.center());
    move(s, r.center() + QPoint(0, 8));
    move(s, frames);
    release(s, frames);
    EXPECT_EQ(rig.doc.animation().sounds[1].track, rig.doc.animation().sounds[0].track);
}

TEST_F(TimelineUiTest, EndAtSetsWhereAClipStops) {
    ControllerRig rig;
    ASSERT_TRUE(rig.controller.addSoundFile(QStringLiteral("/sounds/a.wav"), QByteArray("RIFF"), 6.0));
    const int id = rig.doc.animation().sounds.front().id;
    rig.controller.setSoundStart(id, 1.0);
    rig.controller.setSoundEnd(id, 4.0);
    const SoundClip clip = rig.doc.animation().sounds.front();
    EXPECT_DOUBLE_EQ(clip.endSeconds(12.0), 4.0);
    EXPECT_NEAR(clip.trimEnd, 3.0, 1e-9);
    rig.controller.setSoundEnd(id, 1.01);  // less than a beat after it starts
    EXPECT_DOUBLE_EQ(rig.doc.animation().sounds.front().endSeconds(12.0), 4.0);
    rig.controller.setSoundEnd(id, 30.0);  // past the file's end: as far as it goes
    EXPECT_DOUBLE_EQ(rig.doc.animation().sounds.front().trimEnd, 0.0);
}

// A slow machine's tick can come after the end is past, and skips the frames between: the last one is still where it stops.
TEST_F(TimelineUiTest, PlaybackEndsOnLastFrame) {
    showTimeline();
    frames(3);
    ASSERT_TRUE(doc->setPlayback(30, false));
    ASSERT_TRUE(doc->goToFrame(0));
    window->animation()->togglePlay();
    QThread::msleep(300);  // three times what the three frames take, with no tick in between
    EXPECT_TRUE(waitFor([&] { return !window->animation()->isPlaying(); }, 3000));
    EXPECT_EQ(doc->currentFrame(), 2);
}

TEST_F(TimelineUiTest, PlaybackShowsEveryTrackAtEachBeat) {
    showTimeline();
    ASSERT_TRUE(doc->fillLayer(doc->currentLayerId(), Qt::red));
    ASSERT_TRUE(doc->newFrame());
    ASSERT_TRUE(doc->fillLayer(doc->currentLayerId(), Qt::green));
    ASSERT_TRUE(doc->addTrack());  // one frame, its layer empty: the first track shows through
    // Slow: playback skips a beat whose tick comes late, and a busy CI runner's ticks came later than a 30 fps beat lasts.
    ASSERT_TRUE(doc->setPlayback(4, false));
    (void)doc->goToBeat(0);  // + Track went there already
    std::set<QRgb> seen;
    window->animation()->togglePlay();
    EXPECT_TRUE(waitFor(
        [&] {
            seen.insert(doc->projection().pixel(5, 5));
            return !window->animation()->isPlaying();
        },
        3000));
    EXPECT_TRUE(seen.count(QColor(Qt::red).rgba()));
    EXPECT_TRUE(seen.count(QColor(Qt::green).rgba()));
    EXPECT_EQ(doc->currentTrack(), 1);  // playing doesn't change the current track
}

// Thousands of frames were still slow in the window (canvas, Layers panel, timeline together).
// Going to a frame, New Frame, a hold and a click cost about the same as with a few frames (before: 28 to 110 ms each here).
TEST_F(TimelineUiTest, BigCanvasStaysQuick) {
    ASSERT_TRUE(doc->addPictureTrack(videoOf(250 * 12, true), noPictures));  // 250 s at 12 a second
    ASSERT_GE(doc->frameCount(), 3000);
    showTimeline();
    settle();
    QElapsedTimer clock;
    clock.start();
    for (int i = 0; i < 10; ++i) {
        command("animation.nextFrame")->trigger();
        settle();
        (void)doc->goToFrame(250 * i + 40);
        settle();
        (void)doc->changeHold({doc->currentFrame()}, 1);
        settle();
        click(strip(), strip()->cellRect(doc->currentFrame() + 1).center());
        settle();
    }
    command("canvas.newFrame")->trigger();
    settle();
    // A shared CI runner runs the UI tests side by side, so its clock measures the load more than the window.
    if (!qEnvironmentVariableIsSet("CI"))
        EXPECT_LT(clock.elapsed(), 1500);  // 41 steps
}

// Import the same sound twice, drag the lower one up: it vanished (it slid past the other clip,
// out of sight). Where it doesn't fit it stays on its own track, under the pointer.
TEST_F(TimelineUiTest, DraggedSoundStaysInSight) {
    ControllerRig rig;
    ASSERT_TRUE(rig.controller.addSoundFile(QStringLiteral("/sounds/a.wav"), QByteArray("RIFF"), 2.0));
    ASSERT_TRUE(rig.controller.addSoundFile(QStringLiteral("/sounds/a.wav"), QByteArray("RIFF"), 2.0));
    rig.panel.resize(test::px(1000), test::px(420));
    rig.panel.show();
    settle();
    FrameStrip* s = rig.panel.strip();
    const Animation& a = rig.doc.animation();
    const int lower = s->soundRect(a.sounds[0].id).top() > s->soundRect(a.sounds[1].id).top() ? a.sounds[0].id : a.sounds[1].id;
    const auto clip = [&] { return *std::ranges::find_if(a.sounds, [&](const SoundClip& c) { return c.id == lower; }); };
    const int track = clip().track;
    const QRect r = s->soundRect(lower);
    press(s, r.center());
    for (int i = 1; i <= 10; ++i)
        move(s, r.center() - QPoint(0, i * 6));
    release(s, r.center() - QPoint(0, 60));
    EXPECT_EQ(clip().track, track);
    EXPECT_EQ(clip().startBeat, 0);
    EXPECT_EQ(s->soundRect(lower), r);
}

// A video's sound kept playing when its track was hidden during playback.
TEST_F(TimelineUiTest, HiddenSoundGoesSilent) {
    ControllerRig rig;
    ASSERT_TRUE(rig.doc.newFrame());
    ASSERT_TRUE(rig.doc.setPlayback(2, true));  // slow: it plays through the test
    ASSERT_TRUE(rig.controller.addSoundFile(QStringLiteral("/videos/clip.wav"), QByteArray("RIFF"), 60.0));
    const SoundClip clip = rig.doc.animation().sounds.front();
    const int track = rig.doc.animation().indexOfTrack(clip.track);
    ASSERT_TRUE(rig.doc.goToFrame(0));
    rig.controller.togglePlay();
    ASSERT_TRUE(rig.controller.isPlaying());
    EXPECT_EQ(rig.controller.playingSounds(), std::vector<int>{clip.id});
    ASSERT_TRUE(rig.doc.setTrackHidden(track, true));
    EXPECT_TRUE(rig.controller.playingSounds().empty());
    ASSERT_TRUE(rig.doc.setTrackHidden(track, false));
    EXPECT_EQ(rig.controller.playingSounds(), std::vector<int>{clip.id});
    ASSERT_TRUE(rig.doc.setSoundMuted(clip.id, true));
    EXPECT_TRUE(rig.controller.playingSounds().empty());
    rig.controller.stop();
}

// After a click on the canvas, frames chosen in the timeline and Delete cleared the canvas's
// layer. Delete deletes the frames chosen in the timeline until the next click elsewhere.
TEST_F(TimelineUiTest, DeleteRemovesChosenFrames) {
    showTimeline();
    ASSERT_TRUE(doc->fillLayer(doc->currentLayerId(), Qt::red));
    command("canvas.newFrame")->trigger();
    ASSERT_TRUE(doc->fillLayer(doc->currentLayerId(), Qt::green));
    command("canvas.newFrame")->trigger();
    ASSERT_TRUE(doc->fillLayer(doc->currentLayerId(), Qt::blue));
    settle();
    QWidget* canvas = window->tabs()->currentCanvas();
    ASSERT_TRUE(canvas);
    click(canvas, canvas->rect().center());
    click(strip(), strip()->cellRect(0).center());
    click(strip(), strip()->cellRect(1).center(), Qt::ShiftModifier);
    canvas->setFocus();  // the canvas takes the keyboard when the pointer passes over it
    command("layer.erase")->trigger();
    ASSERT_EQ(doc->frameCount(), 1);
    EXPECT_TRUE(animation_ops::frameHasDrawing(doc->state(), 0, 0));  // the blue one, left
    // A click on the canvas gives Delete back to the layer.
    click(canvas, canvas->rect().center());
    EXPECT_FALSE(strip()->selectionActive());
}

// Nothing showed how much time passes. A ruler over the lanes, in beats, labelled ("0f, 6f, 12f"; TheRulerLabelsBeatsAsTheMock),
// that moves the playhead.
TEST_F(TimelineUiTest, RulerMovesThePlayhead) {
    showTimeline();
    frames(40);
    ASSERT_TRUE(doc->goToFrame(0));
    settle();
    TimeRuler* ruler = panel()->ruler();
    ASSERT_TRUE(ruler);
    EXPECT_LT(ruler->geometry().bottom(), strip()->parentWidget()->mapTo(panel(), QPoint(0, 0)).y() + 1);  // over the lanes
    EXPECT_EQ(ruler->xOfBeat(14), strip()->mapTo(panel(), QPoint(strip()->cellRect(14).left(), 0)).x() - ruler->x());
    click(ruler, QPoint(ruler->xOfBeat(14) + 3, TimeRuler::kHeight / 2));
    EXPECT_EQ(doc->beat(), 14);
    EXPECT_EQ(doc->currentFrame(), 14);
}

// Zoom out to see more tracks, as the frames zoom out.
TEST_F(TimelineUiTest, TheTracksCanBeMadeShorterToSeeMore) {
    showTimeline();
    use(panel(), "timelineAddTrackButton");
    use(panel(), "timelineAddTrackButton");
    auto* height = panel()->findChild<QSlider*>(QStringLiteral("timelineTrackHeight"));
    EXPECT_EQ(height->value(), FrameStrip::kDefaultLaneScale);  // the starting height
    height->setValue(100);
    settle();
    const int tall = strip()->slotRect(0).height();
    ASSERT_TRUE(height);
    height->setValue(FrameStrip::kMinLaneScale);
    settle();
    EXPECT_LT(strip()->slotRect(0).height(), tall / 2);
    EXPECT_EQ(strip()->labelHeight(), 0);  // the beat numbers go when the lanes are small
    TrackHeaders* h = panel()->headers();
    EXPECT_EQ(h->trackRow(0).height(), strip()->slotRect(0).height());
    EXPECT_EQ(h->trackRow(1).bottom() + 1, h->trackRow(0).top());
    EXPECT_LT(h->lockRect(h->trackRow(0)).right(), h->eyeRect(h->trackRow(0)).left());  // beside the eye
    click(strip(), strip()->cellRect(0, 0).center());
    EXPECT_EQ(doc->currentTrack(), 0);
}

// A frame still loading looked blank; it shows a loading sign until its picture is ready.
TEST_F(TimelineUiTest, AFrameStillLoadingShowsASign) {
    ControllerRig rig;
    ASSERT_TRUE(rig.doc.fillLayer(rig.doc.currentLayerId(), Qt::white));
    rig.panel.resize(test::px(900), test::px(300));
    FrameStrip* s = rig.panel.strip();
    s->resize(test::px(800), test::px(200));
    const QRect cell = s->cellRect(0);
    const QPoint onRing(cell.center().x() - 9, cell.center().y());
    const QImage loading = s->grab().toImage();  // nothing read yet: the sign's ring, not the frame's white
    EXPECT_LT(loading.pixelColor(onRing).lightness(), 200);
    rig.panel.show();
    EXPECT_TRUE(waitFor(
        [&] {
            settle();
            return s->grab().toImage().pixelColor(onRing).lightness() == 255;  // the white frame's thumbnail
        },
        2000));
}

namespace {

SoundClip namedClip(const QString& name, double seconds) {
    SoundClip c;
    c.name = name;
    c.data = std::make_shared<const QByteArray>("RIFF");
    c.seconds = seconds;
    return c;
}

const SoundClip& clipOf(const Document& doc, int id) {
    const std::vector<SoundClip>& sounds = doc.animation().sounds;
    return *std::ranges::find_if(sounds, [id](const SoundClip& c) { return c.id == id; });
}

}

// With the timeline showing, a click in it made the main window tile off the left of the screen
// (COSMIC on Wayland, 2560 x 1440). Its rows of buttons and its hint asked for 1749 px of window, more than a tiled half of
// the screen, so the window had to grow past its tile. Shown and clicked anywhere, the timeline leaves the window's place,
// size, least size and state as they were.
TEST_F(TimelineUiTest, ClickLeavesWindowAlone) {
    window->resize(test::px(1270), test::px(1380));  // a tiled half of the screen, narrower than the timeline's rows laid side by side
    settle();
    const QRect geometry = window->geometry();
    const QSize least = window->minimumSize();
    const Qt::WindowStates state = window->windowState();
    const auto unchanged = [&](const char* after) {
        settle();
        EXPECT_EQ(window->geometry(), geometry) << after;
        EXPECT_EQ(window->minimumSize(), least) << after;
        EXPECT_EQ(window->windowState(), state) << after;
    };
    showTimeline();
    unchanged("showing the timeline");
    frames(4);
    const int clip = doc->addSound(namedClip(QStringLiteral("a sound with a rather long name, as songs have.wav"), 1.0)).value();
    unchanged("a sound");
    FrameStrip* s = strip();
    click(s, s->cellRect(1).center());
    unchanged("a click on a frame");
    click(s, s->cellRect(3).center(), Qt::ShiftModifier);
    click(s, s->cellRect(0).center(), Qt::ControlModifier);
    unchanged("Shift and Ctrl+click");
    press(s, QPoint(4, s->cellRect(0).center().y()));
    move(s, s->cellRect(2).center());
    release(s, s->cellRect(2).center());
    unchanged("a selection box");
    click(s, s->soundRect(clip).center());
    unchanged("a click on a clip");
    click(panel()->headers(), panel()->headers()->trackRow(doc->currentTrack()).center());
    click(panel()->ruler(), QPoint(panel()->ruler()->xOfBeat(2), TimeRuler::kHeight / 2));
    unchanged("the headers and the ruler");
    for (const char* name : {"timelinePrevious", "timelineNext", "timelineNewFrame", "timelineDuplicate", "timelineLoop",
                             "timelineOnionSkin", "timelineFit", "timelineAddTrackButton", "timelinePlay", "timelinePlay"})
        use(panel(), name);
    unchanged("the buttons");
}

// Del after frames chosen in the timeline sometimes cleared them and sometimes the canvas.
// - A pen's press on the canvas comes without a mouse press, so after painting the timeline still had Delete.
// - A click on a panel that doesn't take the keyboard left it with the timeline, and the timeline cleared its frames though it
//   wasn't used last.
// Every press counts now, the mouse's, a pen's or a finger's, and both ways Delete arrives ask the same: what was used last.
TEST_F(TimelineUiTest, DeleteActsOnWhatWasUsedLast) {
    showTimeline();
    QWidget* canvas = window->tabs()->currentCanvas();
    ASSERT_TRUE(canvas);
    const auto paintFrames = [&] {
        for (int f = 0; f < 3; ++f) {
            ASSERT_TRUE(doc->goToFrame(f));
            ASSERT_TRUE(doc->fillLayer(doc->currentLayerId(), Qt::red));
        }
    };
    frames(3);
    paintFrames();
    const auto chooseFrames01 = [&] {  // the second frame is the current one
        click(strip(), strip()->cellRect(0).center());
        click(strip(), strip()->cellRect(1).center(), Qt::ShiftModifier);
        ASSERT_EQ(strip()->selectedFrames(), (std::vector<int>{0, 1}));
    };
    // Delete as the window delivers it: to the widget with the keyboard if it takes it, else to Canvas > Clear.
    const auto del = [&] {
        QWidget* focus = window->focusWidget() ? window->focusWidget() : window.get();
        auto override = key(QEvent::ShortcutOverride, Qt::Key_Delete);
        QCoreApplication::sendEvent(focus, &override);
        if (override.isAccepted()) {
            auto press = key(QEvent::KeyPress, Qt::Key_Delete);
            QCoreApplication::sendEvent(focus, &press);
        } else {
            command("layer.erase")->trigger();
        }
    };
    const auto drawn = [&](int frame) { return animation_ops::frameHasDrawing(doc->state(), 0, frame); };

    // The timeline used last, with the keyboard: its frames.
    chooseFrames01();
    del();
    EXPECT_EQ(doc->frameCount(), 1);
    ASSERT_TRUE(doc->undo());

    // A pen's press elsewhere, as on the canvas: the layer, though the timeline still has the keyboard.
    chooseFrames01();
    const QPointF at(10, 10);
    QTabletEvent pen(QEvent::TabletPress, QPointingDevice::primaryPointingDevice(), at, window->statusBar()->mapToGlobal(at), 0.5, 0, 0, 0,
                     0, 0, Qt::NoModifier, Qt::LeftButton, Qt::LeftButton);
    QCoreApplication::sendEvent(window->statusBar(), &pen);
    EXPECT_FALSE(strip()->selectionActive());
    EXPECT_EQ(window->focusWidget(), strip());
    del();
    EXPECT_TRUE(drawn(0));
    EXPECT_FALSE(drawn(1));
    paintFrames();

    // A press on the timeline's buttons, which don't take the keyboard, is using it: it has the keyboard again, and keeps
    // Delete when the canvas takes the keyboard as the pointer passes over it. The press elsewhere before it ended the two frames
    // (round 5): the one the canvas shows is left, and goes.
    chooseFrames01();
    click(window->statusBar(), QPoint(10, 10));
    EXPECT_FALSE(strip()->selectionActive());
    EXPECT_EQ(strip()->selectedFrames(), std::vector<int>{1});
    canvas->setFocus();
    use(panel(), "timelineZoomIn");
    EXPECT_TRUE(strip()->selectionActive());
    EXPECT_EQ(window->focusWidget(), strip());
    canvas->setFocus();
    del();
    EXPECT_EQ(doc->frameCount(), 2);
    ASSERT_TRUE(doc->undo());

    // A dialog belongs to what opened it: a press there leaves Delete where it was.
    chooseFrames01();
    QDialog dialog(window.get());
    dialog.show();
    settle();
    click(&dialog, QPoint(5, 5));
    EXPECT_TRUE(strip()->selectionActive());
    dialog.close();

    // Hiding the timeline ends it.
    command("canvas.showTimeline")->trigger();
    settle();
    EXPECT_FALSE(strip()->selectionActive());
    showTimeline();
    EXPECT_FALSE(strip()->selectionActive());
}

// Feedback: "if the timeline is focused, pressing space should start playing it."
TEST_F(TimelineUiTest, SpacePlaysInTimeline) {
    showTimeline();
    frames(3);
    click(strip(), strip()->cellRect(0).center());
    ASSERT_EQ(window->focusWidget(), strip());
    auto override = key(QEvent::ShortcutOverride, Qt::Key_Space);
    QCoreApplication::sendEvent(strip(), &override);
    EXPECT_TRUE(override.isAccepted());  // the timeline's, not a menu's
    auto space = key(QEvent::KeyPress, Qt::Key_Space);
    QCoreApplication::sendEvent(strip(), &space);
    EXPECT_TRUE(window->animation()->isPlaying());
    QKeyEvent held(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier, QString(), true);
    QCoreApplication::sendEvent(strip(), &held);  // held down, it doesn't stop and start again
    EXPECT_TRUE(window->animation()->isPlaying());
    auto again = key(QEvent::KeyPress, Qt::Key_Space);
    QCoreApplication::sendEvent(strip(), &again);
    EXPECT_FALSE(window->animation()->isPlaying());
    // The canvas keeps Space for panning while it has the keyboard.
    window->tabs()->currentCanvas()->setFocus();
    auto onCanvas = key(QEvent::KeyPress, Qt::Key_Space);
    QCoreApplication::sendEvent(window->tabs()->currentCanvas(), &onCanvas);
    auto released = key(QEvent::KeyRelease, Qt::Key_Space);
    QCoreApplication::sendEvent(window->tabs()->currentCanvas(), &released);
    EXPECT_FALSE(window->animation()->isPlaying());
}

// Feedback: Space should play wherever the focus is, a layer picked in the Layers panel too; only the canvas, when it was the
// last thing used, keeps it for panning. A field being typed in keeps its spaces.
TEST_F(TimelineUiTest, SpacePlaysOutsideCanvas) {
    showTimeline();
    frames(3);
    AnimationController* c = window->animation();
    auto* tree = window->findChild<QTreeView*>(QStringLiteral("layerTree"));
    ASSERT_TRUE(tree);
    const auto layers = static_cast<LayerTreeModel*>(tree->model());
    click(tree->viewport(), tree->visualRect(layers->index(0, 0)).center());
    tree->setFocus();
    settle();
    ASSERT_EQ(QApplication::focusWidget(), tree);
    ASSERT_FALSE(tree->selectionModel()->selectedRows().empty());
    typeSpace(tree);
    EXPECT_TRUE(c->isPlaying());
    EXPECT_FALSE(tree->selectionModel()->selectedRows().empty());  // the list didn't take it
    typeSpace(tree);
    EXPECT_FALSE(c->isPlaying());
    // The timeline with the keyboard, as before.
    click(strip(), strip()->cellRect(0).center());
    ASSERT_EQ(QApplication::focusWidget(), strip());
    typeSpace(strip());
    EXPECT_TRUE(c->isPlaying());
    typeSpace(strip());
    EXPECT_FALSE(c->isPlaying());
    // A field being typed in.
    auto* field = new QLineEdit(window.get());
    field->show();
    field->setFocus();
    settle();
    ASSERT_EQ(QApplication::focusWidget(), field);
    typeSpace(field);
    EXPECT_FALSE(c->isPlaying());
    EXPECT_EQ(field->text(), QStringLiteral(" "));
    delete field;
    // The canvas, last focused, pans.
    CanvasView* canvas = window->tabs()->currentCanvas();
    canvas->setFocus();
    settle();
    ASSERT_EQ(QApplication::focusWidget(), canvas);
    typeSpace(canvas);
    EXPECT_FALSE(c->isPlaying());
    // With the timeline closed, Space is the list's again.
    command("canvas.showTimeline")->trigger();
    settle();
    tree->setFocus();
    typeSpace(tree);
    EXPECT_FALSE(c->isPlaying());
}

// Feedback: "i cant seem to select multiple sounds ... These should also be able to be moved in the tracks
// individually, as well as in group when selected."
TEST_F(TimelineUiTest, ClipsMoveTogether) {
    ControllerRig rig;
    ASSERT_TRUE(rig.controller.addSoundFile(QStringLiteral("/sounds/a.wav"), QByteArray("RIFF"), 1.0));  // 12 beats
    ASSERT_TRUE(rig.controller.addSoundFile(QStringLiteral("/sounds/b.wav"), QByteArray("RIFF"), 1.0));
    ASSERT_TRUE(rig.controller.addSoundFile(QStringLiteral("/sounds/c.wav"), QByteArray("RIFF"), 1.0));
    const Animation& an = rig.doc.animation();
    const int a = an.sounds[0].id, b = an.sounds[1].id, c = an.sounds[2].id;
    const int trackA = clipOf(rig.doc, a).track, trackB = clipOf(rig.doc, b).track;
    ASSERT_TRUE(rig.doc.moveSound(b, 20, trackB));
    ASSERT_TRUE(rig.doc.moveSound(c, 40, clipOf(rig.doc, c).track));
    rig.panel.resize(test::px(1000), test::px(520));
    rig.panel.show();
    FrameStrip* s = rig.panel.strip();
    s->setBeatWidth(10);
    settle();
    const auto chosen = [&] { return s->selectedSounds(); };
    const auto centre = [&](int id) { return s->soundRect(id).center(); };

    // Ctrl+click adds or removes a clip, Shift+click adds one.
    click(s, centre(a));
    EXPECT_EQ(chosen(), std::vector<int>{a});
    click(s, centre(b), Qt::ControlModifier);
    EXPECT_EQ(chosen(), (std::vector<int>{a, b}));
    click(s, centre(b), Qt::ControlModifier);
    EXPECT_EQ(chosen(), std::vector<int>{a});
    click(s, centre(c), Qt::ShiftModifier);
    EXPECT_EQ(chosen(), (std::vector<int>{a, c}));

    // Dragging one of them moves both by the same beats, as one undo step.
    const int steps = rig.doc.undoStack()->count();
    press(s, centre(a));
    move(s, centre(a) + QPoint(3 * s->beatWidth(), 0));
    release(s, centre(a) + QPoint(3 * s->beatWidth(), 0));
    EXPECT_EQ(clipOf(rig.doc, a).startBeat, 3);
    EXPECT_EQ(clipOf(rig.doc, c).startBeat, 43);
    EXPECT_EQ(rig.doc.undoStack()->count(), steps + 1);
    EXPECT_EQ(chosen(), (std::vector<int>{a, c}));

    // Up a sound track together: b onto a's track, c onto b's.
    click(s, centre(b));
    click(s, centre(c), Qt::ControlModifier);
    const QPoint up(centre(b).x(), centre(a).y());
    press(s, centre(b));
    move(s, centre(b) + QPoint(0, -8));
    move(s, up);
    release(s, up);
    EXPECT_EQ(clipOf(rig.doc, b).track, trackA);
    EXPECT_EQ(clipOf(rig.doc, c).track, trackB);
    EXPECT_EQ(clipOf(rig.doc, b).startBeat, 20);

    // Where one would overlap another clip, they stay where they last fitted.
    press(s, centre(b));
    move(s, centre(b) - QPoint(10 * s->beatWidth(), 0));  // b over a
    release(s, centre(b) - QPoint(10 * s->beatWidth(), 0));
    EXPECT_EQ(clipOf(rig.doc, b).startBeat, 20);
    EXPECT_EQ(clipOf(rig.doc, c).startBeat, 43);

    // A click without a drag leaves that one alone selected, and alone it moves alone.
    click(s, centre(b));
    EXPECT_EQ(chosen(), std::vector<int>{b});
    press(s, centre(b));
    move(s, centre(b) + QPoint(2 * s->beatWidth(), 0));
    release(s, centre(b) + QPoint(2 * s->beatWidth(), 0));
    EXPECT_EQ(clipOf(rig.doc, b).startBeat, 22);
    EXPECT_EQ(clipOf(rig.doc, c).startBeat, 43);

    // A box drawn from a sound track's empty space picks every clip it touches: b (22 to 34) and c (43 to 55), not a (3 to 15).
    const QPoint from(s->xOfBeat(30), centre(c).y());
    ASSERT_EQ(s->soundAt(from), 0);
    press(s, from);
    move(s, from + QPoint(20, 0));
    move(s, QPoint(s->xOfBeat(50), centre(b).y()));
    release(s, QPoint(s->xOfBeat(50), centre(b).y()));
    EXPECT_EQ(chosen(), (std::vector<int>{b, c}));

    // Delete removes them, one undo step.
    auto overrideDelete = key(QEvent::ShortcutOverride, Qt::Key_Delete);
    QCoreApplication::sendEvent(s, &overrideDelete);
    EXPECT_TRUE(overrideDelete.isAccepted());
    auto del = key(QEvent::KeyPress, Qt::Key_Delete);
    QCoreApplication::sendEvent(s, &del);
    ASSERT_EQ(rig.doc.animation().sounds.size(), 1u);
    EXPECT_EQ(rig.doc.animation().sounds.front().id, a);
    ASSERT_TRUE(rig.doc.undo());
    EXPECT_EQ(rig.doc.animation().sounds.size(), 3u);
}

namespace {

void wheel(QWidget* w, const QPoint& pos, int angle, Qt::KeyboardModifiers mods = {}) {
    QWheelEvent e(QPointF(pos), w->mapToGlobal(QPointF(pos)), QPoint(), QPoint(0, angle), Qt::NoButton, mods, Qt::NoScrollPhase, false);
    QCoreApplication::sendEvent(w, &e);
}

std::vector<int> frameIds(const Document& doc, int track) {
    std::vector<int> out;
    for (const AnimationFrame& f : doc.animation().tracks[static_cast<std::size_t>(track)].frames)
        out.push_back(f.id);
    return out;
}

}

// Feedback: "It works in a single track, but I should be able to move them from all tracks."
// A box picks the frames and clips it touches on every track, and dragging one of them moves them all, as one undo step.
TEST_F(TimelineUiTest, TracksMoveTogether) {
    ControllerRig rig;
    ASSERT_TRUE(rig.doc.newFrame());
    ASSERT_TRUE(rig.doc.addTrack());
    ASSERT_TRUE(rig.doc.newFrame());
    ASSERT_TRUE(rig.controller.addSoundFile(QStringLiteral("/sounds/a.wav"), QByteArray("RIFF"), 1.0));  // 12 beats
    const int clip = rig.doc.animation().sounds.front().id;
    ASSERT_TRUE(rig.doc.moveSound(clip, 0, clipOf(rig.doc, clip).track));
    const int lower = 1, upper = 2;  // over the sound track
    ASSERT_EQ(rig.doc.animation().tracks[upper].kind, TrackKind::Frames);
    rig.panel.resize(test::px(1000), test::px(520));
    rig.panel.show();
    FrameStrip* s = rig.panel.strip();
    s->setBeatWidth(30);
    settle();
    const std::vector<int> lowerBefore = frameIds(rig.doc, lower), upperBefore = frameIds(rig.doc, upper);

    // From the margin left of the upper track's first frame down to the clip, over the first frame of each track.
    const QPoint from(3, s->cellRect(upper, 0).center().y());
    const QPoint to(s->cellRect(upper, 0).left() + 10, s->soundRect(clip).center().y());
    press(s, from);
    move(s, from + QPoint(4, 4));
    move(s, to);
    release(s, to);
    std::vector<FrameStrip::Cell> cells = s->selectedCells();
    ASSERT_EQ(cells.size(), 2u);
    EXPECT_EQ(cells[0].track, lower);
    EXPECT_EQ(cells[1].track, upper);
    EXPECT_EQ(s->selectedSounds(), std::vector<int>{clip});

    const int steps = rig.doc.undoStack()->count();
    const QPoint grab = s->cellRect(lower, 0).center();
    const QPoint drop = grab + QPoint(s->beatWidth() + test::px(6), 0);  // past the middle of the next frame
    press(s, grab);
    move(s, grab + QPoint(test::px(8), 0));
    move(s, drop);
    release(s, drop);
    EXPECT_EQ(frameIds(rig.doc, lower), (std::vector<int>{lowerBefore[1], lowerBefore[0]}));
    EXPECT_EQ(frameIds(rig.doc, upper), (std::vector<int>{upperBefore[1], upperBefore[0]}));
    EXPECT_EQ(clipOf(rig.doc, clip).startBeat, 1);
    EXPECT_EQ(rig.doc.undoStack()->count(), steps + 1);
    ASSERT_TRUE(rig.doc.undo());
    EXPECT_EQ(frameIds(rig.doc, lower), lowerBefore);
    EXPECT_EQ(frameIds(rig.doc, upper), upperBefore);
    EXPECT_EQ(clipOf(rig.doc, clip).startBeat, 0);

    // Ctrl+click picks frames of another track too; a plain click leaves one alone selected.
    click(s, s->cellRect(lower, 1).center());
    click(s, s->cellRect(upper, 0).center(), Qt::ControlModifier);
    EXPECT_EQ(s->selectedCells().size(), 2u);
    EXPECT_TRUE(s->selectedSounds().empty());
    click(s, s->cellRect(upper, 0).center());
    EXPECT_EQ(s->selectedCells().size(), 1u);
}

TEST_F(TimelineUiTest, WheelScrollsTheTracks) {
    ControllerRig rig;
    for (int i = 0; i < 40; ++i)
        ASSERT_TRUE(rig.doc.newFrame());
    for (int i = 0; i < 6; ++i)
        ASSERT_TRUE(rig.doc.addTrack());
    rig.panel.resize(test::px(900), test::px(300));
    rig.panel.show();
    settle();
    auto* scroll = rig.panel.findChild<QScrollArea*>(QStringLiteral("timelineScroll"));
    ASSERT_TRUE(scroll);
    QScrollBar* down = scroll->verticalScrollBar();
    QScrollBar* along = scroll->horizontalScrollBar();
    ASSERT_GT(down->maximum(), 0);
    ASSERT_GT(along->maximum(), 0);
    TrackHeaders* headers = rig.panel.headers();
    wheel(headers, QPoint(60, 40), -120);
    const int wasDown = down->value();
    EXPECT_GT(wasDown, 0);
    wheel(headers, QPoint(60, 40), 120);
    EXPECT_LT(down->value(), wasDown);
    wheel(headers, QPoint(60, 40), -120);
    ASSERT_EQ(down->value(), wasDown);
    wheel(rig.panel.strip(), QPoint(100, 40), -120, Qt::ShiftModifier);
    EXPECT_GT(along->value(), 0);
    EXPECT_EQ(down->value(), wasDown);  // not a page down, as Qt's own Shift+wheel is
    wheel(headers, QPoint(20, 20), -120, Qt::ShiftModifier);
    EXPECT_GT(along->value(), 2 * QApplication::wheelScrollLines());
}

// Stands in for the system's sound output: keeps what it is given to play, and opens no sound device.
// Made before the player that uses it, so that it is still there when the player's end stops the output.
struct FakeSoundOutputs {
    struct Output : SoundOutput {
        FakeSoundOutputs* outputs;
        explicit Output(FakeSoundOutputs* o) : outputs(o) {}
        void start(QIODevice* mix) override { outputs->playing = mix; }
        void stop() override { outputs->playing = nullptr; }
    };
    QIODevice* playing = nullptr;
    SoundPlayback::OutputMaker maker() {
        return [this] { return std::make_unique<Output>(this); };
    }
};

// 0.1.53's packages were built without Qt Multimedia and played every clip silently. Every build now has it: making a player
// readies Qt Multimedia's start (no hardware video decoders looked for), with or without FFmpeg and a sound device.
TEST_F(TimelineUiTest, SoundPlaybackHasQtMultimedia) {
    for (const char* name : {"QT_FFMPEG_DECODING_HW_DEVICE_TYPES", "QT_FFMPEG_ENCODING_HW_DEVICE_TYPES"}) {
        qunsetenv(name);
        SoundPlayback player{[](const SoundClip&) { return std::shared_ptr<const DecodedSound>(); }};
        EXPECT_EQ(qgetenv(name), QByteArray(",")) << name;
    }
}

// Feedback: "on first play, the player freezes and audio crackles. Subsequent plays are fine."
// The first player started Qt Multimedia at Play (half a second to a second); now the clips are decoded and the output opened
// before. The clip plays from the samples the external FFmpeg decoded.
TEST_F(TimelineUiTest, TheSoundIsReadyBeforeTheFirstPlay) {
    if (!test::systemFfmpeg())
        GTEST_SKIP() << "no FFmpeg on this machine";
    FakeSoundOutputs outputs;
    ControllerRig rig;
    rig.controller.soundPlayback().setOutputMaker(outputs.maker());
    ASSERT_TRUE(rig.doc.newFrame());
    ASSERT_TRUE(rig.controller.addSoundFile(QStringLiteral("/sounds/a.wav"), halfLoudWav(1.0), 1.0));
    settle();
    rig.controller.waitForPeaks();
    const SoundClip clip = rig.doc.animation().sounds.front();
    ASSERT_TRUE(rig.controller.soundPeaks(clip)) << "decoded before Play";
    const SoundPlayback& sound = rig.controller.soundPlayback();
    EXPECT_EQ(sound.outputsMade(), 1);
    rig.controller.togglePlay();
    ASSERT_TRUE(rig.controller.isPlaying());
    EXPECT_EQ(rig.controller.playingSounds().size(), 1u);
    EXPECT_EQ(sound.outputsMade(), 1);  // Play opened nothing
    ASSERT_TRUE(outputs.playing);
    // The clip's first half is silent, its second loud: the mix gives the same, from its start.
    constexpr int kFrameBytes = DecodedSound::kChannels * 2;
    const auto loudest = [&](double seconds) {
        const QByteArray mixed = outputs.playing->read(qint64(seconds * DecodedSound::kRate) * kFrameBytes);
        const auto* samples = reinterpret_cast<const qint16*>(mixed.constData());
        int most = 0;
        for (qsizetype i = 0; i < mixed.size() / 2; ++i)
            most = std::max(most, std::abs(int(samples[i])));
        return most;
    };
    constexpr int kQuiet = 100;    // of 32767
    constexpr int kLoud = 15000;   // the mono clip's 30000, made stereo by FFmpeg at -3 dB a side: 21213
    EXPECT_LT(loudest(0.45), kQuiet);
    (void)loudest(0.1);  // on through its middle
    EXPECT_GT(loudest(0.3), kLoud);
    rig.controller.stop();
    EXPECT_FALSE(outputs.playing);
    rig.controller.togglePlay();
    rig.controller.stop();
    EXPECT_EQ(sound.outputsMade(), 1);
    ASSERT_TRUE(rig.controller.addSoundFile(QStringLiteral("/sounds/b.wav"), halfLoudWav(0.5), 0.5));
    settle();
    EXPECT_EQ(sound.outputsMade(), 1) << "one output plays every clip";
}

// Owner, 2026-12-20: without the external FFmpeg a clip neither plays nor shows a waveform, and nothing of it is decoded inside
// Doodlebold. As a file with clips opened on a machine without FFmpeg: the clip shows on its track without a waveform, Play plays
// the animation silently, no dialog asks for FFmpeg, and no sound output is opened (Qt Multimedia is never started).
TEST_F(TimelineUiTest, NoFfmpegMeansSilentClips) {
    int asked = 0;   // FFmpeg looked for
    int prompts = 0; // of those, with its dialog
    TimelinePanel panel;
    panel.resize(test::px(900), test::px(360));
    FakeSoundOutputs outputs;
    ScriptedAnimation controller{&panel,
                                 [&](bool ask) {
                                     ++asked;
                                     prompts += ask ? 1 : 0;
                                     return std::optional<FfmpegTools>();
                                 },
                                 nullptr};
    controller.soundPlayback().setOutputMaker(outputs.maker());
    Document doc{QSize(64, 48), Qt::white};
    controller.setDocument(&doc);
    controller.setTimelineShown(true);
    ASSERT_TRUE(doc.newFrame());
    ASSERT_TRUE(controller.addSoundFile(QStringLiteral("/sounds/a.wav"), halfLoudWav(1.0), 1.0));
    panel.show();
    settle();
    controller.waitForPeaks();
    const SoundClip clip = doc.animation().sounds.front();
    EXPECT_FALSE(controller.soundPeaks(clip)) << "no waveform";
    EXPECT_FALSE(panel.strip()->soundRect(clip.id).isEmpty()) << "the clip still shows";
    (void)panel.strip()->grab();
    controller.togglePlay();
    ASSERT_TRUE(controller.isPlaying()) << "the animation plays";
    EXPECT_EQ(controller.playingSounds().size(), 1u);
    settle();
    controller.stop();
    EXPECT_GT(asked, 0);
    EXPECT_EQ(prompts, 0) << "nothing asks for FFmpeg";
    EXPECT_EQ(controller.soundPlayback().outputsMade(), 0) << "no sound output opened";
    EXPECT_FALSE(outputs.playing);
}

// A clip still decoding at Play comes in once decoded, where the animation is by then, not from the clip's start.
TEST_F(TimelineUiTest, ALateSoundKeepsItsPlace) {
    // A second whose frame f holds f / kStep on both sides, so a sample says when in the clip it is from.
    constexpr int kStep = 10;
    QByteArray samples;
    for (int f = 0; f < DecodedSound::kRate; ++f)
        for (int c = 0; c < DecodedSound::kChannels; ++c) {
            const auto v = static_cast<qint16>(f / kStep);
            samples.append(reinterpret_cast<const char*>(&v), sizeof v);
        }
    const auto decoded = DecodedSound::fromSamples(samples);
    bool ready = false;
    FakeSoundOutputs outputs;
    SoundPlayback playback([&](const SoundClip&) { return ready ? decoded : nullptr; });
    playback.setOutputMaker(outputs.maker());
    SoundClip clip;
    clip.id = 1;
    clip.data = std::make_shared<const QByteArray>("decoding");
    clip.seconds = 1.0;
    playback.play({clip}, {1.0}, 12.0, 0);
    EXPECT_FALSE(outputs.playing) << "nothing to play yet";
    constexpr int kDecodingMs = 200;
    QElapsedTimer waited;
    waited.start();
    QThread::msleep(kDecodingMs);
    ready = true;
    playback.soundsReady();
    ASSERT_TRUE(outputs.playing);
    qint16 first[DecodedSound::kChannels] = {};
    ASSERT_EQ(outputs.playing->read(reinterpret_cast<char*>(first), sizeof first), qint64(sizeof first));
    const double into = double(first[0]) * kStep / DecodedSound::kRate;  // s into the clip
    EXPECT_GE(into, kDecodingMs / 1000.0 - 0.01);
    EXPECT_LE(into, double(waited.elapsed()) / 1000.0 + 0.01);
}

// Feedback: "When using the timeline and switching frames, doodlebold should remember what layer i was using when i switch
// back. It always resets to the first layer."
TEST_F(TimelineUiTest, FramesRememberTheirLayer) {
    showTimeline();
    ASSERT_TRUE(doc->addLayer());
    ASSERT_TRUE(doc->addLayer());
    frames(3);
    auto* tree = window->findChild<QTreeView*>(QStringLiteral("layerTree"));
    ASSERT_TRUE(tree);
    auto* model = static_cast<LayerTreeModel*>(tree->model());
    const auto pickRow = [&](int row) {
        const QModelIndex index = model->index(row, 0);
        click(tree->viewport(), tree->visualRect(index).center());
        settle();
        return model->layerAt(index);
    };
    // Frame 0: the middle layer; frame 1: the bottom one.
    click(strip(), strip()->cellRect(0).center());
    settle();
    const LayerId middle0 = pickRow(1);
    ASSERT_EQ(doc->currentLayerId(), middle0);
    click(strip(), strip()->cellRect(1).center());
    settle();
    const LayerId bottom1 = pickRow(model->rowCount() - 1);
    ASSERT_EQ(doc->currentLayerId(), bottom1);
    click(strip(), strip()->cellRect(2).center());
    settle();
    const auto selectedRows = [&] {
        std::vector<LayerId> out;
        for (const QModelIndex& row : tree->selectionModel()->selectedRows())
            out.push_back(model->layerAt(row));
        return out;
    };
    click(strip(), strip()->cellRect(0).center());
    settle();
    EXPECT_EQ(doc->currentLayerId(), middle0);
    EXPECT_EQ(selectedRows(), std::vector<LayerId>{middle0});
    EXPECT_EQ(model->layerAt(tree->currentIndex()), middle0);
    use(panel(), "timelineNext");
    settle();
    EXPECT_EQ(doc->currentFrame(), 1);
    EXPECT_EQ(doc->currentLayerId(), bottom1);
    EXPECT_EQ(selectedRows(), std::vector<LayerId>{bottom1});
    // With the layers list holding the keyboard, as after a click on it, and the frame keys.
    window->activateWindow();
    tree->setFocus();
    settle();
    command("animation.previousFrame")->trigger();
    settle();
    EXPECT_EQ(doc->currentFrame(), 0);
    EXPECT_EQ(doc->currentLayerId(), middle0);
    command("animation.nextFrame")->trigger();
    settle();
    EXPECT_EQ(doc->currentLayerId(), bottom1);
    // A layer picked on the canvas's own (not through the list) is remembered too.
    window->tabs()->currentCanvas()->setFocus();
    command("animation.previousFrame")->trigger();
    settle();
    EXPECT_EQ(doc->currentLayerId(), middle0);
}

// The same with two tracks: the lower track's frame never leaves the stack while the upper track's layer is used, and coming
// back to it brings back its layer, not its top one. And a new frame starts on the layer that was in use.
TEST_F(TimelineUiTest, EachTrackRemembersItsLayer) {
    showTimeline();
    ASSERT_TRUE(doc->addLayer());
    frames(2);
    auto* tree = window->findChild<QTreeView*>(QStringLiteral("layerTree"));
    auto* model = static_cast<LayerTreeModel*>(tree->model());
    const auto pickLayer = [&](LayerId id) {
        click(tree->viewport(), tree->visualRect(model->indexOf(id)).center());
        settle();
    };
    click(strip(), strip()->cellRect(0, 0).center());
    settle();
    const AnimationTrack& lower = doc->animation().tracks[0];
    ASSERT_EQ(lower.layers.size(), 2u);
    const LayerId lowerBottom = lower.layers.front();
    pickLayer(lowerBottom);
    ASSERT_EQ(doc->currentLayerId(), lowerBottom);
    use(panel(), "timelineAddTrackButton");
    settle();
    ASSERT_EQ(doc->currentTrack(), 1);
    pickLayer(doc->animation().tracks[1].layers.front());
    click(strip(), strip()->cellRect(0, 0).center());
    settle();
    EXPECT_EQ(doc->currentTrack(), 0);
    EXPECT_EQ(doc->currentLayerId(), lowerBottom);
    // + Frame from here: the new frame's copy of the bottom layer is the current one.
    use(panel(), "timelineNewFrame");
    settle();
    const AnimationTrack& after = doc->animation().tracks[0];
    EXPECT_EQ(doc->currentLayerId(), after.layers.front());
}

// The own steps: Layer 2 picked in the layers list, painted on with the pen, another frame painted, and back.
TEST_F(TimelineUiTest, PickedLayerStaysPicked) {
    showTimeline();
    ASSERT_TRUE(doc->addLayer());
    ASSERT_TRUE(doc->addLayer());  // Layer 1, 2 and 3, Layer 3 current
    use(panel(), "timelineNewFrame");
    use(panel(), "timelineNewFrame");
    settle();
    auto* tree = window->findChild<QTreeView*>(QStringLiteral("layerTree"));
    auto* model = static_cast<LayerTreeModel*>(tree->model());
    CanvasView* canvas = window->tabs()->currentCanvas();
    const auto stroke = [&] {
        const QPointF from(canvas->width() / 2.0 - 30, canvas->height() / 2.0 - 15);
        const auto pen = [&](QEvent::Type type, QPointF at) {
            QTabletEvent e(type, QPointingDevice::primaryPointingDevice(), at, canvas->mapToGlobal(at), 0.6, 0, 0, 0, 0, 0, Qt::NoModifier,
                           Qt::LeftButton, type == QEvent::TabletRelease ? Qt::NoButton : Qt::LeftButton);
            QCoreApplication::sendEvent(canvas, &e);
        };
        pen(QEvent::TabletPress, from);
        for (int i = 1; i <= 10; ++i)
            pen(QEvent::TabletMove, from + QPointF(i * 6, i * 3));
        pen(QEvent::TabletRelease, from + QPointF(60, 30));
        ASSERT_TRUE(waitFor([&] { return !canvas->isPainting(); }, 10000));
        settle();
    };
    const auto layerNamed = [&](const QString& name) {
        for (int row = 0; row < model->rowCount(); ++row)
            if (doc->layer(model->layerAt(model->index(row, 0)))->props.name == name)
                return model->layerAt(model->index(row, 0));
        return kNoLayer;
    };
    const auto selectedName = [&] {
        const LayerNode* n = doc->layer(model->layerAt(tree->currentIndex()));
        const auto rows = tree->selectionModel()->selectedRows();
        return n && rows.size() == 1 && rows.front() == tree->currentIndex() ? n->props.name : QStringLiteral("(none)");
    };
    click(strip(), strip()->cellRect(0).center());
    settle();
    const LayerId layer2 = layerNamed(QStringLiteral("Layer2"));
    ASSERT_NE(layer2, kNoLayer);
    click(tree->viewport(), tree->visualRect(model->indexOf(layer2)).center());
    settle();
    ASSERT_EQ(doc->currentLayerId(), layer2);
    stroke();
    EXPECT_EQ(selectedName(), QStringLiteral("Layer2"));
    click(strip(), strip()->cellRect(1).center());
    settle();
    stroke();
    click(strip(), strip()->cellRect(0).center());
    settle();
    EXPECT_EQ(doc->currentLayerId(), layer2);
    EXPECT_EQ(selectedName(), QStringLiteral("Layer2"));
    // The ruler and the title bar's frame buttons too.
    click(panel()->ruler(), QPoint(panel()->ruler()->xOfBeat(1) + 2, 10));
    settle();
    click(panel()->ruler(), QPoint(panel()->ruler()->xOfBeat(0) + 2, 10));
    settle();
    EXPECT_EQ(selectedName(), QStringLiteral("Layer2"));
    // A new frame made from here has one layer of its own, chosen in the list.
    use(panel(), "timelineNewFrame");
    settle();
    EXPECT_EQ(doc->currentFrame(), 1);
    const AnimationTrack& t = doc->animation().tracks[0];
    ASSERT_EQ(t.layers.size(), 1u);
    EXPECT_EQ(doc->currentLayerId(), t.layers[0]);
    EXPECT_EQ(model->layerAt(tree->currentIndex()), t.layers[0]);
}

// The redesigned layout: the top bar's Timeline menu, undo and redo,
// the Frame menu (Delete at its foot), Play with its menu; the speed, Export, + Add and ⋯ on the right; the bottom bar's
// transport on the left, the play range, and the zoom and maximise on the right. No Remove Video button.
TEST_F(TimelineUiTest, TheBarsFollowTheMock) {
    showTimeline();
    TimelinePanel* p = panel();
    const auto x = [&](const char* name) {
        QAbstractButton* b = p->button(QString::fromLatin1(name));
        return b ? b->mapTo(p, QPoint(0, 0)).x() : -1;
    };
    const auto y = [&](const char* name) { return p->button(QString::fromLatin1(name))->mapTo(p, QPoint(0, 0)).y(); };
    const std::vector<const char*> top = {"timelineMenu", "timelineUndo",   "timelineRedo",    "timelineFrameMenu",
                                          "timelinePlay", "timelineExport", "timelineAddMenu", "timelineMore"};
    for (std::size_t i = 1; i < top.size(); ++i)
        EXPECT_LT(x(top[i - 1]), x(top[i])) << top[i];
    const std::vector<const char*> bottom = {"timelineFirst", "timelinePrevious", "timelinePlayBottom", "timelineNext",
                                             "timelineLast",  "timelineZoomOut",  "timelineZoomIn",     "timelineMaximize"};
    for (std::size_t i = 1; i < bottom.size(); ++i)
        EXPECT_LT(x(bottom[i - 1]), x(bottom[i])) << bottom[i];
    EXPECT_GT(y("timelineFirst"), y("timelineMenu") + strip()->height() / 2);
    // The menus hold the rest: the Frame menu ends in Delete, after a separator; Play's holds Loop and Play's speed.
    const auto menuOf = [&](const char* name) { return qobject_cast<QToolButton*>(p->button(QString::fromLatin1(name)))->menu(); };
    const QList<QAction*> frame = menuOf("timelineFrameMenu")->actions();
    ASSERT_GE(frame.size(), 5);
    EXPECT_EQ(frame.back()->objectName(), QStringLiteral("timelineDelete"));
    EXPECT_TRUE(frame[frame.size() - 2]->isSeparator());
    EXPECT_TRUE(menuOf("timelinePlay")->actions().contains(p->action(QStringLiteral("timelineLoop"))));
    EXPECT_FALSE(p->action(QStringLiteral("timelineSettings"))) << "Timeline Settings is gone (decided 2026-12-15)";
    EXPECT_FALSE(p->button(QStringLiteral("timelineSpeed"))) << "the 1.0x button is gone";
    for (const char* name : {"timelineAddSound", "timelineAddVideo"})
        EXPECT_TRUE(menuOf("timelineAddMenu")->actions().contains(p->action(QString::fromLatin1(name)))) << name;
    EXPECT_FALSE(p->action(QStringLiteral("timelineAddTrack")));  // + Add Track under the rows only
    EXPECT_TRUE(p->button(QStringLiteral("timelineAddTrackButton")));
    EXPECT_TRUE(menuOf("timelineMore")->actions().contains(p->action(QStringLiteral("timelineOnionSkin"))));
    EXPECT_EQ(p->button(QStringLiteral("timelinePlay"))->property("role").toString(), QStringLiteral("primary"));
    EXPECT_FALSE(p->button(QStringLiteral("timelineRemoveVideo")));
    EXPECT_FALSE(p->action(QStringLiteral("timelineRemoveVideo")));
    // The card's own title gives way to the Timeline menu.
    auto* title = card()->findChild<QLabel*>(QStringLiteral("cardTitle"));
    EXPECT_TRUE(title && !title->isVisible());
    // The panel still fits the tiled half of the screen, every button's text whole.
    window->resize(test::px(1280), test::px(900));
    settle();
    EXPECT_LE(window->width(), test::px(1280));
    for (QAbstractButton* b : p->findChildren<QAbstractButton*>())
        if (b->isVisible() && b->minimumWidth() != b->maximumWidth()) {  // the track bar's icons have their own fixed size
            EXPECT_GE(b->width(), b->sizeHint().width()) << b->objectName().toStdString();
        }
}

// The top bar's undo and redo are the canvas's; the transport's first and last go to the ends; maximise makes the timeline
// as tall as the window allows and gives its height back.
TEST_F(TimelineUiTest, UndoRedoFirstLastAndMaximize) {
    showTimeline();
    frames(4);
    EXPECT_TRUE(panel()->button(QStringLiteral("timelineUndo"))->isEnabled());
    EXPECT_FALSE(panel()->button(QStringLiteral("timelineRedo"))->isEnabled());
    use(panel(), "timelineUndo");
    EXPECT_EQ(doc->frameCount(), 3);
    EXPECT_TRUE(panel()->button(QStringLiteral("timelineRedo"))->isEnabled());
    use(panel(), "timelineRedo");
    EXPECT_EQ(doc->frameCount(), 4);
    use(panel(), "timelineFirst");
    EXPECT_EQ(doc->currentFrame(), 0);
    use(panel(), "timelineLast");
    EXPECT_EQ(doc->currentFrame(), 3);
    const int height = window->tabs()->timelineHeight();
    use(panel(), "timelineMaximize");
    settle();
    EXPECT_GT(window->tabs()->timelineHeight(), height);
    use(panel(), "timelineMaximize");
    settle();
    EXPECT_EQ(window->tabs()->timelineHeight(), height);
}

// The play range: Start and End set the beats Play plays and loops over, and its duration; End at the last beat follows the
// animation as it grows. Play's speed is playback only.
TEST_F(TimelineUiTest, ThePlayRangeAndSpeed) {
    showTimeline();
    frames(6);
    auto* start = panel()->findChild<QSpinBox*>(QStringLiteral("timelineRangeStart"));
    auto* end = panel()->findChild<QSpinBox*>(QStringLiteral("timelineRangeEnd"));
    auto* duration = panel()->findChild<QLabel*>(QStringLiteral("timelineDuration"));
    ASSERT_TRUE(start && end && duration);
    EXPECT_EQ(start->value(), 0);
    EXPECT_EQ(end->value(), 5);
    EXPECT_EQ(end->text(), QStringLiteral("End: 6f"));  // where the 6th beat ends
    EXPECT_EQ(duration->text(), QStringLiteral("Duration: 6f"));  // 6 beats
    start->setValue(2);
    end->setValue(3);
    EXPECT_EQ(doc->animation().playFirst(), 2);
    EXPECT_EQ(doc->animation().playLast(), 3);
    EXPECT_EQ(duration->text(), QStringLiteral("Duration: 2f"));
    ASSERT_TRUE(doc->setPlayback(60, true));
    ASSERT_TRUE(doc->goToFrame(0));
    AnimationController* c = window->animation();
    c->togglePlay();
    ASSERT_TRUE(c->isPlaying());
    std::set<int> seen;
    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < 400) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        seen.insert(doc->beat());
    }
    c->stop();
    EXPECT_EQ(seen, (std::set<int>{2, 3}));  // from the range's start, looping inside it
    end->setValue(5);  // the last beat: follows the animation
    EXPECT_EQ(doc->animation().playEnd, -1);
    frames(8);
    EXPECT_EQ(end->value(), 7);
    // The speed menu: playback only, no undo step.
    const int steps = doc->undoStack()->count();
    use(panel(), "timelineSpeed50");
    EXPECT_EQ(doc->animation().view.speed, 0.5);
    EXPECT_EQ(doc->undoStack()->count(), steps);
}

// The ruler labels beats from 0, as the mock: "0f, 6f, 12f".
TEST_F(TimelineUiTest, TheRulerLabelsBeatsAsTheMock) {
    EXPECT_EQ(TimeRuler::beatLabel(12), QStringLiteral("12f"));
    EXPECT_EQ(TimeRuler::beatLabelStep(test::px(104), 12), 1);
    EXPECT_EQ(TimeRuler::beatLabelStep(test::px(20), 12), 4);
    EXPECT_EQ(TimeRuler::beatLabelStep(test::px(14), 12), 6);
    EXPECT_EQ(TimeRuler::beatLabelStep(test::px(8), 12), 12);
    EXPECT_EQ(TimeRuler::beatLabelStep(test::px(2), 12), 60);  // whole seconds (5) when zoomed right out
}

// Feedback: "Ctrl+mouse wheel on the timeline should zoom in and out. Ctrl+shift+mouse wheel should increase/decrease height
// of the timeline."
TEST_F(TimelineUiTest, CtrlWheelZooms) {
    showTimeline();
    frames(4);
    auto* zoom = panel()->findChild<QSlider*>(QStringLiteral("timelineZoom"));
    auto* height = panel()->findChild<QSlider*>(QStringLiteral("timelineTrackHeight"));
    zoom->setValue(40);
    settle();
    const QPoint over = strip()->cellRect(1).center();
    const int beatUnder = (over.x() - FrameStrip::kMargin) / strip()->beatWidth();
    const int screenX = strip()->mapTo(panel(), over).x();
    wheel(strip(), over, 120, Qt::ControlModifier);
    EXPECT_EQ(strip()->beatWidth(), 50);  // a quarter wider
    EXPECT_EQ(zoom->value(), 50);
    wheel(strip(), strip()->mapFrom(panel(), QPoint(screenX, strip()->mapTo(panel(), over).y())), -120, Qt::ControlModifier);
    EXPECT_EQ(strip()->beatWidth(), 40);
    // The beat under the pointer stays under it.
    const int nowAt = strip()->mapFrom(panel(), QPoint(screenX, 0)).x();
    EXPECT_EQ((nowAt - FrameStrip::kMargin) / strip()->beatWidth(), beatUnder);
    // From over the headers and the ruler too.
    wheel(panel()->ruler(), QPoint(20, 10), 120, Qt::ControlModifier);
    EXPECT_EQ(strip()->beatWidth(), 50);
    const int was = height->value();
    wheel(strip(), over, -120, Qt::ControlModifier | Qt::ShiftModifier);
    EXPECT_EQ(height->value(), was - 10);
    EXPECT_EQ(strip()->laneScale(), was - 10);
    wheel(panel()->headers(), QPoint(20, 20), 120, Qt::ControlModifier | Qt::ShiftModifier);
    EXPECT_EQ(strip()->laneScale(), was);
    EXPECT_EQ(strip()->beatWidth(), 50);  // the height alone
}

// Feedback: "I should be able to adjust the strength of the onion skin." Not an undo step, as the onion skin's switch.
TEST_F(TimelineUiTest, TheOnionSkinsStrengthHasASlider) {
    showTimeline();
    frames(2);
    auto* strength = panel()->findChild<QSlider*>(QStringLiteral("timelineOnionStrength"));
    ASSERT_TRUE(strength);
    EXPECT_EQ(strength->minimum(), TimelineView::kMinOnionOpacity);
    EXPECT_EQ(strength->maximum(), TimelineView::kMaxOnionOpacity);
    EXPECT_EQ(strength->value(), doc->animation().view.onionOpacity);
    const int steps = doc->undoStack()->count();
    strength->setValue(70);
    EXPECT_EQ(doc->animation().view.onionOpacity, 70);
    EXPECT_EQ(doc->undoStack()->count(), steps);
    // The Settings dialog's change shows on the slider.
    TimelineView view = doc->animation().view;
    view.onionOpacity = 15;
    doc->setTimelineView(view);
    EXPECT_EQ(strength->value(), 15);
    use(panel(), "timelineOnionSkin");
    EXPECT_FALSE(strength->isEnabled());  // no onion skin, no strength
}

// The redesign: a track folds to a thin row and opens again, from its chevron or its menu; folded, its frames are
// still clickable.
TEST_F(TimelineUiTest, TracksFoldAndOpen) {
    showTimeline();
    frames(3);
    use(panel(), "timelineAddTrackButton");
    settle();
    TrackHeaders* h = panel()->headers();
    const int open = strip()->slotRect(0).height();
    click(h, h->chevronRect(h->trackRow(0)).center());
    settle();
    EXPECT_TRUE(doc->animation().view.collapsed.count(doc->animation().tracks[0].id));
    EXPECT_TRUE(strip()->collapsed(0));
    EXPECT_EQ(strip()->laneHeight(0), FrameStrip::kCollapsedLaneHeight);
    EXPECT_LT(strip()->slotRect(0).height(), open / 2);
    EXPECT_EQ(h->trackRow(0).height(), strip()->slotRect(0).height());
    EXPECT_EQ(h->trackRow(1).bottom() + 1, h->trackRow(0).top());
    click(strip(), strip()->cellRect(0, 2).center());
    EXPECT_EQ(doc->currentTrack(), 0);
    EXPECT_EQ(doc->currentFrame(), 2);
    click(h, h->chevronRect(h->trackRow(0)).center());
    settle();
    EXPECT_FALSE(strip()->collapsed(0));
    EXPECT_EQ(strip()->slotRect(0).height(), open);
}

// A track's row, as the mock's: its picture's tile, its name, then the lock, the eye and the fold chevron on the right; the
// current one filled with the accent. The bar over the rows acts on the current track.
TEST_F(TimelineUiTest, ATrackRowAndTheTrackBar) {
    ControllerRig rig;
    ASSERT_TRUE(rig.doc.addTrack());
    rig.panel.show();
    settle();
    TrackHeaders* h = rig.panel.headers();
    const QRect row = h->trackRow(0);
    EXPECT_EQ(h->eyeRect(row).top(), h->lockRect(row).top());
    EXPECT_LT(h->thumbRect(row).right(), h->lockRect(row).left());
    EXPECT_LT(h->lockRect(row).right(), h->eyeRect(row).left());
    EXPECT_LT(h->eyeRect(row).right(), h->chevronRect(row).left());
    EXPECT_LE(h->chevronRect(row).right(), row.right());
    EXPECT_TRUE(h->volumeRect(0).isEmpty());  // a frames track has no volume
    const QImage shot = h->grab().toImage();
    const QRgb accent = Theme::color(Theme::Token::Accent).rgb();
    EXPECT_EQ(shot.pixelColor(h->trackRow(1).right() - 2, h->trackRow(1).top() + 2).rgb(), accent);  // the current track
    EXPECT_NE(shot.pixelColor(row.right() - 2, row.top() + 2).rgb(), accent);
    // The bar: lock, hide, duplicate and delete the current track.
    ASSERT_EQ(rig.doc.currentTrack(), 1);
    use(&rig.panel, "timelineTrackLock");
    EXPECT_TRUE(rig.doc.animation().tracks[1].locked);
    use(&rig.panel, "timelineTrackLock");
    EXPECT_FALSE(rig.doc.animation().tracks[1].locked);
    use(&rig.panel, "timelineTrackEye");
    EXPECT_TRUE(rig.doc.animation().tracks[1].hidden);  // a hidden track is no longer the current one
    ASSERT_TRUE(rig.doc.setTrackHidden(1, false));
    (void)rig.doc.goToCell(1, 0);
    ASSERT_EQ(rig.doc.currentTrack(), 1);
    ASSERT_TRUE(rig.doc.renameTrack(1, QStringLiteral("Ball")));
    use(&rig.panel, "timelineTrackDuplicate");
    ASSERT_EQ(rig.doc.animation().trackCount(), 3);
    EXPECT_EQ(rig.doc.animation().tracks[2].name, QStringLiteral("Ball copy"));
    EXPECT_EQ(rig.doc.currentTrack(), 2);
    use(&rig.panel, "timelineTrackDelete");
    EXPECT_EQ(rig.doc.animation().trackCount(), 2);
    // + Add Track under the rows.
    use(&rig.panel, "timelineAddTrackButton");
    EXPECT_EQ(rig.doc.animation().trackCount(), 3);
}

// The redesign: a sound track's row has a speaker that mutes it and its volume, one undo step a drag.
TEST_F(TimelineUiTest, ASoundTrackHasMuteAndVolume) {
    ControllerRig rig;
    rig.panel.resize(test::px(1000), test::px(420));
    ASSERT_TRUE(rig.controller.addSoundFile(QStringLiteral("/sounds/a.wav"), QByteArray("RIFF"), 1.0));
    rig.panel.show();
    settle();
    const Animation& a = rig.doc.animation();
    const int sound = a.indexOfTrack(a.sounds.front().track);
    TrackHeaders* h = rig.panel.headers();
    const QRect volume = h->volumeRect(sound);
    ASSERT_FALSE(volume.isEmpty());
    const int steps = rig.doc.undoStack()->count();
    press(h, QPoint(volume.right() - 2, volume.center().y()));
    move(h, QPoint(volume.left() + volume.width() / 2, volume.center().y()));
    release(h, QPoint(volume.left() + volume.width() / 2, volume.center().y()));
    EXPECT_NEAR(rig.doc.animation().tracks[static_cast<std::size_t>(sound)].volume, 50, 3);
    EXPECT_EQ(rig.doc.undoStack()->count(), steps + 1);
    EXPECT_NEAR(rig.doc.animation().gainOf(rig.doc.animation().sounds.front()), 0.5, 0.03);
    click(h, h->eyeRect(h->trackRow(sound)).center());
    EXPECT_TRUE(rig.doc.animation().tracks[static_cast<std::size_t>(sound)].hidden);
    EXPECT_FALSE(rig.doc.animation().heard(rig.doc.animation().sounds.front()));
    // Short rows keep the volume, beside the name.
    rig.panel.findChild<QSlider*>(QStringLiteral("timelineTrackHeight"))->setValue(FrameStrip::kMinLaneScale);
    settle();
    const QRect inline_ = h->volumeRect(sound);
    EXPECT_FALSE(inline_.isEmpty());
    EXPECT_TRUE(h->trackRow(sound).contains(inline_));
    EXPECT_LT(inline_.right(), h->eyeRect(h->trackRow(sound)).left());
}

// A drawn track's opacity is in its right-click menu, as a ValueBar: a drag on it is one undo step, and the canvas shows the
// track faded. A sound track's menu has none.
TEST_F(TimelineUiTest, ADrawnTracksMenuSetsItsOpacity) {
    ControllerRig rig;
    rig.panel.resize(test::px(1000), test::px(420));
    ASSERT_TRUE(rig.doc.addTrack());
    ASSERT_TRUE(rig.controller.addSoundFile(QStringLiteral("/sounds/a.wav"), QByteArray("RIFF"), 1.0));
    rig.panel.show();
    settle();
    const Animation& a = rig.doc.animation();
    const int sound = a.indexOfTrack(a.sounds.front().track);
    const int drawn = a.trackCount() - 1;
    TrackHeaders* h = rig.panel.headers();
    // Opens the track's menu and hands its opacity bar (or nullptr) to `use` while it is open.
    const auto withMenu = [&](int track, const std::function<void(ValueBar*)>& use) {
        bool ran = false;
        QTimer::singleShot(0, [&] {
            auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            ASSERT_TRUE(menu);
            use(menu->findChild<ValueBar*>(QStringLiteral("trackOpacityBar")));
            ran = true;
            menu->close();
        });
        const QPoint at = h->trackRow(track).center();
        QContextMenuEvent e(QContextMenuEvent::Mouse, at, h->mapToGlobal(at));
        QCoreApplication::sendEvent(h, &e);
        EXPECT_TRUE(ran);
    };
    withMenu(sound, [](ValueBar* bar) { EXPECT_FALSE(bar); });
    const int steps = rig.doc.undoStack()->count();
    withMenu(drawn, [&](ValueBar* bar) {
        ASSERT_TRUE(bar);
        EXPECT_EQ(bar->value(), AnimationTrack::kFullOpacity);
        const int y = bar->height() / 2;
        mouse(bar, QEvent::MouseButtonPress, QPoint(bar->width() - 2, y));
        mouse(bar, QEvent::MouseMove, QPoint(bar->width() * 3 / 4, y));
        mouse(bar, QEvent::MouseMove, QPoint(bar->width() / 2, y));
        mouse(bar, QEvent::MouseButtonRelease, QPoint(bar->width() / 2, y));
    });
    const int opacity = rig.doc.animation().tracks[static_cast<std::size_t>(drawn)].opacity;
    EXPECT_LT(opacity, AnimationTrack::kFullOpacity);
    EXPECT_GT(opacity, 0);
    EXPECT_EQ(rig.doc.undoStack()->count(), steps + 1);
    EXPECT_TRUE(rig.doc.hasUnderlay());  // the canvas composites the track in a folder at its opacity
    withMenu(drawn, [&](ValueBar* bar) {
        ASSERT_TRUE(bar);
        EXPECT_EQ(bar->value(), opacity);  // the menu opens on the track's opacity
    });
}

// The owner's report: Track 2 has three frames, Tracks 1 and 3 one each of one beat. At beat 3 the canvas holds Track 2 alone;
// a click on Track 3's header, ended there, chooses its frame and moves the playhead back to it.
TEST_F(TimelineUiTest, EndedTracksHide) {
    ControllerRig rig;
    rig.panel.resize(test::px(1000), test::px(420));
    ASSERT_TRUE(rig.doc.fillLayer(rig.doc.currentLayerId(), Qt::red));  // Track 1
    ASSERT_TRUE(rig.doc.addTrack());  // Track 2: three empty frames
    ASSERT_TRUE(rig.doc.newFrame());
    ASSERT_TRUE(rig.doc.newFrame());
    ASSERT_TRUE(rig.doc.addTrack());  // Track 3
    ASSERT_TRUE(rig.doc.fillLayer(rig.doc.currentLayerId(), Qt::blue));
    rig.panel.show();
    settle();
    ASSERT_TRUE(rig.doc.goToCell(1, 2));
    ASSERT_EQ(rig.doc.beat(), 2);
    EXPECT_EQ(rig.doc.displayImage().pixelColor(10, 10), QColor(Qt::white));  // neither Track 1's red nor Track 3's blue
    EXPECT_EQ(rig.doc.layers().root().children.size(), 1u);  // Track 2's layer alone
    TrackHeaders* h = rig.panel.headers();
    click(h, h->trackRow(2).center());
    EXPECT_EQ(rig.doc.currentTrack(), 2);
    EXPECT_EQ(rig.doc.beat(), 0);
    EXPECT_EQ(rig.doc.displayImage().pixelColor(10, 10), QColor(Qt::blue));
}

// The frame store let go of last on another thread (a frame forgetting itself on a reading or packing thread as every other owner
// lets go) ends on the main thread, where it lives: a QObject can't be deleted off its own thread while that thread may deliver
// its signals. Before, it ended on that thread, and on its own one joined itself ("Resource deadlock avoided").
TEST_F(TimelineUiTest, StoreEndsOnMainThread) {
    QTemporaryDir dir;
    std::shared_ptr<FrameStore> store = FrameStore::make(dir.path());
    std::thread::id endedOn;
    bool ended = false;
    QObject::connect(store.get(), &QObject::destroyed, [&] {
        endedOn = std::this_thread::get_id();
        ended = true;
    });
    std::thread elsewhere([s = std::move(store)]() mutable { s.reset(); });
    elsewhere.join();
    EXPECT_FALSE(ended);  // not on that thread
    EXPECT_TRUE(waitFor([&] { return ended; }, 2000));
    EXPECT_EQ(endedOn, std::this_thread::get_id());
}

// The redesign: moves snap to frames, the sound clips' edges and the playhead. Zoomed out, a clip dragged near a
// frame's start lands on it; a trimmed end snaps at any zoom.
TEST_F(TimelineUiTest, ClipsAndHoldsSnap) {
    ControllerRig rig;
    rig.panel.resize(test::px(1000), test::px(420));
    rig.panel.show();
    for (int i = 0; i < 3; ++i)
        ASSERT_TRUE(rig.doc.newFrame());
    ASSERT_TRUE(rig.doc.changeHold({0}, +4));  // frames start at beats 0, 5, 6, 7
    (void)rig.doc.goToBeat(7);
    settle();
    FrameStrip* s = rig.panel.strip();
    s->setBeatWidth(FrameStrip::kMinBeatWidth);
    settle();
    EXPECT_EQ(s->snapBeat(4), 5);   // a beat (8 px) from a frame's start: snaps onto it
    EXPECT_EQ(s->snapBeat(2), 2);   // nothing within 10 px
    EXPECT_EQ(s->snapBeat(1), 0);
    EXPECT_FALSE(s->snapTarget(2.5));
    EXPECT_EQ(s->snapTarget(6.9), 7);
    // A clip on its own track, dragged from beat 9 to near beat 4: it lands on 5.
    ASSERT_TRUE(rig.controller.addSoundFile(QStringLiteral("/sounds/a.wav"), QByteArray("RIFF"), 2.0));
    const int id = rig.doc.animation().sounds.front().id;
    ASSERT_TRUE(rig.doc.moveSound(id, 12, rig.doc.animation().sounds.front().track));
    settle();
    EXPECT_EQ(s->snapBeat(11), 12);  // the clip's own start counts for others
    EXPECT_EQ(s->snapBeat(11, {id}), 11);  // but not for itself
    const QRect r = s->soundRect(id);
    const QPoint grab(r.left() + r.width() / 2, r.center().y());
    press(s, grab);
    move(s, grab + QPoint(-4 * s->beatWidth(), 0));
    move(s, grab + QPoint(-8 * s->beatWidth(), 0));
    release(s, grab + QPoint(-8 * s->beatWidth(), 0));
    EXPECT_EQ(rig.doc.animation().sounds.front().startBeat, 5);  // 4 asked, 5 a frame's start
    // A frame's hold snaps without its own track's frames, which move with it: beat 6 is a frame's start, but left out it
    // goes to the playhead (7) or the clip's start (5).
    EXPECT_EQ(s->snapBeat(6), 6);
    EXPECT_NE(s->snapBeat(6, {}, rig.doc.currentTrack()), 6);
}

// The redesign: larger thumbnails, stronger outlines, and a playhead line with one track too, under its chip.
TEST_F(TimelineUiTest, ThePlayheadShowsWithOneTrack) {
    showTimeline();
    frames(3);
    ASSERT_TRUE(doc->goToFrame(1));
    strip()->setBeatWidth(FrameStrip::kMaxBeatWidth);
    settle();
    EXPECT_EQ(strip()->cellHeight(), FrameStrip::kCellHeight * strip()->laneScale() / 100);
    const QImage shot = strip()->grab().toImage();
    const QColor accent = Theme::color(Theme::Token::AccentHover);
    // The playhead's line runs above the cells, from the top.
    const int x = strip()->xOfBeat(doc->beat());
    EXPECT_EQ(shot.pixelColor(x, 2).rgb(), accent.rgb());
    // The ruler's chip over the playhead.
    const QImage ruler = panel()->ruler()->grab().toImage();
    EXPECT_EQ(ruler.pixelColor(panel()->ruler()->xOfBeat(doc->beat()) + 1, 3).rgb(), accent.rgb());  // above its number
}

// The redesigned timeline, to look at: empty, with frames, with a sound, folded and open, and the onion skins at
// three strengths (DOODLEBOLD_SCREENSHOT_DIR).
TEST_F(TimelineUiTest, ScreenshotsOfTheRedesignedTimeline) {
    window->resize(test::px(1280), test::px(900));  // the tiled half of the screen
    showTimeline();
    window->tabs()->setTimelineHeight(330);
    waitFor([] { return false; }, 300);
    EXPECT_TRUE(test::saveScreenshot(card()->grab(), QStringLiteral("redesign_1_empty")));

    const LayerId sky = doc->currentLayerId();
    ASSERT_TRUE(doc->fillLayer(sky, QColor(208, 226, 246)));
    ASSERT_TRUE(doc->addLayer());
    for (int i = 0; i < 10; ++i) {
        if (i > 0) {
            ASSERT_TRUE(doc->newFrame());
        }
        auto target = doc->paintTarget(doc->currentLayerId());
        ASSERT_TRUE(target);
        const QRect ball(160 + i * 110, 200 + (i % 3) * 70, 150, 110);
        target.value()->fill(ball, QColor(232, 86, 72));
        doc->notifyPixelsChanged(doc->currentLayerId(), ball);
    }
    ASSERT_TRUE(doc->changeHold({2}, +1));
    ASSERT_TRUE(doc->goToFrame(3));
    TimelineView view = doc->animation().view;
    view.onionSkin = false;
    doc->setTimelineView(view);
    waitFor([] { return false; }, 500);  // the thumbnails fill in
    EXPECT_TRUE(test::saveScreenshot(card()->grab(), QStringLiteral("redesign_2_frames")));

    // A second drawn track and a sound with its waveform.
    ASSERT_TRUE(doc->addTrack());
    ASSERT_TRUE(doc->renameTrack(1, QStringLiteral("Grass")));
    ASSERT_TRUE(doc->fillLayer(doc->currentLayerId(), QColor(60, 160, 90, 120)));
    ASSERT_TRUE(doc->changeHold({0}, +3));
    if (test::systemFfmpeg()) {
        ASSERT_TRUE(doc->goToBeat(1));
        ASSERT_TRUE(window->animation()->addSoundFile(QStringLiteral("/sounds/step.wav"), halfLoudWav(0.8), 0.8));
        settle();
        const SoundClip& clip = doc->animation().sounds.front();
        const int sound = doc->animation().indexOfTrack(clip.track);
        (void)window->animation()->soundPeaks(clip);
        window->animation()->waitForPeaks();
        ASSERT_TRUE(doc->setTrackVolume(sound, 70));
    }
    const auto& tracks = doc->animation().tracks;
    const int drawn = static_cast<int>(std::ranges::find_if(tracks, [](const AnimationTrack& t) { return t.isDrawn(); }) -
                                       tracks.begin());  // the first, the balls'
    ASSERT_TRUE(doc->goToCell(drawn, 4));
    window->tabs()->setTimelineHeight(560);  // room for the three tracks
    waitFor([] { return false; }, 500);
    EXPECT_TRUE(test::saveScreenshot(card()->grab(), QStringLiteral("redesign_3_audio_expanded")));
    // Beside the mock: the 1280 px window, and the narrowest the window goes.
    EXPECT_TRUE(test::saveScreenshot(card()->grab(), QStringLiteral("mock_compare_1280")));
    window->resize(test::px(1), test::px(900));
    settle();
    waitFor([] { return false; }, 300);
    EXPECT_TRUE(test::saveScreenshot(window->grab(), QStringLiteral("mock_compare_narrowest_window")));
    EXPECT_TRUE(test::saveScreenshot(card()->grab(), QStringLiteral("mock_compare_narrowest")));
    window->resize(test::px(1280), test::px(900));
    settle();
    // Every track folded, then the drawn ones open again.
    view = doc->animation().view;
    for (const AnimationTrack& t : doc->animation().tracks)
        view.collapsed.insert(t.id);
    doc->setTimelineView(view);
    waitFor([] { return false; }, 200);
    EXPECT_TRUE(test::saveScreenshot(card()->grab(), QStringLiteral("redesign_4_collapsed")));
    view.collapsed.clear();
    doc->setTimelineView(view);
    window->tabs()->setTimelineHeight(330);
    // Zoomed out a little, and the tracks shorter (Ctrl+wheel and Ctrl+Shift+wheel).
    panel()->findChild<QSlider*>(QStringLiteral("timelineZoom"))->setValue(40);
    panel()->findChild<QSlider*>(QStringLiteral("timelineTrackHeight"))->setValue(60);
    waitFor([] { return false; }, 300);
    EXPECT_TRUE(test::saveScreenshot(card()->grab(), QStringLiteral("redesign_5_zoomed_shorter")));

    // The onion skins at three strengths: the window, canvas and timeline.
    panel()->findChild<QSlider*>(QStringLiteral("timelineTrackHeight"))->setValue(100);
    view = doc->animation().view;
    view.onionSkin = true;
    view.onionBefore = 2;
    view.onionAfter = 2;
    doc->setTimelineView(view);
    for (int t = 0; t < doc->animation().trackCount(); ++t)
        if (doc->animation().tracks[static_cast<std::size_t>(t)].name == QStringLiteral("Grass")) {
            ASSERT_TRUE(doc->setTrackHidden(t, true));  // the balls alone
        }
    (void)doc->goToCell(drawn, 4);  // there already, unless hiding Grass moved the current track
    window->tabs()->currentCanvas()->resetView();
    for (int strength : {10, 40, 80}) {
        panel()->findChild<QSlider*>(QStringLiteral("timelineOnionStrength"))->setValue(strength);
        waitFor([] { return false; }, 300);
        EXPECT_TRUE(test::saveScreenshot(window->grab(), QStringLiteral("redesign_onion_%1").arg(strength)));
    }
}

// The list after trying the timeline build ("Remove keyframes … Keep the UI changes, save for …").

// 1, 2: no tweens, no Auto Key or Keyframe; 3: the tracks' Height, in the bottom bar as master had it until 2026-12-15, now a
// row of the ⋯ menu as Strength is, so the bottom bar with the Rate field fits one row in a 1280 px window.
TEST_F(TimelineUiTest, NoTweensAndTheHeightIsInTheMoreMenu) {
    window->resize(test::px(1280), test::px(900));
    showTimeline();
    for (const char* name : {"timelineAutoKey", "timelineKeyframe", "timelineShowTweens", "timelineCurveX"}) {
        EXPECT_FALSE(panel()->button(QString::fromLatin1(name))) << name;
        EXPECT_FALSE(panel()->action(QString::fromLatin1(name))) << name;
    }
    auto* height = panel()->findChild<QSlider*>(QStringLiteral("timelineTrackHeight"));
    ASSERT_TRUE(height);
    QMenu* more = qobject_cast<QToolButton*>(panel()->button(QStringLiteral("timelineMore")))->menu();
    auto* row = qobject_cast<QWidgetAction*>(panel()->action(QStringLiteral("timelineHeightRow")));
    ASSERT_TRUE(row);
    EXPECT_TRUE(more->actions().contains(row));
    EXPECT_TRUE(row->defaultWidget()->isAncestorOf(height));
    auto* label = row->defaultWidget()->findChild<QLabel*>();
    ASSERT_TRUE(label);
    EXPECT_EQ(label->text(), QStringLiteral("Height"));
    // One row: the bottom bar's halves side by side.
    settle();
    QWidget* left = panel()->findChild<QWidget*>(QStringLiteral("timelineBottomLeft"));
    QWidget* right = panel()->findChild<QWidget*>(QStringLiteral("timelineBottomRight"));
    EXPECT_EQ(left->mapTo(panel(), QPoint(0, 0)).y(), right->mapTo(panel(), QPoint(0, 0)).y());
    EXPECT_GT(right->mapTo(panel(), QPoint(0, 0)).x(), left->mapTo(panel(), QPoint(0, 0)).x());
    height->setValue(FrameStrip::kMinLaneScale);
    EXPECT_EQ(strip()->laneScale(), FrameStrip::kMinLaneScale);
}

// 4: frames or time on the ruler, the frames' labels and the play range; ⋯ ▸ Show Time switches, and the choice is kept in the
// settings. A click on the Duration doesn't: it is a plain label.
TEST_F(TimelineUiTest, FramesOrTime) {
    showTimeline();
    frames(6);
    auto* duration = panel()->findChild<QLabel*>(QStringLiteral("timelineDuration"));
    auto* start = panel()->findChild<QSpinBox*>(QStringLiteral("timelineRangeStart"));
    ASSERT_TRUE(duration && start);
    EXPECT_FALSE(panel()->button(QStringLiteral("timelineDuration")));
    EXPECT_FALSE(panel()->showsTime());
    EXPECT_EQ(duration->text(), QStringLiteral("Duration: 6f"));
    start->setValue(3);
    EXPECT_EQ(start->text(), QStringLiteral("Start: 3f"));
    click(duration, duration->rect().center());
    EXPECT_FALSE(panel()->showsTime());
    use(panel(), "timelineShowTime");
    EXPECT_TRUE(panel()->showsTime());
    EXPECT_EQ(duration->text(), QStringLiteral("Duration: 0.25s"));  // 3 beats at 12 fps
    EXPECT_EQ(start->text(), QStringLiteral("Start: 0.25s"));
    EXPECT_EQ(TimeRuler::beatLabel(6, 12.0, true), QStringLiteral("0.50s"));
    EXPECT_TRUE(panel()->action(QStringLiteral("timelineShowTime"))->isChecked());
    // Kept: a new timeline starts so.
    TimelinePanel another;
    EXPECT_TRUE(another.showsTime());
    use(panel(), "timelineShowTime");
    EXPECT_FALSE(panel()->showsTime());
    EXPECT_EQ(start->text(), QStringLiteral("Start: 3f"));
}

// Feedback: End read 1.00s for a range that plays 1.04s. End shows where playback ends, the end of its last frame, so End − Start
// is the Duration in frames and in time; its value stays the last beat, and its steps a frame.
TEST_F(TimelineUiTest, EndMatchesDuration) {
    showTimeline();
    auto* start = panel()->findChild<QSpinBox*>(QStringLiteral("timelineRangeStart"));
    auto* end = panel()->findChild<QSpinBox*>(QStringLiteral("timelineRangeEnd"));
    auto* duration = panel()->findChild<QLabel*>(QStringLiteral("timelineDuration"));
    ASSERT_TRUE(start && end && duration);
    const auto shown = [](const QSpinBox* field, const QString& prefix) { return field->text().mid(prefix.size()); };
    struct Case {
        double fps;
        int beats, first, last;  // the range, in beats from 0, both played
        const char *startFrames, *endFrames, *startTime, *endTime, *durationTime;
    };
    for (const Case& c :
         {Case{24.0, 30, 0, 24, "0f", "25f", "0.00s", "1.04s", "1.04s"}, Case{12.0, 30, 3, 14, "3f", "15f", "0.25s", "1.25s", "1.00s"},
          Case{30.0, 40, 10, 39, "10f", "40f", "0.33s", "1.33s", "1.00s"}}) {
        ASSERT_TRUE(doc->setPlayback(c.fps, true));
        frames(c.beats);
        ASSERT_TRUE(doc->setPlayRange(c.first, c.last));
        panel()->setShowTime(false);
        EXPECT_EQ(start->value(), c.first);
        EXPECT_EQ(end->value(), c.last);  // the value is the last beat played
        EXPECT_EQ(shown(start, QStringLiteral("Start: ")), QString::fromLatin1(c.startFrames));
        EXPECT_EQ(shown(end, QStringLiteral("End: ")), QString::fromLatin1(c.endFrames));
        EXPECT_EQ(duration->text(), QStringLiteral("Duration: %1f").arg(c.last - c.first + 1));
        panel()->setShowTime(true);
        EXPECT_EQ(shown(start, QStringLiteral("Start: ")), QString::fromLatin1(c.startTime));
        EXPECT_EQ(shown(end, QStringLiteral("End: ")), QString::fromLatin1(c.endTime)) << c.fps;
        EXPECT_EQ(duration->text(), QStringLiteral("Duration: %1").arg(QString::fromLatin1(c.durationTime))) << c.fps;
        // Typed as it reads, it is the same range; a step is a frame.
        end->findChild<QLineEdit*>()->setText(end->text());
        end->interpretText();
        EXPECT_EQ(end->value(), c.last);
        panel()->setShowTime(false);
        end->findChild<QLineEdit*>()->setText(QStringLiteral("End: %1").arg(QString::fromLatin1(c.endFrames)));
        end->interpretText();
        EXPECT_EQ(end->value(), c.last);
        end->stepDown();
        EXPECT_EQ(doc->animation().playLast(), c.last - 1);
        EXPECT_EQ(shown(end, QStringLiteral("End: ")), QStringLiteral("%1f").arg(c.last));
    }
    panel()->setShowTime(false);
}

// 6: the menus' on/off items are switches drawn alike everywhere, not the platform's tick; the chosen speed has a drawn mark.
TEST_F(TimelineUiTest, MenusUseSwitchesNotTicks) {
    showTimeline();
    for (const char* name : {"timelineOnionSkin", "timelineLoop", "timelineShowTime"}) {
        auto* action = qobject_cast<QWidgetAction*>(panel()->action(QString::fromLatin1(name)));
        ASSERT_TRUE(action) << name;
        auto* row = qobject_cast<QToolButton*>(action->defaultWidget());
        ASSERT_TRUE(row) << name;
        EXPECT_EQ(row->property("role").toString(), QStringLiteral("menuSwitch"));
        EXPECT_EQ(row->isChecked(), action->isChecked()) << name;
        row->click();  // the row turns the item
        EXPECT_EQ(row->isChecked(), action->isChecked()) << name;
        row->click();
    }
    for (QAction* speed : panel()->findChildren<QAction*>())
        if (speed->objectName().startsWith(QStringLiteral("timelineSpeed"))) {
            EXPECT_FALSE(speed->isCheckable()) << speed->objectName().toStdString();  // a mark, not a tick
        }
}

// 7, 8: + Add Track has a row of its own under the track rows: with ten tracks it never covers one, and scrolled to the
// bottom the last row shows whole above it.
TEST_F(TimelineUiTest, AddTrackNeverCoversTheRows) {
    showTimeline();
    for (int i = 0; i < 9; ++i)
        use(panel(), "timelineAddTrackButton");
    settle();
    ASSERT_EQ(doc->animation().trackCount(), 10);
    QAbstractButton* add = panel()->button(QStringLiteral("timelineAddTrackButton"));
    TrackHeaders* h = panel()->headers();
    const QRect addAt(add->mapTo(panel(), QPoint(0, 0)), add->size());
    const QRect rowsAt(h->mapTo(panel(), QPoint(0, 0)), h->size());
    EXPECT_GE(addAt.top(), rowsAt.bottom());  // under the rows, never over them
    EXPECT_LE(addAt.bottom(), panel()->rect().bottom());  // and whole
    EXPECT_GE(add->height(), add->sizeHint().height());
    auto* scroll = panel()->findChild<QScrollArea*>(QStringLiteral("timelineScroll"));
    QWidget* bar = panel()->findChild<QWidget*>(QStringLiteral("timelineTrackBar"));
    const QImage barBefore = bar->grab().toImage();
    scroll->verticalScrollBar()->setValue(scroll->verticalScrollBar()->maximum());
    settle();
    EXPECT_LE(h->trackRow(0).bottom(), h->height() + FrameStrip::kTrackGap);  // the bottom track's row in sight
    // Scrolled part way, the top row partly off: the rows start under the track bar and the lanes under the ruler, in step,
    // and nothing of a row shows in the bar ("Track 5" once showed under its icons).
    scroll->verticalScrollBar()->setValue(scroll->verticalScrollBar()->maximum() / 2 + FrameStrip::kTrackGap * 3);
    settle();
    const int top = h->mapTo(panel(), QPoint(0, 0)).y();
    EXPECT_GE(top, bar->mapTo(panel(), QPoint(0, bar->height())).y());
    EXPECT_EQ(top, scroll->viewport()->mapTo(panel(), QPoint(0, 0)).y());
    EXPECT_GE(scroll->mapTo(panel(), QPoint(0, 0)).y(), panel()->ruler()->mapTo(panel(), QPoint(0, panel()->ruler()->height())).y());
    const int cut = h->trackAt(QPoint(h->width() / 2, 0));
    ASSERT_GE(cut, 0);
    EXPECT_LT(h->trackRow(cut).top(), 0);  // a row is cut at the top
    EXPECT_EQ(h->trackRow(cut).top(), strip()->slotRect(cut).top() - scroll->verticalScrollBar()->value());  // in step
    EXPECT_EQ(bar->grab().toImage(), barBefore);  // the bar unchanged by the rows under it
    EXPECT_EQ(bar->grab().toImage().pixelColor(bar->width() / 2, bar->height() - 1).rgb(), Theme::color(Theme::Token::Border).rgb());
}

// 9: label colours: the row's whole block in the track's colour (feedback: "color the entire block"), its lane tinted; one
// undo step.
TEST_F(TimelineUiTest, TracksHaveLabelColours) {
    showTimeline();
    use(panel(), "timelineAddTrackButton");
    settle();
    ASSERT_TRUE(doc->setTrackLabel(0, 1));
    settle();
    TrackHeaders* h = panel()->headers();
    const QImage rows = h->grab().toImage();
    const QRect row = h->trackRow(0);
    const QColor red = track_labels::colour(1);
    for (const QPoint& at :
         {QPoint(row.left() + 2, row.center().y()), QPoint(row.center().x(), row.top() + 3), QPoint(row.right() - 3, row.bottom() - 3)}) {
        const QColor c = rows.pixelColor(at);
        EXPECT_GT(c.red(), c.green() + 40) << at.x() << "," << at.y();  // red across the whole row, not a strip
    }
    const QColor other = rows.pixelColor(h->trackRow(1).center().x(), h->trackRow(1).top() + 3);
    EXPECT_LT(other.red(), other.blue());  // the unlabelled (current) row is the accent, not red
    EXPECT_TRUE(red.isValid());
    const QImage lanes = strip()->grab().toImage();
    const QPoint between(strip()->width() - 4, strip()->slotRect(0).center().y());
    EXPECT_GT(lanes.pixelColor(between).red(), lanes.pixelColor(strip()->width() - 4, strip()->slotRect(1).center().y()).red());
    ASSERT_TRUE(doc->undo());
    EXPECT_EQ(doc->animation().tracks[0].label, 0);
}

// 10, 11: Ctrl+click and Shift+click choose several tracks; Del with the rows holding the keyboard deletes them in one step;
// Del on the canvas still empties the layer, the tracks left alone.
TEST_F(TimelineUiTest, DelRemovesSeveralTracks) {
    showTimeline();
    for (int i = 0; i < 4; ++i)
        use(panel(), "timelineAddTrackButton");
    settle();
    ASSERT_EQ(doc->animation().trackCount(), 5);
    TrackHeaders* h = panel()->headers();
    const auto name = [&](int t) { return h->trackRow(t).center() - QPoint(0, 0); };
    h->setFocus();
    click(h, name(1));
    click(h, name(3), Qt::ControlModifier);
    EXPECT_EQ(h->selectedTracks(), (std::vector<int>{1, 3}));
    click(h, name(1));
    click(h, name(3), Qt::ShiftModifier);
    EXPECT_EQ(h->selectedTracks(), (std::vector<int>{1, 2, 3}));
    click(h, name(2), Qt::ControlModifier);
    EXPECT_EQ(h->selectedTracks(), (std::vector<int>{1, 3}));
    EXPECT_EQ(window->focusWidget(), h);  // the rows keep the keyboard, not the lanes
    const auto del = [&](QWidget* focus) {
        auto override = QKeyEvent(QEvent::ShortcutOverride, Qt::Key_Delete, Qt::NoModifier);
        QCoreApplication::sendEvent(focus, &override);
        if (override.isAccepted()) {
            auto press = QKeyEvent(QEvent::KeyPress, Qt::Key_Delete, Qt::NoModifier);
            QCoreApplication::sendEvent(focus, &press);
        } else {
            command("layer.erase")->trigger();
        }
    };
    // On the canvas, used since the rows, Del is the layer's.
    CanvasView* canvas = window->tabs()->currentCanvas();
    click(canvas, canvas->rect().center());
    ASSERT_TRUE(doc->fillLayer(doc->currentLayerId(), Qt::red));
    canvas->setFocus();
    del(canvas);
    EXPECT_EQ(doc->animation().trackCount(), 5);
    EXPECT_TRUE(doc->currentLayer()->pixels.isEmpty());
    // On the rows, the chosen tracks go, in one step.
    h->setFocus();
    const int steps = doc->undoStack()->count();
    del(h);
    EXPECT_EQ(doc->animation().trackCount(), 3);
    EXPECT_EQ(doc->undoStack()->count(), steps + 1);
    ASSERT_TRUE(doc->undo());
    EXPECT_EQ(doc->animation().trackCount(), 5);
}

// 12: a custom speed, 0.1 to 10 times.
TEST_F(TimelineUiTest, ACustomSpeedUpToTenTimes) {
    showTimeline();
    frames(2);
    panel()->askSpeed = [](double) { return std::optional<double>(6.5); };
    use(panel(), "timelineSpeedCustom");
    EXPECT_DOUBLE_EQ(doc->animation().view.speed, 6.5);
    EXPECT_EQ(panel()->action(QStringLiteral("timelineSpeedCustom"))->text(), QStringLiteral("Custom (6.5x) …"));
    panel()->askSpeed = [](double) { return std::optional<double>(25.0); };
    use(panel(), "timelineSpeedCustom");
    EXPECT_DOUBLE_EQ(doc->animation().view.speed, TimelineView::kMaxSpeed);
    panel()->askSpeed = [](double) { return std::optional<double>(); };  // Cancel
    use(panel(), "timelineSpeedCustom");
    EXPECT_DOUBLE_EQ(doc->animation().view.speed, TimelineView::kMaxSpeed);
    use(panel(), "timelineSpeed100");
    EXPECT_DOUBLE_EQ(doc->animation().view.speed, 1.0);
}

// The list, for them to look at (DOODLEBOLD_SCREENSHOT_DIR): label colours and two tracks chosen, time shown, the
// menus' switches, ten tracks scrolled to the bottom over + Add Track, and the narrowest window.
TEST_F(TimelineUiTest, ScreenshotsForReview) {
    window->resize(test::px(1280), test::px(900));
    showTimeline();
    window->tabs()->setTimelineHeight(400);
    frames(8);
    for (int i = 0; i < 3; ++i)
        use(panel(), "timelineAddTrackButton");
    for (int t = 0; t < 4; ++t) {
        ASSERT_TRUE(doc->renameTrack(
            t, QStringList{QStringLiteral("Background"), QStringLiteral("Body"), QStringLiteral("Face"), QStringLiteral("Effects")}[t]));
        ASSERT_TRUE(doc->setTrackLabel(t, t * 2 + 1));
    }
    TrackHeaders* h = panel()->headers();
    click(h, h->trackRow(1).center());
    click(h, h->trackRow(2).center(), Qt::ControlModifier);
    waitFor([] { return false; }, 400);
    EXPECT_TRUE(test::saveScreenshot(card()->grab(), QStringLiteral("list_1280_frames")));
    panel()->setShowTime(true);
    waitFor([] { return false; }, 200);
    EXPECT_TRUE(test::saveScreenshot(card()->grab(), QStringLiteral("list_1280_time")));
    panel()->setShowTime(false);
    for (const char* name : {"timelineMore", "timelinePlay", "timelineFrameMenu"}) {
        QMenu* menu = qobject_cast<QToolButton*>(panel()->button(QString::fromLatin1(name)))->menu();
        menu->adjustSize();
        EXPECT_TRUE(test::saveScreenshot(menu->grab(), QStringLiteral("list_menu_%1").arg(QString::fromLatin1(name).mid(8))));
    }
    for (int i = 0; i < 6; ++i)
        use(panel(), "timelineAddTrackButton");
    auto* scroll = panel()->findChild<QScrollArea*>(QStringLiteral("timelineScroll"));
    settle();
    scroll->verticalScrollBar()->setValue(scroll->verticalScrollBar()->maximum());
    waitFor([] { return false; }, 300);
    EXPECT_TRUE(test::saveScreenshot(card()->grab(), QStringLiteral("list_ten_tracks_bottom")));
    scroll->verticalScrollBar()->setValue(scroll->verticalScrollBar()->maximum() / 2 + FrameStrip::kTrackGap * 3);  // a row cut
    waitFor([] { return false; }, 300);
    EXPECT_TRUE(test::saveScreenshot(card()->grab(), QStringLiteral("list_ten_tracks_middle")));
    window->resize(test::px(1), test::px(900));
    settle();
    waitFor([] { return false; }, 300);
    EXPECT_TRUE(test::saveScreenshot(window->grab(), QStringLiteral("list_narrowest_window")));
    EXPECT_TRUE(test::saveScreenshot(card()->grab(), QStringLiteral("list_narrowest")));
}

// The next changes: the timeline starts at the zoom and height of their picture (timeline-default-zoom-height.png:
// 58 px a beat, the tracks at 65 %, the beats' labels left out), and its dialogs can't be stretched.
TEST_F(TimelineUiTest, StartsAtDefaultZoom) {
    showTimeline();
    frames(3);
    EXPECT_EQ(strip()->beatWidth(), FrameStrip::kDefaultBeatWidth);
    EXPECT_EQ(panel()->findChild<QSlider*>(QStringLiteral("timelineZoom"))->value(), FrameStrip::kDefaultBeatWidth);
    EXPECT_EQ(strip()->laneScale(), FrameStrip::kDefaultLaneScale);
    EXPECT_EQ(panel()->findChild<QSlider*>(QStringLiteral("timelineTrackHeight"))->value(), FrameStrip::kDefaultLaneScale);
    EXPECT_EQ(strip()->labelHeight(), 0);
    EXPECT_EQ(strip()->cellHeight(), FrameStrip::kCellHeight * FrameStrip::kDefaultLaneScale / 100);
    EXPECT_EQ(TimeRuler::beatLabelStep(FrameStrip::kDefaultBeatWidth, 12), 2);  // labels every 2 beats, 0.17 s at 12 fps
}

// For looking at by hand (DOODLEBOLD_SCREENSHOT_DIR): Add Video on a canvas of five frames, as it opens, with Fit chosen and with a
// part spliced; New from Video; and the timeline's play range in frames and in time.
TEST_F(TimelineUiTest, VideoDialogScreenshots) {
    VideoInfo info;
    info.size = QSize(1920, 1080);
    info.fps = 30;
    info.seconds = 221.1;
    info.hasSound = true;
    FrameCosts estimate;
    estimate.jpeg = {{3.7e6, 3.7e6}, {2.4e6, 2.2e6}, {1.8e6, 1.6e6}};
    estimate.lossless = estimate.jpeg;
    Document d(QSize(2000, 1125), Qt::white);
    for (int i = 0; i < 4; ++i)
        ASSERT_TRUE(d.newFrame());
    ASSERT_TRUE(d.goToFrame(2));
    const QString name = QStringLiteral("a rather long song's video, as it was (Official).mp4");
    const auto shoot = [&](AddVideoDialog& dialog, const char* file) {
        dialog.show();
        settle();
        EXPECT_TRUE(test::saveScreenshot(dialog.grab(), QString::fromLatin1(file)));
    };
    AddVideoDialog add(name, info, d.animation(), d.size(), nullptr, estimate);
    shoot(add, "dialog_add_video");
    add.setFollow(false);
    shoot(add, "dialog_add_video_fit");
    add.setFollow(true);
    add.findChild<QTimeEdit*>(QStringLiteral("videoSpliceStart"))->setTime(QTime(0, 1, 5, 250));
    add.findChild<QTimeEdit*>(QStringLiteral("videoSpliceEnd"))->setTime(QTime(0, 1, 32, 0));
    shoot(add, "dialog_add_video_spliced");
    AddVideoDialog made(name, info, Animation{}, d.size(), nullptr, estimate, VideoInto::NewCanvas);
    shoot(made, "dialog_new_from_video");

    showTimeline();
    ASSERT_TRUE(doc->setPlayback(24, true));
    frames(30);
    ASSERT_TRUE(doc->setPlayRange(0, 24));
    panel()->setShowTime(false);
    settle();
    EXPECT_TRUE(test::saveScreenshot(card()->grab(), QStringLiteral("timeline_play_range_frames")));
    panel()->setShowTime(true);
    settle();
    EXPECT_TRUE(test::saveScreenshot(card()->grab(), QStringLiteral("timeline_play_range_time")));
    panel()->setShowTime(false);
}

TEST_F(TimelineUiTest, TheTimelinesDialogsCantBeStretched) {
    Animation a;
    VideoInfo info;
    info.size = QSize(640, 360);
    info.fps = 24;
    info.seconds = 221.1;
    info.hasSound = true;
    AddVideoDialog video(QStringLiteral("a rather long song's video, as the was (Official).mp4"), info, a, QSize(2000, 1125));
    video.show();
    settle();
    EXPECT_EQ(video.minimumSize(), video.maximumSize());
    const QSize was = video.size();
    video.resize(was.width(), was.height() * 2);  // stretched by hand
    settle();
    EXPECT_EQ(video.size(), was);
    // Its contents fit: the last control's bottom inside it.
    const QList<QAbstractButton*> buttons = video.findChildren<QAbstractButton*>();
    for (QAbstractButton* b : buttons)
        if (b->isVisible()) {
            EXPECT_LE(b->mapTo(&video, QPoint(0, b->height())).y(), video.height()) << b->text().toStdString();
        }
    OnionSkinDialog onion(a.view);
    onion.show();
    AddFramesDialog addFrames;
    addFrames.show();
    RepeatFramesDialog repeatFrames(16, 2);
    repeatFrames.show();
    settle();
    EXPECT_EQ(onion.minimumSize(), onion.maximumSize());
    EXPECT_EQ(addFrames.minimumSize(), addFrames.maximumSize());
    EXPECT_EQ(repeatFrames.minimumSize(), repeatFrames.maximumSize());
    EXPECT_TRUE(test::saveScreenshot(video.grab(), QStringLiteral("dialog_add_video")));
    EXPECT_TRUE(test::saveScreenshot(onion.grab(), QStringLiteral("dialog_onion_skin")));
    EXPECT_TRUE(test::saveScreenshot(addFrames.grab(), QStringLiteral("dialog_add_frames")));
    EXPECT_TRUE(test::saveScreenshot(repeatFrames.grab(), QStringLiteral("dialog_repeat_frames_two_tracks")));
}

// Feedback: "if i select a frame and have not clicked anywhere else, i should be able to delete the frame with the DEL key."
// Del cleared the frame's drawing and left the frame, so on a blank frame nothing seemed to happen. It removes the selected
// frames now, however the window delivers it: to the timeline when it has the keyboard, else through Canvas > Clear.
TEST_F(TimelineUiTest, DelRemovesChosenFrame) {
    showTimeline();
    QWidget* canvas = window->tabs()->currentCanvas();
    ASSERT_TRUE(canvas);
    const auto del = [&] {
        QWidget* focus = window->focusWidget() ? window->focusWidget() : window.get();
        auto override = key(QEvent::ShortcutOverride, Qt::Key_Delete);
        QCoreApplication::sendEvent(focus, &override);
        if (override.isAccepted()) {
            auto press = key(QEvent::KeyPress, Qt::Key_Delete);
            QCoreApplication::sendEvent(focus, &press);
        } else {
            command("layer.erase")->trigger();
        }
    };
    frames(4);
    ASSERT_TRUE(doc->goToFrame(1));
    ASSERT_TRUE(doc->fillLayer(doc->currentLayerId(), Qt::red));
    settle();

    // A drawn frame, the timeline keeping the keyboard.
    click(strip(), strip()->cellRect(1).center());
    ASSERT_EQ(window->focusWidget(), strip());
    del();
    EXPECT_EQ(doc->frameCount(), 3);
    ASSERT_TRUE(doc->undo());
    EXPECT_EQ(doc->frameCount(), 4);
    EXPECT_TRUE(animation_ops::frameHasDrawing(doc->state(), 0, 1));

    // A blank frame, the canvas having taken the keyboard as the pointer passed over it.
    click(strip(), strip()->cellRect(2).center());
    canvas->setFocus();
    del();
    EXPECT_EQ(doc->frameCount(), 3);

    // After a click on the canvas, Delete is the layer's again.
    click(canvas, canvas->rect().center());
    del();
    EXPECT_EQ(doc->frameCount(), 3);

    // Fewer than all of the track's frames go; every one of them (Ctrl+A) is Clear Track, a track keeping one frame: one empty
    // frame of one beat is left. Each is one undo step.
    ASSERT_EQ(doc->currentFrame(), 2);
    ASSERT_TRUE(doc->fillLayer(doc->currentLayerId(), Qt::blue));
    click(strip(), strip()->cellRect(1).center());
    click(strip(), strip()->cellRect(2).center(), Qt::ShiftModifier);
    del();
    ASSERT_EQ(doc->frameCount(), 1);
    ASSERT_TRUE(doc->undo());
    ASSERT_EQ(doc->frameCount(), 3);
    click(strip(), strip()->cellRect(0).center());
    auto selectAll = key(QEvent::KeyPress, Qt::Key_A, Qt::ControlModifier);
    QCoreApplication::sendEvent(strip(), &selectAll);
    del();
    ASSERT_EQ(doc->frameCount(), 1);
    EXPECT_FALSE(animation_ops::frameHasDrawing(doc->state(), 0, 0));
    ASSERT_TRUE(doc->undo());
    EXPECT_EQ(doc->frameCount(), 3);
    EXPECT_TRUE(animation_ops::frameHasDrawing(doc->state(), 0, 1));
    EXPECT_TRUE(animation_ops::frameHasDrawing(doc->state(), 0, 2));
}

namespace {

// A key as the window delivers it: to the widget with the keyboard if it takes it, else to the command it is bound to, when
// that is enabled (the shortcut map skips a disabled one).
void pressKey(MainWindow* window, int code, Qt::KeyboardModifiers mods, const char* commandId) {
    QWidget* focus = window->focusWidget() ? window->focusWidget() : window;
    auto override = key(QEvent::ShortcutOverride, code, mods);
    QCoreApplication::sendEvent(focus, &override);
    if (override.isAccepted()) {
        auto press = key(QEvent::KeyPress, code, mods);
        QCoreApplication::sendEvent(focus, &press);
    } else if (QAction* command = window->command(QString::fromLatin1(commandId)); command->isEnabled()) {
        command->trigger();
    }
}

}

// Feedback: frames selected in the timeline, nothing else clicked since, should "gray out" the current layer "slightly to
// indicate that the frame is selected" and "have some indicator of the frame being selected, perhaps some dotted lines".
TEST_F(TimelineUiTest, ChosenFramesAreOutlined) {
    showTimeline();
    frames(3);
    const std::array<QColor, 3> colours = {Qt::red, Qt::green, Qt::blue};
    for (int f = 0; f < 3; ++f) {
        ASSERT_TRUE(doc->goToFrame(f));
        ASSERT_TRUE(doc->fillLayer(doc->currentLayerId(), colours[static_cast<std::size_t>(f)]));
    }
    ASSERT_TRUE(doc->goToFrame(0));
    auto* layers = window->findChild<LayerPanel*>();
    ASSERT_TRUE(layers);
    waitFor([] { return false; }, 400);  // the thumbnails
    EXPECT_FALSE(strip()->framesChosen());
    EXPECT_FALSE(layers->currentDimmed());
    EXPECT_TRUE(test::saveScreenshot(window->grab(), QStringLiteral("frames_not_chosen_window")));
    EXPECT_TRUE(test::saveScreenshot(card()->grab(), QStringLiteral("frames_not_chosen_timeline")));
    EXPECT_TRUE(test::saveScreenshot(layers->grab(), QStringLiteral("frames_not_chosen_layers")));

    click(strip(), strip()->cellRect(1).center());
    const LayerId painting = doc->currentLayerId();
    EXPECT_TRUE(strip()->framesChosen());
    EXPECT_TRUE(layers->currentDimmed());
    EXPECT_EQ(doc->currentLayerId(), painting);  // greyed, not let go: painting goes on where it was
    settle();
    EXPECT_TRUE(test::saveScreenshot(window->grab(), QStringLiteral("frames_chosen_window")));
    EXPECT_TRUE(test::saveScreenshot(card()->grab(), QStringLiteral("frames_chosen_timeline")));
    EXPECT_TRUE(test::saveScreenshot(layers->grab(), QStringLiteral("frames_chosen_layers")));
    click(strip(), strip()->cellRect(2).center(), Qt::ShiftModifier);
    settle();
    EXPECT_TRUE(test::saveScreenshot(card()->grab(), QStringLiteral("frames_chosen_two_timeline")));

    // A press elsewhere ends it: both go back, and Ctrl+C is no longer the timeline's though it keeps the keyboard.
    click(window->statusBar(), QPoint(10, 10));
    EXPECT_FALSE(strip()->framesChosen());
    EXPECT_FALSE(layers->currentDimmed());
    ASSERT_EQ(window->focusWidget(), strip());
    auto copy = key(QEvent::ShortcutOverride, Qt::Key_C, Qt::ControlModifier);
    QCoreApplication::sendEvent(strip(), &copy);
    EXPECT_FALSE(copy.isAccepted());
}

// Feedback: with a frame selected and nothing else clicked, "copy / paste the frame with CTRL+C and CTRL+V; cut the frame with
// CTRL + X". Copied frames go after the chosen frame with their drawings; Cut and Paste are one undo step each.
TEST_F(TimelineUiTest, ClipboardKeysCopyFrames) {
    showTimeline();
    QWidget* canvas = window->tabs()->currentCanvas();
    ASSERT_TRUE(canvas);
    frames(3);
    ASSERT_TRUE(doc->goToFrame(0));
    ASSERT_TRUE(doc->fillLayer(doc->currentLayerId(), Qt::red));
    ASSERT_TRUE(doc->goToFrame(1));
    ASSERT_TRUE(doc->fillLayer(doc->currentLayerId(), Qt::green));
    settle();
    const auto drawn = [&](int frame) { return animation_ops::frameHasDrawing(doc->state(), 0, frame); };
    const auto steps = [&] { return doc->undoStack()->index(); };

    // Ctrl+C on the red frame, the timeline keeping the keyboard; Ctrl+V on the blank one puts the copy after it.
    click(strip(), strip()->cellRect(0).center());
    ASSERT_EQ(window->focusWidget(), strip());
    pressKey(window.get(), Qt::Key_C, Qt::ControlModifier, "edit.copy");
    EXPECT_EQ(doc->frameCount(), 3);
    click(strip(), strip()->cellRect(2).center());
    int before = steps();
    pressKey(window.get(), Qt::Key_V, Qt::ControlModifier, "edit.paste");
    ASSERT_EQ(doc->frameCount(), 4);
    EXPECT_EQ(steps(), before + 1);
    EXPECT_EQ(doc->currentFrame(), 3);
    EXPECT_FALSE(drawn(2));
    EXPECT_TRUE(drawn(3));
    ASSERT_TRUE(doc->undo());
    EXPECT_EQ(doc->frameCount(), 3);

    // Ctrl+X on the green frame with the canvas having taken the keyboard: through Edit > Cut, there for the frames though the
    // canvas has no selection. Ctrl+V puts it back after the chosen frame.
    click(strip(), strip()->cellRect(1).center());
    canvas->setFocus();
    EXPECT_TRUE(command("edit.cut")->isEnabled());
    EXPECT_TRUE(command("edit.paste")->isEnabled());
    before = steps();
    pressKey(window.get(), Qt::Key_X, Qt::ControlModifier, "edit.cut");
    ASSERT_EQ(doc->frameCount(), 2);
    EXPECT_EQ(steps(), before + 1);
    EXPECT_FALSE(drawn(1));
    pressKey(window.get(), Qt::Key_V, Qt::ControlModifier, "edit.paste");
    ASSERT_EQ(doc->frameCount(), 3);
    EXPECT_TRUE(drawn(2));

    // A track keeps a frame: Ctrl+X on all of them is refused, and what was cut before stays to paste.
    click(strip(), strip()->cellRect(0).center());
    auto selectAll = key(QEvent::KeyPress, Qt::Key_A, Qt::ControlModifier);
    QCoreApplication::sendEvent(strip(), &selectAll);
    pressKey(window.get(), Qt::Key_X, Qt::ControlModifier, "edit.cut");
    EXPECT_EQ(doc->frameCount(), 3);
    click(strip(), strip()->cellRect(0).center());
    pressKey(window.get(), Qt::Key_V, Qt::ControlModifier, "edit.paste");
    ASSERT_EQ(doc->frameCount(), 4);
    EXPECT_TRUE(drawn(1));

    // After a click on the canvas the keys are the canvas's again: with no selection there, Cut has nothing to take (Copy would
    // take the whole layer).
    click(canvas, canvas->rect().center());
    EXPECT_FALSE(command("edit.cut")->isEnabled());
    pressKey(window.get(), Qt::Key_X, Qt::ControlModifier, "edit.cut");
    EXPECT_EQ(doc->frameCount(), 4);
}

// Feedback: "make a new layer inside of a frame. Create a new frame. Going back to the previous frame should have the previously
// selected layer as active." Through the layers list's New Layer button and rows, Shift+N or + Frame, and a click on the frame:
// the new layer picked, an older one picked, and a new layer made over a shared layer while on an upper track's frame.
TEST_F(TimelineUiTest, NewFrameKeepsPickedLayer) {
    showTimeline();
    auto* tree = window->findChild<QTreeView*>(QStringLiteral("layerTree"));
    auto* model = static_cast<LayerTreeModel*>(tree->model());
    auto* newLayer = window->findChild<QToolButton*>(QStringLiteral("newLayerButton"));
    ASSERT_TRUE(newLayer);
    const auto makeLayer = [&] {
        click(static_cast<QWidget*>(newLayer), newLayer->rect().center());
        settle();
        return doc->currentLayerId();
    };
    const auto pick = [&](LayerId id) {
        click(tree->viewport(), tree->visualRect(model->indexOf(id)).center());
        settle();
    };
    const auto selected = [&] {
        const auto rows = tree->selectionModel()->selectedRows();
        return rows.size() == 1 ? model->layerAt(rows.front()) : kNoLayer;
    };
    // Picks a layer of the track's first frame, makes a frame after it, and goes back to the first frame.
    const auto newFrameAndBack = [&](int track, LayerId picked, bool key) {
        pick(picked);
        ASSERT_EQ(doc->currentLayerId(), picked);
        if (key)
            pressKey(window.get(), Qt::Key_N, Qt::ShiftModifier, "canvas.newFrame");
        else
            use(panel(), "timelineNewFrame");
        settle();
        ASSERT_NE(doc->currentLayerId(), picked);
        click(strip(), strip()->cellRect(track, 0).center());
        settle();
        EXPECT_EQ(doc->currentLayerId(), picked);
        EXPECT_EQ(selected(), picked);
    };
    const LayerId bottom = doc->currentLayerId();
    makeLayer();  // the first frame has two layers
    click(strip(), strip()->cellRect(0).center());
    settle();
    newFrameAndBack(0, makeLayer(), true);
    newFrameAndBack(0, bottom, false);

    // On an upper track: a layer picked, and a new layer made over it.
    use(panel(), "timelineAddTrackButton");
    settle();
    const LayerId upper = doc->currentLayerId();
    makeLayer();
    click(strip(), strip()->cellRect(1, 0).center());
    settle();
    pick(upper);
    const LayerId made = makeLayer();
    EXPECT_EQ(doc->currentTrack(), 1);
    newFrameAndBack(1, made, true);
}

// A new track's layer isn't listed while another track's frame is chosen, and New Layer puts its layer in the chosen frame.
TEST_F(TimelineUiTest, LayersListChosenFrame) {
    showTimeline();
    auto* tree = window->findChild<QTreeView*>(QStringLiteral("layerTree"));
    auto* model = static_cast<LayerTreeModel*>(tree->model());
    auto* newLayer = window->findChild<QToolButton*>(QStringLiteral("newLayerButton"));
    ASSERT_TRUE(newLayer);
    const LayerId first = doc->currentLayerId();
    use(panel(), "timelineAddTrackButton");
    settle();
    const LayerId upper = doc->currentLayerId();
    ASSERT_NE(upper, first);
    EXPECT_EQ(model->rowCount(), 1);
    EXPECT_TRUE(model->indexOf(upper).isValid());
    EXPECT_FALSE(model->indexOf(first).isValid());

    click(strip(), strip()->cellRect(0, 0).center());
    settle();
    EXPECT_EQ(doc->currentTrack(), 0);
    EXPECT_EQ(model->rowCount(), 1);
    EXPECT_FALSE(model->indexOf(upper).isValid());
    EXPECT_TRUE(model->indexOf(first).isValid());

    click(static_cast<QWidget*>(newLayer), newLayer->rect().center());
    settle();
    const LayerId made = doc->currentLayerId();
    EXPECT_EQ(doc->animation().trackOfLayer(made), 0);
    EXPECT_EQ(model->rowCount(), 2);
    EXPECT_EQ(model->indexOf(made).row(), 0);  // the top row, over the frame's first layer
    EXPECT_FALSE(model->indexOf(upper).isValid());
}

// Hold Always is offered on a track's last frame alone; its cell then reaches the timeline's end.
TEST_F(TimelineUiTest, HoldAlwaysOnLastFrame) {
    showTimeline();
    frames(3);
    use(panel(), "timelineAddTrackButton");
    settle();
    QAction* always = panel()->action(QStringLiteral("timelineHoldAlways"));
    ASSERT_TRUE(always);
    click(strip(), strip()->cellRect(0, 1).center());
    settle();
    EXPECT_FALSE(always->isEnabled());  // not its track's last frame
    click(strip(), strip()->cellRect(1, 0).center());
    settle();
    ASSERT_TRUE(always->isEnabled());
    EXPECT_FALSE(always->isChecked());
    always->trigger();
    settle();
    const AnimationFrame& f = doc->animation().tracks[1].frames[0];
    EXPECT_TRUE(f.holdAlways);
    EXPECT_EQ(f.hold, 3);
    EXPECT_TRUE(always->isChecked());
    EXPECT_EQ(strip()->cellRect(1, 0).left(), strip()->cellRect(0, 0).left());
    EXPECT_EQ(strip()->cellRect(1, 0).right(), strip()->cellRect(0, 2).right());
    always->trigger();  // off again: a plain hold of three beats
    settle();
    EXPECT_FALSE(doc->animation().tracks[1].frames[0].holdAlways);
    EXPECT_EQ(doc->animation().tracks[1].frames[0].hold, 3);
}

namespace {

std::vector<int> frameIdsOf(const Document* doc, int track) {
    std::vector<int> out;
    for (const AnimationFrame& f : doc->animation().tracks[static_cast<std::size_t>(track)].frames)
        out.push_back(f.id);
    return out;
}

}

// A frame, or several chosen, dragged onto another track's row move there; a track left with none goes.
TEST_F(TimelineUiTest, FramesDragToOtherTracks) {
    showTimeline();
    frames(2);
    use(panel(), "timelineAddTrackButton");
    settle();
    const std::vector<int> lower = frameIdsOf(doc, 0), upper = frameIdsOf(doc, 1);
    const auto drag = [&](const QPoint& grab, const QPoint& drop) {
        press(strip(), grab);
        move(strip(), grab + QPoint(20, 0));
        move(strip(), drop);
        release(strip(), drop);
        settle();
    };
    // The lower track's second frame onto the upper track, after its frame.
    click(strip(), strip()->cellRect(0, 1).center());
    drag(strip()->cellRect(0, 1).center(), QPoint(strip()->cellRect(1, 0).right() + 3, strip()->cellRect(1, 0).center().y()));
    EXPECT_EQ(frameIdsOf(doc, 0), std::vector<int>{lower[0]});
    EXPECT_EQ(frameIdsOf(doc, 1), (std::vector<int>{upper[0], lower[1]}));

    // Both of the upper track's frames, chosen together, onto the lower track's start: the upper track goes.
    click(strip(), strip()->cellRect(1, 0).center());
    click(strip(), strip()->cellRect(1, 1).center(), Qt::ShiftModifier);
    ASSERT_EQ(panel()->selectedFrames(), (std::vector<int>{0, 1}));
    drag(strip()->cellRect(1, 0).center(), QPoint(strip()->cellRect(0, 0).left() + 2, strip()->cellRect(0, 0).center().y()));
    ASSERT_EQ(doc->animation().trackCount(), 1);
    EXPECT_EQ(frameIdsOf(doc, 0), (std::vector<int>{upper[0], lower[1], lower[0]}));
    ASSERT_TRUE(doc->undo());
    EXPECT_EQ(doc->animation().trackCount(), 2);
}

// New Frame and + Track give a frame one empty layer, named as a frame's first; Duplicate Frame copies every layer.
TEST_F(TimelineUiTest, NewFramesHaveOneLayer) {
    showTimeline();
    ASSERT_TRUE(doc->addLayer());
    ASSERT_TRUE(doc->addLayer());  // three layers in the first frame
    ASSERT_EQ(animation_ops::ownLayers(doc->state(), 0).size(), 3u);
    use(panel(), "timelineNewFrame");
    settle();
    const auto made = animation_ops::ownLayers(doc->state(), 1);
    ASSERT_EQ(made.size(), 1u);
    EXPECT_EQ(made.front()->props.name, QStringLiteral("Layer1"));
    EXPECT_TRUE(made.front()->pixels.isEmpty());
    ASSERT_TRUE(doc->goToFrame(0));
    use(panel(), "timelineDuplicate");
    settle();
    EXPECT_EQ(animation_ops::ownLayers(doc->state(), 1).size(), 3u);
    use(panel(), "timelineAddTrackButton");
    settle();
    const auto first = animation_ops::ownLayers(doc->state(), doc->currentTrack(), 0);
    ASSERT_EQ(first.size(), 1u);
    EXPECT_EQ(first.front()->props.name, QStringLiteral("Layer1"));
}

namespace {

// Milliseconds past the canvas's quiet time (canvas_idle::kQuietTime): time enough for previews that wait for it to have come.
int pastQuietMs(int times = 1) {
    constexpr int kMarginMs = 150;
    return int(canvas_idle::kQuietTime.count()) * times + kMarginMs;
}

void runFor(int ms) {
    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < ms)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
}

}

// Previews wait for the canvas to be idle: while the Layers panel's Opacity is dragged, even held still longer than the quiet time,
// neither the timeline's thumbnail nor the Navigator is made again; once it is let go and the quiet time has passed, each is made
// once.
TEST_F(TimelineUiTest, OpacityDragWaitsToPreview) {
    showTimeline();
    frames(2);
    QImage red(doc->size(), QImage::Format_RGBA8888_Premultiplied);
    red.fill(Qt::red);
    TiledImage pixels(doc->size());
    pixels.writeImage(red, QPoint(0, 0));
    ASSERT_TRUE(doc->addImageLayer(pixels, QStringLiteral("red")));  // its opacity changes the picture
    ASSERT_TRUE(waitFor([&] { return !strip()->shownThumbnail(doc->currentTrack()).isNull(); }, 3000));
    runFor(pastQuietMs(2));
    auto* bar = window->findChild<LayerPanel*>()->findChild<ValueBar*>(QStringLiteral("opacityBar"));
    ASSERT_TRUE(bar && bar->isVisible() && bar->isEnabled());
    auto* navigator = window->findChild<NavigatorPanel*>();
    ASSERT_TRUE(navigator);
    int thumbnails = 0;
    QObject::connect(strip(), &FrameStrip::thumbnailsChanged, strip(), [&] { ++thumbnails; });
    const int navigatorBefore = navigator->previewPartialUpdates() + navigator->previewRebuilds();
    const auto navigatorRefreshes = [&] { return navigator->previewPartialUpdates() + navigator->previewRebuilds() - navigatorBefore; };
    const auto at = [&](double along) { return QPoint(int(along * bar->width()), bar->height() / 2); };

    press(bar, at(0.8));
    for (const double along : {0.6, 0.4, 0.2}) {
        move(bar, at(along));
        runFor(pastQuietMs(2));
    }
    EXPECT_EQ(thumbnails, 0);
    EXPECT_EQ(navigatorRefreshes(), 0);
    release(bar, at(0.2));
    QElapsedTimer sinceRelease;
    sinceRelease.start();
    runFor(int(canvas_idle::kQuietTime.count()) / 2);
    if (sinceRelease.elapsed() < canvas_idle::kQuietTime.count()) {  // a stalled machine may have passed it
        EXPECT_EQ(thumbnails, 0);
        EXPECT_EQ(navigatorRefreshes(), 0);
    }
    EXPECT_TRUE(waitFor([&] { return thumbnails > 0 && navigatorRefreshes() > 0; }, 3000));
    runFor(pastQuietMs(2));
    EXPECT_EQ(thumbnails, 1);
    EXPECT_EQ(navigatorRefreshes(), 1);
}

TEST_F(TimelineUiTest, OneChangeOneThumbnail) {
    showTimeline();
    frames(2);
    ASSERT_TRUE(waitFor([&] { return !strip()->shownThumbnail(doc->currentTrack()).isNull(); }, 3000));
    runFor(pastQuietMs(2));
    int thumbnails = 0;
    QObject::connect(strip(), &FrameStrip::thumbnailsChanged, strip(), [&] { ++thumbnails; });
    LayerProps props = doc->state().layers.find(doc->currentLayerId())->props;
    props.opacity = 40;
    ASSERT_TRUE(doc->setLayerProps(doc->currentLayerId(), props));
    QElapsedTimer sinceChange;
    sinceChange.start();
    runFor(int(canvas_idle::kQuietTime.count()) / 2);
    if (sinceChange.elapsed() < canvas_idle::kQuietTime.count())  // a stalled machine may have passed it
        EXPECT_EQ(thumbnails, 0);
    EXPECT_TRUE(waitFor([&] { return thumbnails > 0; }, 3000));
    runFor(pastQuietMs(2));
    EXPECT_EQ(thumbnails, 1);
}

// A canvas closed without saving lets go of its frames: the frame store keeps nothing of them, in memory, packed, on disk or as
// previews.
TEST_F(TimelineUiTest, CloseEmptiesTheStore) {
    const std::shared_ptr<FrameStore> store = FrameStore::shared();
    ASSERT_TRUE(store);
    showTimeline();
    animation_ops::PictureTrack video;
    video.name = video.pictureName = QStringLiteral("video");
    video.pictures = 6;
    const auto picture = [&](int i) {
        QImage image(doc->size(), QImage::Format_RGBA8888_Premultiplied);
        image.fill(QColor::fromHsv(i * 50, 200, 200));
        return image;
    };
    ASSERT_TRUE(doc->addPictureTrack(video, picture));
    store->waitForWork();
    EXPECT_GT(store->wholeBytes() + store->packedBytes() + store->diskBytes(), 0);
    EXPECT_GT(store->previewBytes(), 0);

    const QPointer<Document> closing = doc;
    QTimer discard;  // Close Canvas asks whether to save: no
    QObject::connect(&discard, &QTimer::timeout, [] {
        if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget()))
            box->button(QMessageBox::Discard)->click();
    });
    discard.start(10);
    ASSERT_TRUE(window->tabs()->requestCloseTab(window->tabs()->indexOf(window->tabs()->currentCanvas())));
    discard.stop();
    settle();
    EXPECT_TRUE(closing.isNull());
    store->waitForWork();
    EXPECT_EQ(store->wholeBytes(), 0);
    EXPECT_EQ(store->packedBytes(), 0);
    EXPECT_EQ(store->diskBytes(), 0);
    EXPECT_EQ(store->previewBytes(), 0);
}

// The bottom bar's Rate field, before Start and End and of their kind, sets the frame rate as Timeline Settings did, one undo
// step a change; undo puts the field back too.
TEST_F(TimelineUiTest, TheRateFieldSetsTheFrameRate) {
    showTimeline();
    frames(3);
    auto* rate = panel()->findChild<QDoubleSpinBox*>(QStringLiteral("timelineRate"));
    ASSERT_TRUE(rate);
    auto* start = panel()->findChild<QSpinBox*>(QStringLiteral("timelineRangeStart"));
    EXPECT_LT(rate->mapTo(panel(), QPoint(0, 0)).x(), start->mapTo(panel(), QPoint(0, 0)).x());
    EXPECT_EQ(rate->mapTo(panel(), QPoint(0, 0)).y(), start->mapTo(panel(), QPoint(0, 0)).y());
    const double was = doc->animation().fps;
    EXPECT_EQ(rate->value(), was);
    EXPECT_EQ(rate->text(), QStringLiteral("Rate: %1 fps").arg(was));
    const int steps = doc->undoStack()->count();
    rate->setValue(24);
    EXPECT_EQ(doc->animation().fps, 24.0);
    EXPECT_EQ(rate->text(), QStringLiteral("Rate: 24 fps"));
    EXPECT_EQ(doc->undoStack()->count(), steps + 1);
    rate->setValue(23.976);
    EXPECT_DOUBLE_EQ(doc->animation().fps, 23.976);
    EXPECT_EQ(rate->text(), QStringLiteral("Rate: 23.976 fps"));
    ASSERT_TRUE(doc->undo());
    ASSERT_TRUE(doc->undo());
    settle();
    EXPECT_EQ(doc->animation().fps, was);
    EXPECT_EQ(rate->value(), was);
}

// Play's arrow: Loop, a divider, the Play speed heading, the presets with the chosen one marked, a divider and Custom …
TEST_F(TimelineUiTest, PlaysMenuHoldsLoopAndPlaySpeed) {
    showTimeline();
    QMenu* menu = qobject_cast<QToolButton*>(panel()->button(QStringLiteral("timelinePlay")))->menu();
    QStringList shape;
    for (QAction* a : menu->actions())
        shape << (a->isSeparator() ? QStringLiteral("|") : a->objectName());
    QStringList expected{QStringLiteral("timelineLoop"), QStringLiteral("|"), QStringLiteral("timelineSpeedHeading")};
    for (const double speed : TimelineView::kSpeeds)
        expected << QStringLiteral("timelineSpeed%1").arg(static_cast<int>(std::lround(speed * 100)));
    expected << QStringLiteral("|") << QStringLiteral("timelineSpeedCustom");
    EXPECT_EQ(shape, expected);
    auto* heading = qobject_cast<QWidgetAction*>(panel()->action(QStringLiteral("timelineSpeedHeading")));
    ASSERT_TRUE(heading);
    auto* label = heading->defaultWidget()->findChild<QLabel*>();
    ASSERT_TRUE(label);
    EXPECT_EQ(label->text(), QStringLiteral("Play speed"));
    EXPECT_EQ(label->property("role").toString(), QStringLiteral("sectionTitle"));
    // The chosen speed has the mark; choosing another moves it.
    // The mark is a dot in the middle of the item's icon; the others' icons are empty.
    const auto marked = [&](const char* name) {
        const QImage icon = panel()->action(QString::fromLatin1(name))->icon().pixmap(Theme::kIconMd).toImage();
        return icon.pixelColor(icon.rect().center()).alpha() > 0;
    };
    EXPECT_TRUE(marked("timelineSpeed100"));
    use(panel(), "timelineSpeed200");
    EXPECT_EQ(doc->animation().view.speed, 2.0);
    EXPECT_TRUE(marked("timelineSpeed200"));
    EXPECT_FALSE(marked("timelineSpeed100"));
    // ⋯ keeps Onion Skin and Strength and gains Onion Skin Settings ….
    QMenu* more = qobject_cast<QToolButton*>(panel()->button(QStringLiteral("timelineMore")))->menu();
    EXPECT_TRUE(more->actions().contains(panel()->action(QStringLiteral("timelineOnionSkin"))));
    EXPECT_TRUE(more->actions().contains(panel()->action(QStringLiteral("timelineOnionSettings"))));
    menu->adjustSize();
    EXPECT_TRUE(test::saveScreenshot(menu->grab(), QStringLiteral("round2_play_menu")));
    more->adjustSize();
    EXPECT_TRUE(test::saveScreenshot(more->grab(), QStringLiteral("round2_more_menu")));
}

// ⋯ › Onion Skin Settings … asks with the canvas's onion skin and sets what the dialog gives; Cancel changes nothing.
TEST(TimelineRig, OnionSkinSettingsSetTheOnionSkin) {
    ControllerRig rig;
    TimelineView wanted = rig.doc.animation().view;
    wanted.onionBefore = 3;
    wanted.onionAfter = 0;
    wanted.onionOpacity = 55;
    rig.controller.onionView = wanted;
    use(&rig.panel, "timelineOnionSettings");
    ASSERT_TRUE(rig.controller.onionAsked);
    EXPECT_EQ(rig.doc.animation().view.onionBefore, 3);
    EXPECT_EQ(rig.doc.animation().view.onionAfter, 0);
    EXPECT_EQ(rig.doc.animation().view.onionOpacity, 55);
    rig.controller.onionView.reset();  // Cancel
    use(&rig.panel, "timelineOnionSettings");
    EXPECT_EQ(rig.doc.animation().view.onionBefore, 3);
    EXPECT_EQ(rig.controller.onionAsked->onionBefore, 3);
}

// The Onion Skin dialog shows the onion skin it is given and gives back what its fields say.
TEST(TimelineRig, TheOnionSkinDialogsFields) {
    TimelineView view;
    view.onionBefore = 2;
    view.onionAfter = 1;
    view.onionOpacity = 40;
    OnionSkinDialog dialog(view);
    EXPECT_EQ(dialog.windowTitle(), QStringLiteral("Onion Skin"));
    auto* before = dialog.findChild<QSpinBox*>(QStringLiteral("onionBefore"));
    auto* after = dialog.findChild<QSpinBox*>(QStringLiteral("onionAfter"));
    auto* strength = dialog.findChild<ValueBar*>(QStringLiteral("onionStrength"));
    ASSERT_TRUE(before && after && strength);
    EXPECT_EQ(before->value(), 2);
    EXPECT_EQ(after->value(), 1);
    EXPECT_EQ(strength->value(), 40);
    before->setValue(4);
    strength->setValue(70);
    EXPECT_EQ(dialog.view().onionBefore, 4);
    EXPECT_EQ(dialog.view().onionAfter, 1);
    EXPECT_EQ(dialog.view().onionOpacity, 70);
}

// Frame › Add Multiple …, under Add Frame and above a divider, puts the frames asked for after the frame you're on: empty, in one
// undo step. Cancel adds none.
TEST(TimelineRig, AddMultipleAddsFrames) {
    ControllerRig rig;
    QMenu* menu = qobject_cast<QToolButton*>(rig.panel.button(QStringLiteral("timelineFrameMenu")))->menu();
    const QList<QAction*> items = menu->actions();
    ASSERT_GE(items.size(), 3);
    EXPECT_EQ(items[0]->text(), QStringLiteral("Add Frame\tShift+N"));
    EXPECT_EQ(items[1]->objectName(), QStringLiteral("timelineAddFrames"));
    EXPECT_EQ(items[1]->text(), QStringLiteral("Add Multiple …"));
    EXPECT_TRUE(items[2]->isSeparator());
    ASSERT_TRUE(rig.doc.newFrame());
    ASSERT_TRUE(rig.doc.newFrame());
    ASSERT_TRUE(rig.doc.goToFrame(1));
    ASSERT_TRUE(rig.doc.fillLayer(rig.doc.currentLayerId(), Qt::red));
    const int steps = rig.doc.undoStack()->count();
    rig.controller.frameCount = 4;
    use(&rig.panel, "timelineAddFrames");
    EXPECT_EQ(rig.doc.frameCount(), 7);
    EXPECT_EQ(rig.doc.undoStack()->count(), steps + 1);
    for (int f = 2; f <= 5; ++f)
        for (const LayerNode* n : animation_ops::ownLayers(rig.doc.state(), f).nodes)
            EXPECT_TRUE(n->pixels.isEmpty()) << f;
    EXPECT_FALSE(animation_ops::ownLayers(rig.doc.state(), 1).nodes.front()->pixels.isEmpty()) << "the frame you were on stays";
    ASSERT_TRUE(rig.doc.undo());
    EXPECT_EQ(rig.doc.frameCount(), 3);
    rig.controller.frameCount.reset();
    use(&rig.panel, "timelineAddFrames");
    EXPECT_EQ(rig.doc.frameCount(), 3);
}

// Round 5, item 4 (mock 1): in a timeline too narrow for the bottom bar's row, the rate, Start, End and Duration fold behind one
// button that shows the rate and the range; its menu holds fields of its own beside their names. It folds at the width of the row
// with them in it, worked out from its parts, so at every UI size, and they come back once that fits again, however the width
// jumps. The narrowest timeline keeps them folded, its zoom gone.
TEST(TimelineRig, NarrowBarFolds) {
    test::applyTheme();  // the pictures as the window shows them
    ControllerRig rig;
    ASSERT_TRUE(rig.doc.newFrame());
    TimelinePanel& panel = rig.panel;
    panel.show();
    auto* rate = panel.findChild<QDoubleSpinBox*>(QStringLiteral("timelineRate"));
    auto* duration = panel.findChild<QLabel*>(QStringLiteral("timelineDuration"));
    QAbstractButton* button = panel.button(QStringLiteral("timelineRangeButton"));
    auto* fields = qobject_cast<QWidgetAction*>(panel.action(QStringLiteral("timelineRangeFields")));
    QWidget* left = panel.findChild<QWidget*>(QStringLiteral("timelineBottomLeft"));
    QWidget* right = panel.findChild<QWidget*>(QStringLiteral("timelineBottomRight"));
    ASSERT_TRUE(rate && duration && button && fields && left && right);
    auto* menuRate = fields->defaultWidget()->findChild<QDoubleSpinBox*>(QStringLiteral("timelineFoldedRate"));
    auto* menuStart = fields->defaultWidget()->findChild<QSpinBox*>(QStringLiteral("timelineFoldedStart"));
    auto* menuDuration = fields->defaultWidget()->findChild<QLabel*>(QStringLiteral("timelineFoldedDuration"));
    ASSERT_TRUE(menuRate && menuStart && menuDuration);
    const auto widthTo = [&](int w) {
        panel.resize(w, panel.height());
        settle();
    };
    const auto oneRow = [&] { return left->mapTo(&panel, QPoint(0, 0)).y() == right->mapTo(&panel, QPoint(0, 0)).y(); };
    widthTo(test::px(1200));
    ASSERT_FALSE(button->isVisible());
    EXPECT_TRUE(rate->isVisible());
    EXPECT_EQ(rate->text(), QStringLiteral("Rate: 12 fps"));
    EXPECT_EQ(duration->text(), QStringLiteral("Duration: 2f"));
    const int folds = left->sizeHint().width() + right->sizeHint().width();
    std::fprintf(stderr, "The bottom bar folds under %d px of timeline (UI size %d %%).\n", folds, Theme::uiSize());

    widthTo(folds);
    EXPECT_FALSE(button->isVisible()) << "it fits";
    EXPECT_TRUE(oneRow());
    EXPECT_TRUE(test::saveScreenshot(panel.grab(), QStringLiteral("round5_bar_at_fold_width")));
    widthTo(folds - 1);
    ASSERT_TRUE(button->isVisible());
    EXPECT_FALSE(rate->isVisible());
    EXPECT_TRUE(oneRow());
    EXPECT_TRUE(right->isVisible()) << "the zoom stays";
    EXPECT_EQ(button->text(), QStringLiteral("12 fps · 0f–2f"));
    QStringList names;
    for (const QLabel* l : fields->defaultWidget()->findChildren<QLabel*>())
        if (l != menuDuration)
            names << l->text();
    EXPECT_EQ(names, (QStringList{"Rate", "Start", "End", "Duration"}));
    EXPECT_EQ(menuRate->text(), QStringLiteral("12 fps"));
    EXPECT_EQ(menuStart->text(), QStringLiteral("0f"));
    EXPECT_EQ(menuDuration->text(), QStringLiteral("2f"));
    EXPECT_TRUE(test::saveScreenshot(panel.grab(), QStringLiteral("round5_bar_folded")));
    QMenu* menu = qobject_cast<QToolButton*>(button)->menu();
    menu->popup(panel.mapToGlobal(button->geometry().bottomLeft()));
    settle();
    EXPECT_TRUE(test::saveScreenshot(menu->grab(), QStringLiteral("round5_bar_folded_menu")));
    menu->hide();
    settle();

    // The menu's fields set the animation too, and the bar's and the button follow.
    menuRate->setValue(24.0);
    settle();
    EXPECT_EQ(rig.doc.animation().fps, 24.0);
    EXPECT_EQ(button->text(), QStringLiteral("24 fps · 0f–2f"));
    EXPECT_EQ(rate->text(), QStringLiteral("Rate: 24 fps"));

    widthTo(test::px(1200));
    EXPECT_FALSE(button->isVisible());
    EXPECT_TRUE(rate->isVisible());
    EXPECT_EQ(duration->text(), QStringLiteral("Duration: 2f"));
    EXPECT_TRUE(oneRow());

    widthTo(2 * TrackHeaders::kWidth - 1);  // the narrowest: the headers folded too
    EXPECT_TRUE(button->isVisible());
    EXPECT_FALSE(panel.findChild<QSlider*>(QStringLiteral("timelineZoom"))->isVisible());
    EXPECT_TRUE(oneRow());
    EXPECT_TRUE(test::saveScreenshot(panel.grab(), QStringLiteral("round5_bar_folded_narrowest")));
    // From the narrowest straight to a width between it and the fold's: still folded, the zoom back, one row.
    widthTo((2 * TrackHeaders::kWidth + folds) / 2);
    EXPECT_TRUE(button->isVisible());
    EXPECT_FALSE(rate->isVisible());
    EXPECT_TRUE(panel.findChild<QSlider*>(QStringLiteral("timelineZoom"))->isVisible());
    EXPECT_TRUE(oneRow());
    widthTo(test::px(1200));
    EXPECT_FALSE(button->isVisible());
    EXPECT_TRUE(oneRow());
}

// The Add Multiple Frames dialog starts at 4 and gives back its number.
TEST(TimelineRig, TheAddMultipleFramesDialog) {
    AddFramesDialog dialog;
    EXPECT_EQ(dialog.windowTitle(), QStringLiteral("Add Multiple Frames"));
    auto* count = dialog.findChild<QSpinBox*>(QStringLiteral("addFramesCount"));
    ASSERT_TRUE(count);
    EXPECT_EQ(dialog.count(), AddFramesDialog::kDefaultCount);
    count->setValue(12);
    EXPECT_EQ(dialog.count(), 12);
}

// Repeat …, straight under Duplicate in the Frame menu and without a key, is on when Duplicate is: with a canvas.
TEST(TimelineRig, RepeatFollowsDuplicate) {
    test::applyTheme();  // the pictures as the window shows them
    ControllerRig rig;
    QMenu* menu = qobject_cast<QToolButton*>(rig.panel.button(QStringLiteral("timelineFrameMenu")))->menu();
    QAction* duplicate = rig.panel.action(QStringLiteral("timelineDuplicate"));
    QAction* repeat = rig.panel.action(QStringLiteral("timelineRepeat"));
    ASSERT_TRUE(duplicate && repeat);
    EXPECT_EQ(menu->actions().indexOf(repeat), menu->actions().indexOf(duplicate) + 1);
    EXPECT_EQ(repeat->text(), QStringLiteral("Repeat …"));
    EXPECT_TRUE(repeat->shortcut().isEmpty());
    EXPECT_TRUE(duplicate->isEnabled());
    EXPECT_TRUE(repeat->isEnabled());
    menu->popup(QPoint(0, 0));
    menu->setActiveAction(repeat);
    settle();
    EXPECT_TRUE(test::saveScreenshot(menu->grab(), QStringLiteral("frame_menu_repeat")));
    menu->hide();
    rig.controller.setDocument(nullptr);
    EXPECT_FALSE(duplicate->isEnabled());
    EXPECT_FALSE(repeat->isEnabled());
}

// The selected frames of both tracks repeated as often as the question's answer says, in one undo step; Cancel adds none.
TEST(TimelineRig, RepeatRepeatsTheSelection) {
    ControllerRig rig;
    ASSERT_TRUE(rig.doc.newFrame());
    ASSERT_TRUE(rig.doc.newFrame());
    const EditResult<int> upper = rig.doc.addTrack();
    ASSERT_TRUE(upper);
    FrameStrip* s = rig.panel.strip();
    click(s, s->cellRect(0, 0).center());
    click(s, s->cellRect(0, 1).center(), Qt::ControlModifier);
    click(s, s->cellRect(upper.value(), 0).center(), Qt::ControlModifier);
    ASSERT_EQ(s->selectedCells().size(), 3u);
    const int steps = rig.doc.undoStack()->count();
    use(&rig.panel, "timelineRepeat");
    EXPECT_EQ(rig.controller.repeatAsked, std::pair(3, 2)) << "frames, tracks";
    EXPECT_EQ(rig.doc.undoStack()->count(), steps) << "cancelled";
    rig.controller.repeatTimes = 4;
    use(&rig.panel, "timelineRepeat");
    EXPECT_EQ(rig.doc.undoStack()->count(), steps + 1);
    EXPECT_EQ(rig.doc.animation().tracks[0].frameCount(), 3 + 3 * 2);
    EXPECT_EQ(rig.doc.animation().tracks[static_cast<std::size_t>(upper.value())].frameCount(), 1 + 3);
}

// More layers than a file holds: said in words about repeating, not Add Video's, and nothing is added.
TEST(TimelineRig, RepeatPastLimitSaysWhy) {
    ControllerRig rig;
    QStringList said;
    QObject::connect(&rig.controller, &AnimationController::refused, [&said](const QString& why) { said << why; });
    rig.controller.repeatTimes = file_limits::kMaxLayers + 1;
    use(&rig.panel, "timelineRepeat");
    EXPECT_EQ(said,
              QStringList{QStringLiteral("That would make more layers than a file holds (30000): repeat fewer frames, or fewer times.")});
    EXPECT_EQ(rig.doc.frameCount(), 1);
}

// The Repeat Frames dialog starts at 3 times, takes 2 to 999, and says how many frames that adds as the number changes, keeping
// its width.
TEST(TimelineRig, TheRepeatFramesDialog) {
    test::applyTheme();
    RepeatFramesDialog dialog(8, 1);
    dialog.show();
    settle();
    EXPECT_EQ(dialog.windowTitle(), QStringLiteral("Repeat Frames"));
    auto* times = dialog.findChild<QSpinBox*>(QStringLiteral("repeatFramesTimes"));
    auto* added = dialog.findChild<QLabel*>(QStringLiteral("repeatFramesAdded"));
    ASSERT_TRUE(times && added);
    EXPECT_EQ(dialog.times(), 3);
    EXPECT_EQ(times->minimum(), 2);
    EXPECT_EQ(times->maximum(), 999);
    EXPECT_EQ(added->text(), QStringLiteral("Adds 16 frames after the selection."));
    EXPECT_TRUE(test::saveScreenshot(dialog.grab(), QStringLiteral("dialog_repeat_frames")));
    const QSize size = dialog.size();
    times->setValue(times->maximum());
    settle();
    EXPECT_EQ(dialog.times(), 999);
    EXPECT_EQ(added->text(), QStringLiteral("Adds 7984 frames after the selection."));
    EXPECT_EQ(dialog.size(), size);
    EXPECT_GE(added->width(), added->sizeHint().width()) << "the sentence whole, on its one line";
}

// One frame played twice adds "1 frame"; over several tracks the number is their sum, and it says so.
TEST(TimelineRig, RepeatTextCountsTheFrames) {
    const auto text = [](int frames, int tracks, int times) {
        RepeatFramesDialog dialog(frames, tracks);
        dialog.findChild<QSpinBox*>(QStringLiteral("repeatFramesTimes"))->setValue(times);
        return dialog.findChild<QLabel*>(QStringLiteral("repeatFramesAdded"))->text();
    };
    EXPECT_EQ(text(1, 1, 2), QStringLiteral("Adds 1 frame after the selection."));
    EXPECT_EQ(text(1, 1, 3), QStringLiteral("Adds 2 frames after the selection."));
    EXPECT_EQ(text(16, 2, 3), QStringLiteral("Adds 32 frames after the selection, over 2 tracks."));
}

// Item 6: Shift+arrows move the selection's far edge from the frame clicked last, as a spreadsheet's do: the block between
// grows and shrinks; Up and Down reach the drawn tracks above and below at the edge's beat. The playhead stays. They work while
// the timeline was used last, though the canvas has the keyboard (decided 2026-12-15).
TEST_F(TimelineUiTest, ShiftArrowsSelectABlock) {
    showTimeline();
    frames(6);
    const EditResult<int> added = doc->addTrack();
    ASSERT_TRUE(added);
    const int upper = added.value();
    while (doc->animation().tracks[static_cast<std::size_t>(upper)].frameCount() < 6)
        command("canvas.newFrame")->trigger();
    settle();
    using Cells = std::vector<std::pair<int, int>>;
    const auto selected = [&] {
        Cells out;
        for (const FrameStrip::Cell& c : strip()->selectedCells())
            out.emplace_back(c.track, c.frame);
        std::ranges::sort(out);
        return out;
    };
    const auto shift = [&](Qt::Key key) {
        QWidget* focus = QApplication::focusWidget();
        ASSERT_TRUE(focus);
        QKeyEvent press(QEvent::KeyPress, key, Qt::ShiftModifier);
        QCoreApplication::sendEvent(focus, &press);
        settle();
    };
    click(strip(), strip()->cellRect(0, 2).center());
    settle();
    ASSERT_EQ(selected(), (Cells{{0, 2}}));
    shift(Qt::Key_Right);
    shift(Qt::Key_Right);
    EXPECT_EQ(selected(), (Cells{{0, 2}, {0, 3}, {0, 4}}));
    shift(Qt::Key_Left);
    EXPECT_EQ(selected(), (Cells{{0, 2}, {0, 3}})) << "shrinks back";
    shift(Qt::Key_Left);
    shift(Qt::Key_Left);
    EXPECT_EQ(selected(), (Cells{{0, 1}, {0, 2}})) << "past the anchor, the other way";
    EXPECT_EQ(doc->animation().currentTrack, 0);
    EXPECT_EQ(doc->currentFrame(), 2) << "the playhead stays";
    shift(Qt::Key_Up);
    EXPECT_EQ(selected(), (Cells{{0, 1}, {0, 2}, {upper, 1}, {upper, 2}}));
    EXPECT_EQ(window->findChild<QLabel*>(QStringLiteral("frameStatus"))->text(), QStringLiteral("4 frames selected"));
    shift(Qt::Key_Up);
    EXPECT_EQ(selected(), (Cells{{0, 1}, {0, 2}, {upper, 1}, {upper, 2}})) << "no drawn track above";
    shift(Qt::Key_Down);
    EXPECT_EQ(selected(), (Cells{{0, 1}, {0, 2}}));
    // The canvas takes the keyboard on hover; the keys are still the frames'.
    QWidget* canvas = window->tabs()->currentCanvas();
    canvas->setFocus(Qt::MouseFocusReason);
    settle();
    ASSERT_EQ(QApplication::focusWidget(), canvas);
    shift(Qt::Key_Right);
    shift(Qt::Key_Right);
    shift(Qt::Key_Right);
    EXPECT_EQ(selected(), (Cells{{0, 2}, {0, 3}, {0, 4}})) << "from the anchor, frame 3, to the edge, frame 5";
    EXPECT_EQ(doc->currentFrame(), 2);
}

namespace {

using Cells = std::vector<std::pair<int, int>>;

Cells selectedOf(const FrameStrip* strip) {
    Cells out;
    for (const FrameStrip::Cell& c : strip->selectedCells())
        out.emplace_back(c.track, c.frame);
    std::ranges::sort(out);
    return out;
}

// Shift with an arrow, to the widget with the keyboard, through the window's and the timeline's filters.
void shiftKey(Qt::Key key) {
    QWidget* focus = QApplication::focusWidget();
    ASSERT_TRUE(focus);
    QKeyEvent press(QEvent::KeyPress, key, Qt::ShiftModifier);
    QCoreApplication::sendEvent(focus, &press);
    settle();
}

}

// Round 5, item 1: Shift+Up and Shift+Down add the frames of the drawn track above or below that overlap the block's beats. A
// track shorter than the block (a new one has a frame) adds none past its end, and the frames already selected stay: the edge
// keeps its beat as it crosses the tracks, so Shift+Down comes back to where it was. Before, the edge jumped to the short track's
// last frame and the block widened back to it on every track.
TEST_F(TimelineUiTest, ShiftUpDownSelectTracks) {
    showTimeline();
    frames(8);
    const EditResult<int> added = doc->addTrack();
    ASSERT_TRUE(added);
    const int upper = added.value();
    while (doc->animation().tracks[static_cast<std::size_t>(upper)].frameCount() < 3)
        command("canvas.newFrame")->trigger();
    settle();
    click(strip(), strip()->cellRect(0, 5).center());
    settle();
    ASSERT_EQ(selectedOf(strip()), (Cells{{0, 5}}));
    shiftKey(Qt::Key_Up);
    EXPECT_EQ(selectedOf(strip()), (Cells{{0, 5}})) << "the track above has no frame at beat 5";
    shiftKey(Qt::Key_Down);
    shiftKey(Qt::Key_Left);
    EXPECT_EQ(selectedOf(strip()), (Cells{{0, 4}, {0, 5}})) << "the edge came back to frame 6";
    shiftKey(Qt::Key_Up);
    EXPECT_EQ(selectedOf(strip()), (Cells{{0, 4}, {0, 5}}));
    shiftKey(Qt::Key_Left);
    EXPECT_EQ(selectedOf(strip()), (Cells{{0, 2}, {0, 3}, {0, 4}, {0, 5}, {upper, 2}})) << "from past its end, its last frame";
    shiftKey(Qt::Key_Left);
    EXPECT_EQ(selectedOf(strip()), (Cells{{0, 1}, {0, 2}, {0, 3}, {0, 4}, {0, 5}, {upper, 1}, {upper, 2}}));
    shiftKey(Qt::Key_Down);
    EXPECT_EQ(selectedOf(strip()), (Cells{{0, 1}, {0, 2}, {0, 3}, {0, 4}, {0, 5}}));
    EXPECT_EQ(doc->animation().currentTrack, 0);
    EXPECT_EQ(doc->currentFrame(), 5) << "the playhead stays";
}

// Round 5, item 2: Shift+arrows grow the selection as it is now, never from an anchor or edge an earlier selection left. The
// owner's steps (a frame, Shift+arrows, a click on another frame), a Ctrl click, a box, Ctrl+A, the playhead stepped off the
// selection, an undo and another track made current each start the block again: from the frame clicked last, the box's corners,
// the first and last frames, or else the frame the canvas shows.
TEST_F(TimelineUiTest, ShiftArrowsGrowCurrent) {
    showTimeline();
    frames(8);
    const EditResult<int> added = doc->addTrack();
    ASSERT_TRUE(added);
    const int upper = added.value();
    while (doc->animation().tracks[static_cast<std::size_t>(upper)].frameCount() < 8)
        command("canvas.newFrame")->trigger();
    panel()->findChild<QSlider*>(QStringLiteral("timelineTrackHeight"))->setValue(100);  // the beats' labels shown, for the box
    settle();
    const auto pick = [&](int frame, Qt::KeyboardModifiers mods = {}) {
        click(strip(), strip()->cellRect(0, frame).center(), mods);
        settle();
    };
    pick(2);
    shiftKey(Qt::Key_Right);
    shiftKey(Qt::Key_Right);
    shiftKey(Qt::Key_Right);
    ASSERT_EQ(selectedOf(strip()), (Cells{{0, 2}, {0, 3}, {0, 4}, {0, 5}}));
    pick(4);
    EXPECT_EQ(selectedOf(strip()), (Cells{{0, 4}})) << "a click on a frame of the block";
    shiftKey(Qt::Key_Right);
    EXPECT_EQ(selectedOf(strip()), (Cells{{0, 4}, {0, 5}}));
    pick(7);
    shiftKey(Qt::Key_Left);
    EXPECT_EQ(selectedOf(strip()), (Cells{{0, 6}, {0, 7}})) << "a click on a frame past it";

    pick(1);
    pick(4, Qt::ControlModifier);
    ASSERT_EQ(selectedOf(strip()), (Cells{{0, 1}, {0, 4}}));
    shiftKey(Qt::Key_Right);
    EXPECT_EQ(selectedOf(strip()), (Cells{{0, 4}, {0, 5}})) << "from the frame Ctrl clicked";

    pick(0);
    press(strip(), strip()->labelRect(0, 2).center());
    move(strip(), strip()->cellRect(0, 3).center());
    release(strip(), strip()->cellRect(0, 3).center());
    settle();
    ASSERT_EQ(selectedOf(strip()), (Cells{{0, 2}, {0, 3}}));
    shiftKey(Qt::Key_Right);
    EXPECT_EQ(selectedOf(strip()), (Cells{{0, 2}, {0, 3}, {0, 4}})) << "from where the box started to where it ended";

    QKeyEvent selectAll = key(QEvent::KeyPress, Qt::Key_A, Qt::ControlModifier);
    QCoreApplication::sendEvent(strip(), &selectAll);
    settle();
    ASSERT_EQ(selectedOf(strip()).size(), 8u);
    shiftKey(Qt::Key_Left);
    EXPECT_EQ(selectedOf(strip()), (Cells{{0, 0}, {0, 1}, {0, 2}, {0, 3}, {0, 4}, {0, 5}, {0, 6}})) << "Ctrl+A: first to last";

    pick(2);
    shiftKey(Qt::Key_Right);
    command("animation.nextFrame")->trigger();
    command("animation.nextFrame")->trigger();
    settle();
    ASSERT_EQ(selectedOf(strip()), (Cells{{0, 4}}));
    shiftKey(Qt::Key_Right);
    EXPECT_EQ(selectedOf(strip()), (Cells{{0, 4}, {0, 5}})) << "the playhead stepped off the block";

    pick(2);
    shiftKey(Qt::Key_Right);
    command("canvas.deleteFrame")->trigger();
    settle();
    ASSERT_EQ(doc->animation().tracks[0].frameCount(), 6);
    ASSERT_TRUE(doc->undo());
    settle();
    const int shown = doc->currentFrame();
    ASSERT_EQ(selectedOf(strip()), (Cells{{0, shown}}));
    shiftKey(Qt::Key_Right);
    EXPECT_EQ(selectedOf(strip()), (Cells{{0, shown}, {0, shown + 1}})) << "after an undo";

    pick(2);
    shiftKey(Qt::Key_Right);
    click(panel()->headers(), panel()->headers()->trackRow(upper).center());
    settle();
    ASSERT_EQ(doc->animation().currentTrack, upper);
    ASSERT_EQ(selectedOf(strip()), (Cells{{upper, 2}}));
    shiftKey(Qt::Key_Right);
    EXPECT_EQ(selectedOf(strip()), (Cells{{upper, 2}, {upper, 3}})) << "another track made current";
}

// Round 5, item 1: with the Move tool, an arrow on the canvas moves the layer, and with several frames selected the window
// stops that key. Shift with an arrow is the frames' then (the timeline was used last), so it reaches them: it was stopped too,
// from the second frame selected on.
TEST_F(TimelineUiTest, ShiftArrowsWithMoveTool) {
    showTimeline();
    frames(6);
    const EditResult<int> added = doc->addTrack();
    ASSERT_TRUE(added);
    const int upper = added.value();
    while (doc->animation().tracks[static_cast<std::size_t>(upper)].frameCount() < 6)
        command("canvas.newFrame")->trigger();
    command("tool.move")->trigger();
    settle();
    click(strip(), strip()->cellRect(0, 2).center());
    QWidget* canvas = window->tabs()->currentCanvas();
    canvas->setFocus(Qt::MouseFocusReason);
    settle();
    ASSERT_EQ(QApplication::focusWidget(), canvas);
    const int steps = doc->undoStack()->index();
    shiftKey(Qt::Key_Right);
    shiftKey(Qt::Key_Right);
    EXPECT_EQ(selectedOf(strip()), (Cells{{0, 2}, {0, 3}, {0, 4}}));
    shiftKey(Qt::Key_Up);
    EXPECT_EQ(selectedOf(strip()), (Cells{{0, 2}, {0, 3}, {0, 4}, {upper, 2}, {upper, 3}, {upper, 4}}));
    EXPECT_EQ(doc->undoStack()->index(), steps) << "no layer moved";
}

// The timeline's own frame commands act on the selected frames of every track, as the menus do (decided 2026-12-15): Frame ›
// Duplicate, Delete, Hold …, Hold Always on each track's last frame, Shift+D and the Delete key; each in one undo step, the current
// track and the playhead's frame staying as they were.
TEST_F(TimelineUiTest, CommandsActOnAllTracks) {
    showTimeline();
    frames(4);
    const EditResult<int> added = doc->addTrack();
    ASSERT_TRUE(added);
    const int upper = added.value();
    while (doc->animation().tracks[static_cast<std::size_t>(upper)].frameCount() < 3)
        command("canvas.newFrame")->trigger();
    settle();
    const Animation& a = doc->animation();
    const auto count = [&](int track) { return a.tracks[static_cast<std::size_t>(track)].frameCount(); };
    const auto pick = [&](std::vector<std::pair<int, int>> cells) {
        click(strip(), strip()->cellRect(cells.front().first, cells.front().second).center());
        for (std::size_t i = 1; i < cells.size(); ++i)
            click(strip(), strip()->cellRect(cells[i].first, cells[i].second).center(), Qt::ControlModifier);
        settle();
    };
    pick({{0, 1}, {0, 2}, {upper, 0}});
    const int home = a.currentTrack;  // the track clicked last
    const int steps = doc->undoStack()->count();
    use(panel(), "timelineDuplicate");
    EXPECT_EQ(count(0), 6);
    EXPECT_EQ(count(upper), 4);
    EXPECT_EQ(doc->undoStack()->count(), steps + 1) << "one step for both tracks";
    EXPECT_EQ(a.currentTrack, home) << "the current track stays";
    ASSERT_TRUE(doc->undo());
    EXPECT_EQ(count(0), 4);
    EXPECT_EQ(count(upper), 3);

    pick({{0, 1}, {0, 2}, {upper, 0}});
    window->animation()->setHold(3);
    EXPECT_EQ(a.tracks[0].holdOf(1), 3);
    EXPECT_EQ(a.tracks[0].holdOf(2), 3);
    EXPECT_EQ(a.tracks[static_cast<std::size_t>(upper)].holdOf(0), 3);
    EXPECT_EQ(a.tracks[0].holdOf(0), 1) << "not selected";

    pick({{0, 1}, {upper, 0}});
    use(panel(), "timelineDelete");
    EXPECT_EQ(count(0), 3);
    EXPECT_EQ(count(upper), 2);
    ASSERT_TRUE(doc->undo());

    // Shift+D, with the frames chosen, duplicates them on both tracks: Duplicate Layer is greyed with several frames, so the key
    // comes to the widget with the keyboard, as Qt sends it.
    pick({{0, 1}, {upper, 1}});
    strip()->setFocus();
    settle();
    for (const QEvent::Type type : {QEvent::ShortcutOverride, QEvent::KeyPress}) {
        QKeyEvent key(type, Qt::Key_D, Qt::ShiftModifier);
        QCoreApplication::sendEvent(QApplication::focusWidget(), &key);
    }
    settle();
    EXPECT_EQ(count(0), 5);
    EXPECT_EQ(count(upper), 4);
    ASSERT_TRUE(doc->undo());

    // Hold Always on each track's last frame, chosen by themselves; not offered with any other frame.
    pick({{0, 3}, {upper, 2}});
    QAction* always = panel()->action(QStringLiteral("timelineHoldAlways"));
    ASSERT_TRUE(always->isEnabled());
    always->trigger();
    settle();
    EXPECT_TRUE(a.tracks[0].frames.back().holdAlways);
    EXPECT_TRUE(a.tracks[static_cast<std::size_t>(upper)].frames.back().holdAlways);
    EXPECT_TRUE(always->isChecked());
    pick({{0, 2}, {upper, 2}});
    EXPECT_FALSE(always->isEnabled());

    // Delete is off while it would leave a track without frames; the Delete key clears that track instead (Clear Track: one
    // empty frame left), and deletes the other's, in one step.
    pick({{upper, 0}, {upper, 1}, {upper, 2}, {0, 1}});
    EXPECT_FALSE(panel()->action(QStringLiteral("timelineDelete"))->isEnabled());
    const int before = doc->undoStack()->count();
    window->animation()->deleteSelected();
    settle();
    EXPECT_EQ(count(upper), 1) << "Clear Track";
    EXPECT_EQ(count(0), 3);
    EXPECT_EQ(doc->undoStack()->count(), before + 1);
}

// On a new canvas, which has no animation yet, Duplicate Frame makes the second frame, whichever way it comes: Animation › Duplicate
// Frame with the timeline hidden and shown, the timeline's Frame › Duplicate and Shift+D with the timeline used last. The last two
// said "There is no such frame." before: they look for the chosen frames on every track before the first track was made.
TEST_F(TimelineUiTest, DuplicateOnNewCanvas) {
    QStringList refusals;
    QObject::connect(window->animation(), &AnimationController::refused, [&](const QString& why) { refusals << why; });
    const auto newCanvas = [&] {
        window->newDocument();
        settle();
        doc = window->tabs()->currentDocument();
        ASSERT_TRUE(doc->animation().tracks.empty()) << "no animation until a frame command";
    };
    command("canvas.duplicateFrame")->trigger();  // the window's first canvas, the timeline hidden
    settle();
    EXPECT_EQ(doc->frameCount(), 2);

    newCanvas();
    showTimeline();
    command("canvas.duplicateFrame")->trigger();
    settle();
    EXPECT_EQ(doc->frameCount(), 2);

    newCanvas();
    showTimeline();
    click(strip(), strip()->cellRect(0).center());  // its one frame chosen, the timeline used last
    settle();
    command("canvas.duplicateFrame")->trigger();
    settle();
    EXPECT_EQ(doc->frameCount(), 2);

    newCanvas();
    showTimeline();
    use(panel(), "timelineDuplicate");
    settle();
    EXPECT_EQ(doc->frameCount(), 2);
    EXPECT_EQ(doc->undoStack()->count(), 1) << "one step";

    newCanvas();
    showTimeline();
    click(strip(), strip()->cellRect(0).center());
    settle();
    command("layer.copy")->trigger();  // Shift+D, the timeline used last: the frames' Duplicate
    settle();
    EXPECT_EQ(doc->frameCount(), 2);
    EXPECT_TRUE(refusals.isEmpty()) << refusals.join(QLatin1Char('\n')).toStdString();
}

// A timeline narrower than twice the track headers' width folds them to a strip of each track's colour and initial, instead of
// hiding them; » opens the full headers over the lanes, and » again, Esc or a press elsewhere closes them. A chip makes its track
// the current one.
TEST(TimelineFoldedHeaders, NarrowHeadersFold) {
    ControllerRig rig;
    Document& doc = rig.doc;
    ASSERT_TRUE(doc.newFrame());
    const std::vector<std::pair<QString, int>> tracks{
        {QStringLiteral("Background"), 1}, {QStringLiteral("Body"), 3}, {QStringLiteral("Face"), 5}, {QStringLiteral("Effects"), 7}};
    for (std::size_t i = 0; i < tracks.size(); ++i) {
        if (i > 0)
            ASSERT_TRUE(doc.addTrack());
        const int t = doc.animation().currentTrack;
        ASSERT_TRUE(doc.renameTrack(t, tracks[i].first));
        ASSERT_TRUE(doc.setTrackLabel(t, tracks[i].second));
    }
    TimelinePanel& panel = rig.panel;
    panel.show();
    const int narrowest = 2 * TrackHeaders::kWidth;  // the width under which the headers vanished before
    panel.resize(narrowest, test::px(360));
    settle();
    EXPECT_FALSE(panel.headersFolded());
    EXPECT_TRUE(panel.headers()->isVisible());
    EXPECT_FALSE(panel.foldedHeaders()->isVisible());

    panel.resize(narrowest - 1, test::px(360));
    settle();
    ASSERT_TRUE(panel.headersFolded());
    EXPECT_FALSE(panel.headers()->isVisible());
    EXPECT_TRUE(panel.foldedHeaders()->isVisible());
    EXPECT_EQ(panel.foldedHeaders()->width(), FoldedTrackHeaders::kWidth);
    QAbstractButton* unfold = panel.button(QStringLiteral("timelineUnfoldHeaders"));
    ASSERT_TRUE(unfold);
    EXPECT_TRUE(unfold->isVisible());
    EXPECT_FALSE(panel.findChild<QWidget*>(QStringLiteral("timelineTrackBar"))->isVisible());
    for (int t = 0; t < doc.animation().trackCount(); ++t)
        EXPECT_FALSE(panel.foldedHeaders()->chipRect(t).isEmpty()) << t;
    EXPECT_TRUE(test::saveScreenshot(panel.grab(), QStringLiteral("round3_folded_headers")));

    // A chip makes its track the current one.
    click(panel.foldedHeaders(), panel.foldedHeaders()->chipRect(1).center());
    settle();
    EXPECT_EQ(doc.animation().currentTrack, 1);

    // » opens the full headers over the lanes' left side, as wide as beside them.
    click(unfold, unfold->rect().center());
    settle();
    ASSERT_TRUE(panel.headersOpenOverLanes());
    EXPECT_EQ(unfold->text(), QStringLiteral("«"));
    QScrollArea* lanes = panel.findChild<QScrollArea*>(QStringLiteral("timelineScroll"));
    EXPECT_EQ(panel.headers()->geometry(), QRect(lanes->geometry().topLeft(), QSize(TrackHeaders::kWidth, lanes->height())));
    EXPECT_TRUE(test::saveScreenshot(panel.grab(), QStringLiteral("round3_folded_headers_open")));
    // Its rows are the headers': a click on one makes that track current, and they stay open.
    click(panel.headers(), panel.headers()->trackRow(2).center());
    settle();
    EXPECT_EQ(doc.animation().currentTrack, 2);
    EXPECT_TRUE(panel.headersOpenOverLanes());
    click(unfold, unfold->rect().center());
    settle();
    EXPECT_FALSE(panel.headersOpenOverLanes());
    EXPECT_EQ(unfold->text(), QStringLiteral("»"));

    click(unfold, unfold->rect().center());
    settle();
    ASSERT_TRUE(panel.headersOpenOverLanes());
    panel.headers()->setFocus();
    QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QCoreApplication::sendEvent(panel.headers(), &esc);
    EXPECT_FALSE(panel.headersOpenOverLanes());

    click(unfold, unfold->rect().center());
    settle();
    ASSERT_TRUE(panel.headersOpenOverLanes());
    click(panel.strip(), QPoint(panel.strip()->width() - 2, 2));  // the lanes past the headers
    settle();
    EXPECT_FALSE(panel.headersOpenOverLanes());

    // At the narrowest timeline (about 190 px in the narrowest window) the headers opened over the lanes fit in them, their
    // buttons inside the panel.
    panel.resize(test::px(190), test::px(360));
    settle();
    click(unfold, unfold->rect().center());
    settle();
    ASSERT_TRUE(panel.headersOpenOverLanes());
    EXPECT_LE(panel.headers()->geometry().right(), lanes->geometry().right());
    for (int t = 0; t < doc.animation().trackCount(); ++t) {
        const QRect row = panel.headers()->trackRow(t);
        for (const QRect& part : {panel.headers()->eyeRect(row), panel.headers()->lockRect(row), panel.headers()->chevronRect(row)})
            EXPECT_TRUE(panel.headers()->rect().contains(part)) << t;
    }
    EXPECT_TRUE(test::saveScreenshot(panel.grab(), QStringLiteral("round3_folded_headers_open_narrowest")));
    click(unfold, unfold->rect().center());
    settle();

    // Wide enough again: the headers are back beside the lanes.
    panel.resize(narrowest, test::px(360));
    settle();
    EXPECT_FALSE(panel.headersFolded());
    EXPECT_TRUE(panel.headers()->isVisible());
    EXPECT_FALSE(panel.foldedHeaders()->isVisible());
    EXPECT_FALSE(unfold->isVisible());
    EXPECT_EQ(panel.headers()->geometry().right() + 1, lanes->geometry().left());
}

// With the timeline holding the keyboard, Left and Right step a frame back and forward, as , and . do; the lanes don't scroll
// with them. Shift with them still moves the selection's edge, and on the canvas they are its own.
TEST_F(TimelineUiTest, LeftRightStepFrames) {
    showTimeline();
    frames(4);
    click(strip(), strip()->cellRect(1).center());
    settle();
    ASSERT_EQ(QApplication::focusWidget(), strip());
    const auto press = [](QWidget* to, int key, Qt::KeyboardModifiers mods = {}) {
        for (const QEvent::Type type : {QEvent::ShortcutOverride, QEvent::KeyPress}) {
            QKeyEvent e(type, key, mods);
            QCoreApplication::sendEvent(to, &e);
        }
        settle();
    };
    const int scrolled = panel()->findChild<QScrollArea*>(QStringLiteral("timelineScroll"))->horizontalScrollBar()->value();
    press(strip(), Qt::Key_Right);
    EXPECT_EQ(doc->currentFrame(), 2);
    press(strip(), Qt::Key_Right);
    EXPECT_EQ(doc->currentFrame(), 3);
    press(strip(), Qt::Key_Left);
    EXPECT_EQ(doc->currentFrame(), 2);
    EXPECT_EQ(panel()->findChild<QScrollArea*>(QStringLiteral("timelineScroll"))->horizontalScrollBar()->value(), scrolled);

    // The track headers' rows, with the keyboard, too.
    panel()->headers()->setFocus();
    settle();
    press(panel()->headers(), Qt::Key_Left);
    EXPECT_EQ(doc->currentFrame(), 1);

    // Shift+Right grows the selection; the playhead stays.
    strip()->setFocus();
    click(strip(), strip()->cellRect(1).center());
    press(strip(), Qt::Key_Right, Qt::ShiftModifier);
    EXPECT_EQ(doc->currentFrame(), 1);
    EXPECT_EQ(strip()->selectedCells().size(), 2u);

    // The canvas's keyboard: Left is the canvas's (it scrolls), not a frame.
    CanvasView* canvas = window->tabs()->currentCanvas();
    canvas->setFocus();
    click(canvas, canvas->rect().center());
    settle();
    press(canvas, Qt::Key_Left);
    EXPECT_EQ(doc->currentFrame(), 1);
}

// In the window: the headers opened over the lanes leave the rest of the window's wheel alone (Ctrl+wheel over the canvas doesn't
// zoom the timeline), and widening the timeline while they are open closes them and puts them back beside the lanes.
TEST_F(TimelineUiTest, OpenHeadersLeaveWheel) {
    showTimeline();
    window->resize(test::px(800), window->height());  // a narrow window
    settle();
    ASSERT_TRUE(panel()->headersFolded());
    QAbstractButton* unfold = panel()->button(QStringLiteral("timelineUnfoldHeaders"));
    unfold->click();
    ASSERT_TRUE(panel()->headersOpenOverLanes());
    CanvasView* canvas = window->tabs()->currentCanvas();
    const int beatWidth = strip()->beatWidth();
    wheel(canvas, canvas->rect().center(), 120, Qt::ControlModifier);
    settle();
    EXPECT_EQ(strip()->beatWidth(), beatWidth);

    unfold->click();
    unfold->click();
    ASSERT_TRUE(panel()->headersOpenOverLanes());
    window->resize(test::px(1400), window->height());
    settle();
    EXPECT_FALSE(panel()->headersFolded());
    EXPECT_FALSE(unfold->isChecked());
    EXPECT_TRUE(panel()->headers()->isVisible());
    wheel(canvas, canvas->rect().center(), 120, Qt::ControlModifier);
    settle();
    EXPECT_EQ(strip()->beatWidth(), beatWidth);
}

// The frame on the canvas carries a pencil on a dark chip in its thumbnail's top-right corner, with several frames selected as
// with one; the other frames' thumbnails show there as they are.
TEST_F(TimelineUiTest, CurrentFrameShowsPencil) {
    constexpr int kMidGrey = 128;  // lightness between the chip's dark ground and a blank frame's white or tinted thumbnail
    constexpr int kThumbsWithinMs = 2000;
    constexpr int kCardThumbsMs = 400;  // the card's own picture's thumbnails fill in, as the other pictures here wait
    showTimeline();
    frames(5);
    ASSERT_TRUE(doc->goToFrame(2));
    strip()->selectFrames({1, 2, 3});
    settle();
    // Inside the chip, left of the pencil drawn in its middle.
    const auto inChip = [&](int frame) {
        const QRect r = strip()->cellRect(frame);
        return QPoint(r.right() - FrameStrip::kPencilInset - FrameStrip::kPencilChip + test::px(2),
                      r.top() + FrameStrip::kPencilInset + FrameStrip::kPencilChip / 2);
    };
    const auto lightness = [&](int frame) { return strip()->grab().toImage().pixelColor(inChip(frame)).lightness(); };
    // Frame 2's own thumbnail, below its chip.
    const QPoint belowChip = inChip(2) + QPoint(0, FrameStrip::kPencilChip);
    ASSERT_TRUE(waitFor(
        [&] {
            settle();
            const bool current = strip()->grab().toImage().pixelColor(belowChip).lightness() > kMidGrey;
            return current && lightness(0) > kMidGrey && lightness(3) > kMidGrey;  // the thumbnails read, not their loading signs
        },
        kThumbsWithinMs));
    EXPECT_LT(lightness(2), kMidGrey) << "the current frame's chip";
    waitFor([] { return false; }, kCardThumbsMs);
    EXPECT_TRUE(test::saveScreenshot(card()->grab(), QStringLiteral("round6_pencil_several_selected")));
    strip()->selectFrames({2});
    settle();
    EXPECT_LT(lightness(2), kMidGrey) << "alone selected";
    EXPECT_GT(lightness(3), kMidGrey);
}

// A cell too short for the pencil chip above a hold's ×N chip leaves the pencil out, with a hold or without; a tall one shows it.
TEST_F(TimelineUiTest, ShortCellLeavesPencilOut) {
    constexpr int kMidGrey = 128;  // lightness between the chip's dark ground and a blank frame's white thumbnail
    constexpr int kThumbsWithinMs = 2000;
    showTimeline();
    frames(3);
    ASSERT_TRUE(doc->goToFrame(1));
    auto* height = panel()->findChild<QSlider*>(QStringLiteral("timelineTrackHeight"));
    // Where the chip would be, left of its pencil, and frame 1's own thumbnail below that, in whichever cell is shown.
    const auto lightness = [&](const QPoint& at) { return strip()->grab().toImage().pixelColor(at).lightness(); };
    const auto inChip = [&] {
        const QRect r = strip()->cellRect(1);
        return QPoint(r.right() - FrameStrip::kPencilInset - FrameStrip::kPencilChip + test::px(2),
                      r.top() + FrameStrip::kPencilInset + FrameStrip::kPencilChip / 2);
    };
    const auto thumbnailRead = [&] {
        return waitFor(
            [&] {
                settle();
                const QRect r = strip()->cellRect(1);
                return lightness(QPoint(r.left() + r.width() / 4, r.center().y())) > kMidGrey;
            },
            kThumbsWithinMs);
    };
    height->setValue(height->minimum());
    ASSERT_TRUE(thumbnailRead());
    EXPECT_GT(lightness(inChip()), kMidGrey) << "no chip on a cell " << strip()->cellRect(1).height() << " px tall";
    height->setValue(height->maximum());
    ASSERT_TRUE(thumbnailRead());
    EXPECT_LT(lightness(inChip()), kMidGrey) << "the chip on a cell " << strip()->cellRect(1).height() << " px tall";
}
