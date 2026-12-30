#include "core/animation/AnimationGif.h"
#include "core/animation/AnimationVideo.h"
#include "core/ffmpeg/Ffmpeg.h"
#include "core/ffmpeg/FrameEncoder.h"
#include "ExportTestSupport.h"
#include "FfmpegTestSupport.h"

#include <QFile>
#include <QFileInfo>
#include <QRandomGenerator>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

#include <gtest/gtest.h>

using namespace doodlebold;

namespace {

constexpr char kEncoders[] = "Encoders:\n"
                             " V..... = Video\n"
                             " A..... = Audio\n"
                             " ------\n"
                             " V....D libx264              libx264 H.264 / AVC / MPEG-4 AVC / MPEG-4 part 10 (codec h264)\n"
                             " VF...D png                  PNG (Portable Network Graphics) image\n"
                             " A....D aac                  AAC (Advanced Audio Coding)\n"
                             " S..... ass                  ASS (Advanced SubStation Alpha) subtitle\n";

#ifndef Q_OS_WIN
void writeScript(const QString& path, const QByteArray& text, int exitCode = 0) {
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write("#!/bin/sh\ncase \"$*\" in *-encoders*) printf '%s' '" + QByteArray(kEncoders) + "';; *) printf '%s\\n' '" + text +
            "';; esac\nexit " + QByteArray::number(exitCode) + "\n");
    f.close();
    f.setPermissions(f.permissions() | QFileDevice::ExeOwner | QFileDevice::ExeUser);
}
#endif

// The PATH Windows keeps for programs started from now on, replaced by `folders` in this process alone; elsewhere there's none.
class KeptPath {
public:
#ifdef Q_OS_WIN
    explicit KeptPath(const std::wstring& folders) {
        HKEY environment = nullptr;
        EXPECT_EQ(RegCreateKeyExW(HKEY_CURRENT_USER, kKey, 0, nullptr, REG_OPTION_VOLATILE, KEY_ALL_ACCESS, nullptr, &m_root, nullptr), 0);
        EXPECT_EQ(RegCreateKeyExW(m_root, L"Environment", 0, nullptr, REG_OPTION_VOLATILE, KEY_ALL_ACCESS, nullptr, &environment, nullptr), 0);
        EXPECT_EQ(RegSetValueExW(environment, L"Path", 0, REG_EXPAND_SZ, reinterpret_cast<const BYTE*>(folders.c_str()),
                                 static_cast<DWORD>((folders.size() + 1) * sizeof(wchar_t))),
                  0);
        RegCloseKey(environment);
        for (const HKEY root : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE})
            EXPECT_EQ(RegOverridePredefKey(root, m_root), 0);
    }
    ~KeptPath() {
        for (const HKEY root : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE})
            RegOverridePredefKey(root, nullptr);
        RegCloseKey(m_root);
        RegDeleteTreeW(HKEY_CURRENT_USER, kKey);
    }

private:
    static constexpr wchar_t kKey[] = L"Software\\DoodleboldTestKeptPath";
    HKEY m_root = nullptr;
#else
    explicit KeptPath(const std::wstring&) {}
    ~KeptPath() {}

public:
#endif
    KeptPath(const KeptPath&) = delete;
    KeptPath& operator=(const KeptPath&) = delete;
};

}

namespace {

int index(const QStringList& args, const QString& option) {
    return static_cast<int>(args.indexOf(option));
}

QString valueOf(const QStringList& args, const QString& option) {
    const int i = index(args, option);
    return i >= 0 && i + 1 < args.size() ? args.at(i + 1) : QString();
}

}

TEST(FfmpegLocator, ReadsTheVersionLine) {
    EXPECT_EQ(FfmpegLocator::parseVersion("ffmpeg version 8.1.3 Copyright (c) 2000-2026 the FFmpeg developers\nbuilt with gcc"),
              QStringLiteral("8.1.3"));
    EXPECT_EQ(FfmpegLocator::parseVersion("ffmpeg version n7.1-12-gabcdef Copyright"), QStringLiteral("n7.1-12-gabcdef"));
    EXPECT_TRUE(FfmpegLocator::parseVersion("ffprobe version 8.1.3").isEmpty()) << "not ffmpeg";
    EXPECT_TRUE(FfmpegLocator::parseVersion("").isEmpty());
}

TEST(FfmpegLocator, ReadsTheEncoderList) {
    const QStringList encoders = FfmpegLocator::parseEncoders(kEncoders);
    EXPECT_EQ(encoders, (QStringList{QStringLiteral("libx264"), QStringLiteral("png"), QStringLiteral("aac"), QStringLiteral("ass")}))
        << "the legend lines (\"V..... = Video\") are not encoders";
}

TEST(FfmpegLocator, MediaUrlsAreAbsoluteFileUrls) {
    const QString url = mediaUrl(QStringLiteral("-odd name.mp4"));
    EXPECT_TRUE(url.startsWith(QStringLiteral("file:")));
    EXPECT_FALSE(url.mid(5).startsWith(QLatin1Char('-'))) << "the path is absolute, so it never starts with a dash";
}

#ifndef Q_OS_WIN
TEST(FfmpegLocator, FindsConfiguredProgram) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    writeScript(dir.filePath(QStringLiteral("ffmpeg")), "ffmpeg version 9.9-test Copyright");
    writeScript(dir.filePath(QStringLiteral("ffprobe")), "ffprobe version 9.9-test");

    for (const QString& configured : {dir.path(), dir.filePath(QStringLiteral("ffmpeg"))}) {
        const auto found = FfmpegLocator::locate(configured, {});
        ASSERT_TRUE(found.ok()) << configured.toStdString();
        EXPECT_EQ(found.value().version, QStringLiteral("9.9-test"));
        EXPECT_EQ(found.value().ffprobe, dir.filePath(QStringLiteral("ffprobe")));
        EXPECT_TRUE(found.value().hasEncoder(QStringLiteral("libx264")));
        EXPECT_FALSE(found.value().hasEncoder(QStringLiteral("libvpx-vp9")));
    }
}

TEST(FfmpegLocator, TheToolsFolderComesBeforeThePath) {
    QTemporaryDir tools;
    ASSERT_TRUE(QDir(tools.path()).mkpath(QStringLiteral("bin")));
    writeScript(tools.filePath(QStringLiteral("bin/ffmpeg")), "ffmpeg version 1.0-tools Copyright");
    writeScript(tools.filePath(QStringLiteral("bin/ffprobe")), "ffprobe version 1.0-tools");
    const auto found = FfmpegLocator::locate({}, tools.path());
    ASSERT_TRUE(found.ok());
    EXPECT_EQ(found.value().version, QStringLiteral("1.0-tools")) << "an FFmpeg kept for Doodlebold wins over the system's";
}

TEST(FfmpegLocator, BrokenProgramIsReported) {
    QTemporaryDir dir;
    writeScript(dir.filePath(QStringLiteral("ffmpeg")), "not ffmpeg at all", 1);
    const auto found = FfmpegLocator::locate(dir.path(), {});
    ASSERT_FALSE(found.ok());
    EXPECT_EQ(found.error(), FfmpegError::NotRunnable);
}

TEST(FfmpegLocator, FfmpegWithoutProbeIsAnError) {
    QTemporaryDir dir;
    writeScript(dir.filePath(QStringLiteral("ffmpeg")), "ffmpeg version 9.9-test Copyright");
    const auto found = FfmpegLocator::check(dir.filePath(QStringLiteral("ffmpeg")));
    ASSERT_FALSE(found.ok()) << "an ffprobe on the PATH isn't taken in its place: the user approved no program there";
    EXPECT_EQ(found.error(), FfmpegError::NoProbe);
}
#endif

// Whatever comes first on the PATH would run as FFmpeg: one found only there runs once the user has said yes to that file.
TEST(FfmpegLocator, OneOnlyOnThePathRunsOnceApproved) {
    QTemporaryDir onPath, empty;
    const QString program = onPath.filePath(FfmpegLocator::executableName(QStringLiteral("ffmpeg")));
#ifdef Q_OS_WIN
    QFile placeholder(program);  // found, not run: the question comes first
    ASSERT_TRUE(placeholder.open(QIODevice::WriteOnly));
    placeholder.close();
#else
    writeScript(program, "ffmpeg version 7.0-path Copyright");
    writeScript(onPath.filePath(QStringLiteral("ffprobe")), "ffprobe version 7.0-path");
#endif
    const QByteArray savedPath = qgetenv("PATH");
    qputenv("PATH", onPath.path().toLocal8Bit());
    const auto unasked = FfmpegLocator::locate({}, empty.path());
    const QString offered = FfmpegLocator::onPath();
    const auto approved = FfmpegLocator::locate({}, empty.path(), program);
    const auto another = FfmpegLocator::locate({}, empty.path(), empty.filePath(QStringLiteral("ffmpeg")));
    qputenv("PATH", savedPath);
    ASSERT_FALSE(unasked.ok());
    EXPECT_EQ(unasked.error(), FfmpegError::NotApproved);
    EXPECT_EQ(QFileInfo(offered).canonicalFilePath(), QFileInfo(program).canonicalFilePath());
    EXPECT_FALSE(!approved.ok() && approved.error() == FfmpegError::NotApproved);
#ifndef Q_OS_WIN
    EXPECT_TRUE(approved.ok());
#endif
    ASSERT_FALSE(another.ok());
    EXPECT_EQ(another.error(), FfmpegError::NotApproved) << "a yes is for that file alone";
}

#ifdef Q_OS_WIN
// FFmpeg installed while the program runs, as the "FFmpeg not found" window advises: its folder is in the PATH Windows keeps, not
// in the one this process started with, and Try Again must find it.
TEST(FfmpegLocator, OneInstalledSinceIsFound) {
    QTemporaryDir installed, empty;
    const QString program = installed.filePath(FfmpegLocator::executableName(QStringLiteral("ffmpeg")));
    QFile placeholder(program);
    ASSERT_TRUE(placeholder.open(QIODevice::WriteOnly));
    placeholder.close();
    qputenv("DOODLEBOLD_TEST_INSTALLED", installed.path().toLocal8Bit());
    const QByteArray savedPath = qgetenv("PATH");
    qputenv("PATH", empty.path().toLocal8Bit());
    QString offered;
    {
        const KeptPath kept(L"C:\\Nowhere;%DOODLEBOLD_TEST_INSTALLED%");
        offered = FfmpegLocator::onPath();
        const auto unasked = FfmpegLocator::locate({}, empty.path());
        ASSERT_FALSE(unasked.ok());
        EXPECT_EQ(unasked.error(), FfmpegError::NotApproved) << "the user is still asked";
    }
    qputenv("PATH", savedPath);
    qunsetenv("DOODLEBOLD_TEST_INSTALLED");
    EXPECT_EQ(QFileInfo(offered).canonicalFilePath(), QFileInfo(program).canonicalFilePath());
}
#endif

TEST(FfmpegLocator, NothingFoundIsNotFound) {
    QTemporaryDir empty;
    const KeptPath none(L"");
    const QByteArray savedPath = qgetenv("PATH");
    qputenv("PATH", empty.path().toLocal8Bit());
    const auto found = FfmpegLocator::locate({}, empty.path());
    qputenv("PATH", savedPath);
    ASSERT_FALSE(found.ok());
    EXPECT_EQ(found.error(), FfmpegError::NotFound);
    EXPECT_FALSE(describe(FfmpegError::NotFound).isEmpty());
}

TEST(FramePipes, EncoderArgumentsForH264) {
    EncodeSettings s;
    s.output = QStringLiteral("/out/drawover.mp4");
    s.size = QSize(1920, 1080);
    s.rate = {16, 1};
    s.crf = 20;
    s.maxBitrateKbps = 8000;
    s.duration = 12.0;
    const QStringList args = encoderArguments(s, {}, QStringLiteral("libx264"));
    EXPECT_EQ(valueOf(args, QStringLiteral("-s")), QStringLiteral("1920x1080"));
    EXPECT_EQ(valueOf(args, QStringLiteral("-framerate")), QStringLiteral("16/1"));
    EXPECT_EQ(valueOf(args, QStringLiteral("-i")), QStringLiteral("pipe:0"));
    EXPECT_EQ(valueOf(args, QStringLiteral("-c:v")), QStringLiteral("libx264"));
    EXPECT_EQ(valueOf(args, QStringLiteral("-profile:v")), QStringLiteral("high"));
    EXPECT_EQ(valueOf(args, QStringLiteral("-crf")), QStringLiteral("20"));
    EXPECT_EQ(valueOf(args, QStringLiteral("-maxrate")), QStringLiteral("8000k")) << "the peaks are capped";
    EXPECT_EQ(valueOf(args, QStringLiteral("-bufsize")), QStringLiteral("16000k"));
    EXPECT_EQ(valueOf(args, QStringLiteral("-g")), QStringLiteral("32"));
    EXPECT_EQ(valueOf(args, QStringLiteral("-pix_fmt")), QStringLiteral("rgba")) << "the input's format comes first";
    EXPECT_EQ(args.at(args.lastIndexOf(QStringLiteral("-pix_fmt")) + 1), QStringLiteral("yuv420p"));
    EXPECT_EQ(valueOf(args, QStringLiteral("-movflags")), QStringLiteral("+faststart"));
    EXPECT_EQ(index(args, QStringLiteral("-c:a")), -1) << "no sound without an audio plan";
    EXPECT_EQ(index(args, QStringLiteral("-vf")), -1) << "an even size needs no crop";

    s.targetBitrateKbps = 5000;
    s.size = QSize(1279, 721);
    const QStringList target = encoderArguments(s, {}, QStringLiteral("libx264"));
    EXPECT_EQ(valueOf(target, QStringLiteral("-b:v")), QStringLiteral("5000k"));
    EXPECT_EQ(index(target, QStringLiteral("-crf")), -1);
    EXPECT_EQ(valueOf(target, QStringLiteral("-vf")), QStringLiteral("crop=1278:720:0:0"));
}

TEST(FramePipes, EncoderArgumentsWithSound) {
    EncodeSettings s;
    s.output = QStringLiteral("/out/a.mp4");
    s.size = QSize(64, 48);
    s.rate = {16, 1};
    s.audioKbps = 160;
    AudioPlan audio;
    audio.inputs = {QStringLiteral("/clips/skate.mp4"), QStringLiteral("/music/beat.mp3")};
    audio.filterGraph = QStringLiteral("[1:a]anull[a0];[2:a]anull[a1];[a0][a1]amix=inputs=2[mix]");
    audio.output = QStringLiteral("mix");
    const QStringList args = encoderArguments(s, audio, QStringLiteral("libx264"));
    EXPECT_EQ(args.count(QStringLiteral("-i")), 3);
    EXPECT_EQ(valueOf(args, QStringLiteral("-filter_complex")), audio.filterGraph);
    EXPECT_TRUE(args.contains(QStringLiteral("[mix]")));
    EXPECT_EQ(valueOf(args, QStringLiteral("-c:a")), QStringLiteral("aac"));
    EXPECT_EQ(valueOf(args, QStringLiteral("-b:a")), QStringLiteral("160k"));
}

TEST(FramePipes, OtherEncodersGetABitrate) {
    EncodeSettings s;
    s.output = QStringLiteral("/out/a.mp4");
    s.size = QSize(1920, 1080);
    s.rate = {16, 1};
    s.maxBitrateKbps = 2000;
    const QStringList args = encoderArguments(s, {}, QStringLiteral("libopenh264"));
    EXPECT_EQ(valueOf(args, QStringLiteral("-b:v")), QStringLiteral("2000k")) << "the cap is lower than the size's default";
    EXPECT_EQ(index(args, QStringLiteral("-crf")), -1);
}

TEST(FramePipes, EncoderChoiceFallsBack) {
    FfmpegTools t;
    t.encoders = {QStringLiteral("mpeg4"), QStringLiteral("libopenh264")};
    EXPECT_EQ(chooseVideoEncoder(t), QStringLiteral("libopenh264"));
    t.encoders << QStringLiteral("libx264");
    EXPECT_EQ(chooseVideoEncoder(t), QStringLiteral("libx264"));
    t.encoders = {QStringLiteral("png")};
    EXPECT_TRUE(chooseVideoEncoder(t).isEmpty());
}

TEST(FramePipes, BitrateForAFileSize) {
    EXPECT_EQ(bitrateForFileSize(10.0, 12.0, 128), 6466 - 128);
    EXPECT_EQ(bitrateForFileSize(0.01, 600.0, 128), 0) << "nothing fits";
    EXPECT_EQ(bitrateForFileSize(10.0, 0.0, 128), 0);
}

TEST(FramePipes, ACancelledEncodeLeavesNoFile) {
    const auto& tools = test::systemFfmpeg();
    if (!tools)
        GTEST_SKIP() << "no FFmpeg on this machine";
    QTemporaryDir dir;
    EncodeSettings s;
    s.output = dir.filePath(QStringLiteral("cancelled.mp4"));
    s.size = QSize(64, 48);
    s.rate = {16, 1};
    FrameEncoder encoder(*tools);
    ASSERT_TRUE(encoder.start(s, {}));
    QImage frame(s.size, QImage::Format_RGBA8888);
    frame.fill(Qt::white);
    ASSERT_TRUE(encoder.write(frame));
    encoder.cancel();
    EXPECT_FALSE(QFile::exists(s.output));
}

TEST(FramePipes, EncodesFramesAndProbesTheFile) {
    const auto& tools = test::systemFfmpeg();
    if (!tools)
        GTEST_SKIP() << "no FFmpeg on this machine";
    QTemporaryDir dir;
    EncodeSettings s;
    s.output = dir.filePath(QStringLiteral("out.mp4"));
    s.size = QSize(64, 48);
    s.rate = {16, 1};
    s.duration = 1.0;
    FrameEncoder encoder(*tools);
    ASSERT_TRUE(encoder.start(s, {})) << encoder.errorText().toStdString();
    for (int i = 0; i < 16; ++i) {
        QImage frame(s.size, QImage::Format_ARGB32);
        frame.fill(i < 8 ? QColor(200, 40, 40) : QColor(40, 40, 200));
        ASSERT_TRUE(encoder.write(frame)) << encoder.errorText().toStdString();
    }
    ASSERT_TRUE(encoder.finish()) << encoder.errorText().toStdString();
    const auto info = test::probeClip(*tools, s.output);
    ASSERT_TRUE(info);
    EXPECT_EQ(info->size, s.size);
    EXPECT_NEAR(info->duration, 1.0, 0.1);
    EXPECT_FALSE(info->hasAudio);
}

namespace {

constexpr int kNoiseFrames = 8;

// A video of noise, some kilobytes, started over `output`: `frames` of it given, the end not yet asked for.
bool writeNoise(FrameEncoder& encoder, const QString& output, int frames) {
    EncodeSettings s;
    s.output = output;
    s.size = QSize(64, 48);
    s.rate = {kNoiseFrames, 1};
    if (!encoder.start(s, {}))
        return false;
    QRandomGenerator random(1);
    for (int i = 0; i < frames; ++i) {
        QImage noise(s.size, QImage::Format_RGBA8888);
        random.fillRange(reinterpret_cast<quint32*>(noise.bits()), noise.width() * noise.height());
        if (!encoder.write(noise))
            return false;
    }
    return true;
}

// To its end, or cancelled if FFmpeg won't start or take a frame.
bool encodeNoise(FrameEncoder& encoder, const QString& output) {
    if (writeNoise(encoder, output, kNoiseFrames))
        return encoder.finish();
    encoder.cancel();
    return false;
}

}

TEST(VideoOverAFile, GoodExportReplacesIt) {
    const auto& tools = test::systemFfmpeg();
    if (!tools)
        GTEST_SKIP() << "no FFmpeg on this machine";
    for (const QString& name : test::namesToReplace(QStringLiteral(".mp4"))) {
        const test::OldFile old(name);
        FrameEncoder encoder(*tools);
        ASSERT_TRUE(encodeNoise(encoder, old.path())) << name.toStdString() << ": " << encoder.errorText().toStdString();
        const auto info = test::probeClip(*tools, old.path());
        ASSERT_TRUE(info) << name.toStdString();
        EXPECT_NEAR(info->duration, 1.0, 0.1);
        EXPECT_TRUE(old.alone()) << name.toStdString();
    }
}

TEST(VideoOverAFile, UnstartedFfmpegKeepsIt) {
    const test::OldFile old(QStringLiteral("old.mp4"));
    FfmpegTools tools;
    tools.ffmpeg = QDir(old.folder()).filePath(QStringLiteral("no such program"));
    tools.encoders = {QStringLiteral("libx264")};
    FrameEncoder encoder(tools);
    EXPECT_FALSE(encodeNoise(encoder, old.path()));
    EXPECT_TRUE(old.untouched());
    EXPECT_TRUE(old.alone());
}

#ifndef Q_OS_WIN
TEST(VideoOverAFile, CancelKeepsIt) {
    constexpr int kLooks = 500;  // 5 s in all for the stand-in to write its part, which takes some ms
    constexpr int kLookEveryMs = 10;
    for (const bool dropped : {false, true}) {  // cancelled, and only let go of
        QTemporaryDir programs;
        const test::StoppingFfmpeg ffmpeg(programs.path(), test::StoppingFfmpeg::kNeverEnds);
        const test::OldFile old(QStringLiteral("old.mp4"));
        {
            FrameEncoder encoder(ffmpeg.tools());
            // One frame, 12 kB: the stand-in reads none, and a pipe holds 64 kB before a write waits.
            ASSERT_TRUE(writeNoise(encoder, old.path(), 1)) << encoder.errorText().toStdString();
            for (int i = 0; i < kLooks && !ffmpeg.wrote(); ++i)
                QThread::msleep(kLookEveryMs);
            ASSERT_TRUE(ffmpeg.wrote());
            if (!dropped)
                encoder.cancel();
        }
        EXPECT_TRUE(old.untouched()) << dropped;
        EXPECT_TRUE(old.alone()) << dropped;
    }
}

TEST(VideoOverAFile, FailedFfmpegKeepsIt) {
    for (const char* stop : {test::StoppingFfmpeg::kFails, test::StoppingFfmpeg::kIsKilled}) {
        QTemporaryDir programs;
        const test::StoppingFfmpeg ffmpeg(programs.path(), stop);
        const test::OldFile old(QStringLiteral("old.mp4"));
        FrameEncoder encoder(ffmpeg.tools());
        EXPECT_FALSE(encodeNoise(encoder, old.path())) << stop;
        EXPECT_TRUE(ffmpeg.wrote()) << stop;
        EXPECT_TRUE(old.untouched()) << stop;
        EXPECT_TRUE(old.alone()) << stop;
    }
}

TEST(VideoOverAFile, FullDiskKeepsIt) {
    const auto& tools = test::systemFfmpeg();
    if (!tools)
        GTEST_SKIP() << "no FFmpeg on this machine";
    QTemporaryDir programs;
    const test::OldFile old(QStringLiteral("old.mp4"));
    FrameEncoder encoder(test::ffmpegOnAFullDisk(*tools, programs.path()));
    EXPECT_FALSE(encodeNoise(encoder, old.path()));
    EXPECT_TRUE(old.untouched());
    EXPECT_TRUE(old.alone());
}
#endif

TEST(SoundFilePlan, CutsAndPadsTheFileToThePicture) {
    const AudioPlan plan = soundFilePlan(QStringLiteral("/s/a.mp3"), 10.0, 4.0);
    ASSERT_EQ(plan.inputs, QStringList{QStringLiteral("/s/a.mp3")});
    EXPECT_EQ(plan.output, QStringLiteral("mix"));
    EXPECT_TRUE(plan.filterGraph.startsWith(QStringLiteral("[1:a]atrim=start=0:end=4.000000,")));
    EXPECT_TRUE(plan.filterGraph.contains(QStringLiteral("apad=whole_dur=4.000000,atrim=end=4.000000[mix]")));
    const AudioPlan shorter = soundFilePlan(QStringLiteral("/s/a.mp3"), 2.0, 4.0);
    EXPECT_TRUE(shorter.filterGraph.contains(QStringLiteral("atrim=start=0:end=2.000000,")));
    EXPECT_TRUE(soundFilePlan(QStringLiteral("/s/a.mp3"), 0.0, 4.0).isEmpty());
}

TEST(FfmpegInput, InputArgumentsHoldTheWhitelists) {
    EXPECT_EQ(inputArguments(QStringLiteral("pipe:0")), (QStringList{QStringLiteral("-protocol_whitelist"), QStringLiteral("file,pipe"),
                                                                     QStringLiteral("-i"), QStringLiteral("pipe:0")}));
    const QString url = mediaUrl(QStringLiteral("/v/a.mp4"));
    EXPECT_EQ(inputArguments(url, ffmpeg_input::kVideoFormats),
              (QStringList{QStringLiteral("-protocol_whitelist"), QStringLiteral("file,pipe"), QStringLiteral("-format_whitelist"),
                           QLatin1String(ffmpeg_input::kVideoFormats), QStringLiteral("-i"), url}));
    for (const char* formats : {ffmpeg_input::kVideoFormats, ffmpeg_input::kSoundFormats}) {
        const QStringList names = QString::fromLatin1(formats).split(QLatin1Char(','));
        for (const char* opensOtherFiles : {"hls", "concat", "image2", "dash"})
            EXPECT_FALSE(names.contains(QLatin1String(opensOtherFiles))) << formats;
    }
}

TEST(FfmpegInput, AddedVideosReadOnlyContainers) {
    VideoReference v;
    v.path = QStringLiteral("/v/a.mp4");
    v.sourceSize = QSize(64, 48);
    v.seconds = 1.0;
    const QStringList args = videoExtractArguments(v, QSize(64, 48), QStringLiteral("/cache"));
    EXPECT_EQ(valueOf(args, QStringLiteral("-protocol_whitelist")), QStringLiteral("file,pipe"));
    EXPECT_EQ(valueOf(args, QStringLiteral("-format_whitelist")), QLatin1String(ffmpeg_input::kVideoFormats));
    EXPECT_EQ(index(args, QStringLiteral("-format_whitelist")) + 2, index(args, QStringLiteral("-i")));
}

TEST(FfmpegInput, ExportSoundsReadOnlySounds) {
    EncodeSettings s;
    s.output = QStringLiteral("/out/a.mp4");
    s.size = QSize(64, 48);
    s.rate = {16, 1};
    AudioPlan audio;
    audio.inputs = {QStringLiteral("/clips/a.wav"), QStringLiteral("/clips/b.mp3")};
    audio.filterGraph = QStringLiteral("[1:a][2:a]amix=inputs=2[mix]");
    audio.output = QStringLiteral("mix");
    const QStringList args = encoderArguments(s, audio, QStringLiteral("libx264"));
    ASSERT_EQ(args.count(QStringLiteral("-i")), 3);
    EXPECT_EQ(args.count(QStringLiteral("-protocol_whitelist")), 3) << "the frames' pipe too";
    EXPECT_EQ(args.count(QLatin1String(ffmpeg_input::kSoundFormats)), 2) << "each clip read only as a sound";
}

#ifndef Q_OS_WIN
// Every FFmpeg and ffprobe call Doodlebold makes on a file, run with a stand-in that writes down its arguments: each "-i" comes
// after the protocol list, so none is read with FFmpeg's defaults.
TEST(FfmpegInput, EveryInputReadsLocalFilesOnly) {
    QTemporaryDir dir;
    const QString log = dir.filePath(QStringLiteral("calls.log"));
    const QString program = dir.filePath(QStringLiteral("ffmpeg"));
    {
        QFile f(program);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        // One write per call, so the estimate's calls on three threads don't mix their lines.
        f.write("#!/bin/sh\nline=$(printf '%s\\t' \"$@\")\nprintf '%s\\n' \"$line\" >> '" + log.toUtf8() + "'\nexit 0\n");
        f.close();
        f.setPermissions(f.permissions() | QFileDevice::ExeOwner | QFileDevice::ExeUser);
    }
    FfmpegTools tools;
    tools.ffmpeg = program;
    tools.ffprobe = program;
    tools.encoders = {QStringLiteral("libx264")};
    const QString file = dir.filePath(QStringLiteral("a.mp4"));
    VideoReference v;
    v.path = file;
    v.sourceSize = QSize(64, 48);
    v.seconds = 1.0;
    (void)probeVideo(tools, file);
    (void)probeSoundDuration(tools, file);
    (void)VideoFrames(v, QSize(64, 48), dir.filePath(QStringLiteral("cache"))).extract(tools, {});
    (void)estimateFrameCosts(tools, v, QSize(64, 48), {100});
    (void)extractVideoSound(tools, v);
    (void)DecodedSound::decode(tools, QByteArray("RIFF"), 1.0);
    const QSize size(64, 48);
    const auto picture = [size](int) {
        QImage white(size, QImage::Format_RGBA8888_Premultiplied);
        white.fill(Qt::white);
        return white;
    };
    Animation animation;
    EncodeSettings video;
    video.output = dir.filePath(QStringLiteral("b.mp4"));
    (void)exportAnimation(tools, planAnimationExport(animation, size), video, soundFilePlan(file, 1.0, 1.0), picture, {});
    GifExportPlan gif;
    gif.size = size;
    gif.pictures = {{0, 10}};
    (void)exportGif(tools, gif, {}, dir.filePath(QStringLiteral("a.gif")), dir.path(), picture, {});

    QFile calls(log);
    ASSERT_TRUE(calls.open(QIODevice::ReadOnly));
    int inputs = 0;
    for (const QByteArray& line : calls.readAll().split('\n')) {
        const QStringList args = QString::fromUtf8(line).split(QLatin1Char('\t'));
        bool listed = false;
        for (int i = 0; i < args.size(); ++i) {
            if (args[i] == QLatin1String("-protocol_whitelist"))
                listed = args.value(i + 1) == QLatin1String(ffmpeg_input::kProtocols);
            if (args[i] == QLatin1String("-i")) {
                EXPECT_TRUE(listed) << "an input read with the defaults: " << line.toStdString();
                listed = false;
                ++inputs;
            }
        }
    }
    // The probes 2, the pictures 1, the estimate's 3 samples, the sound 1, a clip's decoding 1, the export 2 (frames and sound), the
    // GIF's palette 1 and the GIF 2 (its pictures and the palette).
    EXPECT_EQ(inputs, 2 + 1 + 3 + 1 + 1 + 2 + 1 + 2);
}
#endif

// ms: FFmpeg writing or probing a one-second clip, well under a second here.
constexpr int kClipRunMs = 30000;

// A playlist names other files for FFmpeg to read. Add Video's "All files" can pick one; it is refused, though the video it names
// is read on its own. Without the demuxer list, ffprobe reads the playlist as a video.
TEST(FfmpegInput, AnM3u8PlaylistIsRefused) {
    const auto& tools = test::systemFfmpeg();
    if (!tools)
        GTEST_SKIP() << "no FFmpeg on this machine";
    QTemporaryDir dir;
    const QString segment = dir.filePath(QStringLiteral("part.ts"));
    ASSERT_TRUE(runProcess(tools->ffmpeg,
                           {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-f"), QStringLiteral("lavfi"),
                            QStringLiteral("-i"), QStringLiteral("testsrc=duration=1:size=64x48:rate=12"), QStringLiteral("-f"),
                            QStringLiteral("mpegts"), mediaUrl(segment)},
                           kClipRunMs)
                    .succeeded());
    const QString playlist = dir.filePath(QStringLiteral("list.m3u8"));
    QFile f(playlist);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write("#EXTM3U\n#EXT-X-TARGETDURATION:1\n#EXTINF:1,\npart.ts\n#EXT-X-ENDLIST\n");
    f.close();
    const ProcessOutput followed = runProcess(
        tools->ffprobe, {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-show_format"), mediaUrl(playlist)}, kClipRunMs);
    ASSERT_TRUE(followed.succeeded() && followed.out.contains("format_name=hls")) << "FFmpeg's defaults follow the playlist";

    EXPECT_TRUE(probeVideo(*tools, segment).ok());
    EXPECT_FALSE(probeVideo(*tools, playlist).ok());
    EXPECT_FALSE(probeSoundDuration(*tools, playlist).ok());
}
