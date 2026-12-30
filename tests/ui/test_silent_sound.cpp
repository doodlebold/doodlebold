#include "ScreenshotSupport.h"

#include "core/document/Document.h"
#include "core/options/AppOptions.h"
#include "ui/DocumentTabs.h"
#include "ui/MainWindow.h"
#include "ui/Toast.h"
#include "ui/animation/AnimationController.h"
#include "ui/animation/TimelinePanel.h"
#include "ui/timelapse/TimelapseDialogs.h"

#include <QAbstractButton>
#include <QApplication>
#include <QDialog>
#include <QElapsedTimer>
#include <QFile>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>

#include <gtest/gtest.h>

#include <functional>
#include <memory>

using namespace doodlebold;

namespace {

const QString kNotice = QStringLiteral("The sound is silent because FFmpeg isn't set up.");
constexpr int kBeats = 12;
constexpr double kClipSeconds = 0.5;

void settle() {
    for (int i = 0; i < 5; ++i)
        QApplication::processEvents();
}

bool waitFor(const std::function<bool()>& done, int ms = 5000) {
    QElapsedTimer clock;
    clock.start();
    while (!done() && clock.elapsed() < ms)
        QApplication::processEvents(QEventLoop::AllEvents, 10);
    return done();
}

// A canvas a second long with a sound at its start, on a controller of its own whose FFmpeg is whatever the test says.
struct SilentRig {
    std::optional<FfmpegTools> tools;
    TimelinePanel panel;
    AnimationController controller{&panel, [this](bool) { return tools; }, nullptr};
    Document doc{QSize(64, 48), Qt::white};
    int told = 0;

    SilentRig() {
        QObject::connect(&controller, &AnimationController::soundSilent, [this] { ++told; });
        controller.setDocument(&doc);
        EXPECT_TRUE(doc.newFrame());
        EXPECT_TRUE(doc.setFramesHold({0}, kBeats));
        EXPECT_TRUE(doc.goToBeat(0));
    }
    ~SilentRig() { controller.setDocument(nullptr); }
    int addSound() {
        EXPECT_TRUE(controller.addSoundFile(QStringLiteral("/sounds/a.wav"), QByteArray("RIFF"), kClipSeconds));
        return doc.animation().sounds.back().id;
    }
    // How often the notice came at one Play.
    int toldByPlay() {
        const int before = told;
        controller.togglePlay();
        EXPECT_TRUE(controller.isPlaying());
        controller.stop();
        return told - before;
    }
};

class SilentSoundTest : public testing::Test {
protected:
    void SetUp() override {
        QStandardPaths::setTestModeEnabled(true);
        test::applyTheme();
        AppOptions::settings().clear();
    }
};

}

TEST_F(SilentSoundTest, ToldOncePerCanvas) {
    SilentRig rig;
    rig.addSound();
    EXPECT_EQ(rig.told, 0) << "not before Play";
    EXPECT_EQ(rig.toldByPlay(), 1);
    EXPECT_EQ(rig.toldByPlay(), 0);
    Document other(QSize(64, 48), Qt::white);
    ASSERT_TRUE(other.newFrame());
    rig.controller.setDocument(&other);
    EXPECT_EQ(rig.toldByPlay(), 0) << "no sound";
    ASSERT_TRUE(rig.controller.addSoundFile(QStringLiteral("/sounds/b.wav"), QByteArray("RIFF b"), kClipSeconds));
    ASSERT_TRUE(other.goToBeat(0));
    EXPECT_EQ(rig.toldByPlay(), 1) << "another canvas";
    rig.controller.setDocument(&rig.doc);
    EXPECT_EQ(rig.toldByPlay(), 0) << "back on the first";
    rig.controller.setDocument(nullptr);
}

// The waveform asks for the clip before Play does; the notice comes all the same.
TEST_F(SilentSoundTest, ToldAfterTheWaveformAsked) {
    SilentRig rig;
    rig.addSound();
    EXPECT_FALSE(rig.controller.soundPeaks(rig.doc.animation().sounds.front()));
    EXPECT_EQ(rig.toldByPlay(), 1);
}

// Nothing the user could have heard is missing, so nothing is said; and it is, once a sound is heard again.
TEST_F(SilentSoundTest, NotToldOfUnheardSounds) {
    SilentRig rig;
    EXPECT_EQ(rig.toldByPlay(), 0) << "no sound";
    const int id = rig.addSound();
    const int track = rig.doc.animation().indexOfTrack(rig.doc.animation().sounds.front().track);
    ASSERT_TRUE(rig.doc.setSoundMuted(id, true));
    EXPECT_EQ(rig.toldByPlay(), 0) << "the clip is muted";
    ASSERT_TRUE(rig.doc.setSoundMuted(id, false));
    ASSERT_TRUE(rig.doc.setTrackHidden(track, true));
    EXPECT_EQ(rig.toldByPlay(), 0) << "its track is hidden";
    ASSERT_TRUE(rig.doc.setTrackHidden(track, false));
    ASSERT_TRUE(rig.doc.setTrackVolume(track, 0));
    EXPECT_EQ(rig.toldByPlay(), 0) << "its track's volume is 0";
    ASSERT_TRUE(rig.doc.setTrackVolume(track, AnimationTrack::kFullVolume));
    rig.controller.setLoop(false);
    ASSERT_TRUE(rig.doc.goToBeat(kBeats - 1));  // half a second is 6 beats at 12 fps, or fewer at a lower rate
    EXPECT_EQ(rig.toldByPlay(), 0) << "played from after its end";
    ASSERT_TRUE(rig.doc.goToBeat(0));
    EXPECT_EQ(rig.toldByPlay(), 1);
}

TEST_F(SilentSoundTest, NotToldInACompositeWithout) {
    SilentRig rig;
    rig.addSound();
    const auto made = rig.doc.makeComposite({{rig.doc.animation().currentTrack, 0}});
    ASSERT_TRUE(made);
    ASSERT_TRUE(rig.doc.openComposite(made.value()));
    ASSERT_TRUE(rig.doc.animation().sounds.empty());
    EXPECT_EQ(rig.toldByPlay(), 0);
}

TEST_F(SilentSoundTest, NotToldWithFfmpeg) {
    SilentRig rig;
    rig.addSound();
    settle();
    rig.tools = FfmpegTools{};  // set up since the clip was first asked for; it can't be read, but that isn't FFmpeg missing
    EXPECT_EQ(rig.toldByPlay(), 0);
    rig.controller.waitForPeaks();
    EXPECT_EQ(rig.toldByPlay(), 0);
}

// Exporting's words are the ones it had.
TEST_F(SilentSoundTest, DialogWordsFollowTheUse) {
    const auto text = [](const FfmpegMissingDialog& dialog) { return dialog.findChild<QLabel*>()->text(); };
    const FfmpegMissingDialog exporting(QStringLiteral("not <found>"));
    EXPECT_EQ(exporting.windowTitle(), QStringLiteral("Exporting needs FFmpeg"));
    EXPECT_EQ(text(exporting), QStringLiteral("<b>Exporting needs FFmpeg</b><br>Doodlebold writes the timelapse with FFmpeg, a free "
                                              "program that runs beside it.<br>not &lt;found&gt;"));
    const FfmpegMissingDialog sound(QStringLiteral("not <found>"), nullptr, FfmpegUse::PlayingSound);
    EXPECT_EQ(sound.windowTitle(), QStringLiteral("Playing sound needs FFmpeg"));
    EXPECT_EQ(text(sound), QStringLiteral("<b>Playing sound needs FFmpeg</b><br>Doodlebold reads sound clips with FFmpeg, a free program "
                                          "that runs beside it.<br>not &lt;found&gt;"));
}

// Not on Windows: FFmpeg is looked for there in the PATH kept in the registry too, which these can't set aside, and the stand-in is a
// shell script.
#ifndef Q_OS_WIN
namespace {

// The PATH as only `folder`, so what this computer has installed doesn't matter.
class OnlyOnPath {
public:
    explicit OnlyOnPath(const QString& folder) : m_before(qgetenv("PATH")) { qputenv("PATH", QFile::encodeName(folder)); }
    ~OnlyOnPath() { qputenv("PATH", m_before); }
    OnlyOnPath(const OnlyOnPath&) = delete;
    OnlyOnPath& operator=(const OnlyOnPath&) = delete;

private:
    QByteArray m_before;
};

// Answers the next question with its button named `answer`, and keeps what it asked.
class Answer {
public:
    Answer(QString answer, QString picture) : m_answer(std::move(answer)), m_picture(std::move(picture)) {
        QObject::connect(&m_look, &QTimer::timeout, [this] { look(); });
        m_look.start(kLookEveryMs);
    }
    QString title;

private:
    static constexpr int kLookEveryMs = 5;

    void look() {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (!dialog || !title.isEmpty())
            return;
        title = dialog->windowTitle();
        EXPECT_TRUE(test::saveScreenshot(dialog->grab(), m_picture));
        for (QAbstractButton* button : dialog->findChildren<QAbstractButton*>())
            if (button->text().remove(QLatin1Char('&')) == m_answer) {
                button->click();
                return;
            }
        ADD_FAILURE() << "no button " << m_answer.toStdString();
        dialog->reject();
    }

    QString m_answer;
    QString m_picture;
    QTimer m_look;
};

// The program's own window, its canvas with a sound and its timeline open.
class SilentSoundWindowTest : public SilentSoundTest {
protected:
    void SetUp() override {
        SilentSoundTest::SetUp();
        window = std::make_unique<MainWindow>();
        window->resize(test::px(1280), test::px(800));
        window->show();
        settle();
        window->newDocument();
        settle();
        doc = window->tabs()->currentDocument();
        window->animation()->setTimelineShown(true);
        ASSERT_TRUE(doc->newFrame());
        ASSERT_TRUE(doc->setFramesHold({0}, kBeats));
        ASSERT_TRUE(doc->goToBeat(0));
        ASSERT_TRUE(window->animation()->addSoundFile(QStringLiteral("/sounds/Music.wav"), QByteArray("RIFF"), kClipSeconds));
        settle();
    }
    const QList<Toast*>& toasts() { return window->findChild<ToastStack*>()->toasts(); }
    // Plays, and presses the notice's button once it is there.
    void pressSetUp() {
        window->animation()->togglePlay();
        ASSERT_EQ(toasts().size(), 1);
        EXPECT_EQ(toasts().front()->text(), kNotice);
        auto* button = window->findChild<QPushButton*>(QStringLiteral("toastAction"));
        ASSERT_TRUE(button);
        EXPECT_EQ(button->text(), QStringLiteral("Set Up …"));
        waitFor([] { return false; }, 2 * Theme::kMotionBase);  // for the picture
        EXPECT_TRUE(test::saveScreenshot(window->grab(), QStringLiteral("silent_sound_notice")));
        EXPECT_TRUE(window->animation()->isPlaying());
        button->click();
    }
    const SoundPeaks* waveform() { return window->animation()->soundPeaks(doc->animation().sounds.front()); }

    QTemporaryDir path;
    OnlyOnPath only{path.path()};
    std::unique_ptr<MainWindow> window;
    Document* doc = nullptr;
};

}

TEST_F(SilentSoundWindowTest, SetUpOpensTheDialog) {
    const Answer answer(QStringLiteral("Cancel"), QStringLiteral("silent_sound_dialog"));
    pressSetUp();
    ASSERT_TRUE(waitFor([&] { return !answer.title.isEmpty() && !QApplication::activeModalWidget(); }));
    EXPECT_EQ(answer.title, QStringLiteral("Playing sound needs FFmpeg"));
    EXPECT_FALSE(window->animation()->isPlaying()) << "stopped for the question";
    EXPECT_TRUE(waitFor([&] { return toasts().isEmpty(); }));
    EXPECT_FALSE(waveform());
    window->animation()->togglePlay();
    EXPECT_TRUE(toasts().isEmpty()) << "said once";
    window->animation()->stop();
}

// One found on the PATH and not allowed yet: the usual question, and a yes has the sound decoded without another Play.
TEST_F(SilentSoundWindowTest, YesDecodesTheSound) {
    for (const char* name : {"ffmpeg", "ffprobe"}) {
        QFile program(path.filePath(QString::fromLatin1(name)));
        ASSERT_TRUE(program.open(QIODevice::WriteOnly));
        // Decodes any clip to half a second of one loud sample over and over ('@@', 16448 of 32767).
        program.write("#!/bin/sh\nPATH=/usr/bin:/bin\ncase \"$*\" in\n*-version*) echo 'ffmpeg version 8.0 stand-in';;\n*-encoders*) ;;\n"
                      "*) for output; do :; done; head -c 96000 /dev/zero | tr '\\0' '@' > \"${output#file:}\";;\nesac\n");
        program.close();
        program.setPermissions(program.permissions() | QFileDevice::ExeOwner | QFileDevice::ExeUser);
    }
    const Answer answer(QStringLiteral("Use It"), QStringLiteral("silent_sound_path_question"));
    pressSetUp();
    ASSERT_TRUE(waitFor([&] { return !answer.title.isEmpty() && !QApplication::activeModalWidget(); }));
    EXPECT_EQ(answer.title, QStringLiteral("Use FFmpeg from the PATH?"));
    settle();
    window->animation()->waitForPeaks();
    EXPECT_TRUE(waitFor([&] { return waveform() != nullptr; }));
    EXPECT_FALSE(window->animation()->isPlaying()) << "played again by the user, not by itself";
    EXPECT_TRUE(waitFor([&] { return toasts().isEmpty(); }));
    window->animation()->togglePlay();
    EXPECT_TRUE(toasts().isEmpty());
    window->animation()->stop();
}
#endif
