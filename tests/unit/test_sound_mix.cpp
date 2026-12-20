#include "FfmpegTestSupport.h"

#include "core/animation/AnimationVideo.h"
#include "core/animation/SoundMix.h"

#include <QFile>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include <cmath>
#include <vector>

using namespace doodlebold;

namespace {

constexpr int kRate = DecodedSound::kRate;
constexpr int kChannels = DecodedSound::kChannels;
// Frames of rampSound: a fifth of a second, small enough that every frame's number is a 16-bit sample.
constexpr int kRampFrames = kRate / 5;

// Frame f of the sound holds f on the left and -f on the right, so a sample read back says which frame it came from.
std::shared_ptr<const DecodedSound> rampSound() {
    QByteArray samples;
    for (int f = 0; f < kRampFrames; ++f)
        for (const int v : {f, -f}) {
            const auto s = static_cast<qint16>(v);
            samples.append(reinterpret_cast<const char*>(&s), sizeof s);
        }
    return DecodedSound::fromSamples(samples);
}

// The next `frames` frames the mix gives, interleaved.
std::vector<qint16> pull(SoundMix& mix, int frames) {
    std::vector<qint16> out(std::size_t(frames) * kChannels);
    const qint64 bytes = qint64(out.size() * sizeof(qint16));
    EXPECT_EQ(mix.read(reinterpret_cast<char*>(out.data()), bytes), bytes);
    return out;
}

qint16 left(const std::vector<qint16>& mixed, int frame) {
    return mixed[std::size_t(frame) * kChannels];
}

qint16 right(const std::vector<qint16>& mixed, int frame) {
    return mixed[std::size_t(frame) * kChannels + 1];
}

}

TEST(SoundMix, SilentUntilPlayed) {
    SoundMix mix;
    for (const qint16 s : pull(mix, 100))
        EXPECT_EQ(s, 0);
}

TEST(SoundMix, AClipStartsAtItsPlace) {
    SoundMix mix;
    // Its played part from 0.1 s of the animation, played from the start.
    mix.play({{rampSound(), 0.1, 1.0, 0.0, 1.0}}, 0.0, 1.0);
    const std::vector<qint16> mixed = pull(mix, kRate / 10 + 10);
    EXPECT_EQ(left(mixed, kRate / 10 - 1), 0);
    for (int f = 0; f < 10; ++f) {
        EXPECT_EQ(left(mixed, kRate / 10 + f), f);
        EXPECT_EQ(right(mixed, kRate / 10 + f), -f);
    }
}

TEST(SoundMix, PlayFromMidClipSkipsIn) {
    SoundMix mix;
    // 0.05 s trimmed from its start; the animation played from 0.025 s into the clip.
    constexpr double kTrim = 0.05;
    constexpr double kInto = 0.025;
    mix.play({{rampSound(), 0.0, 1.0, kTrim, 1.0}}, kInto, 1.0);
    const std::vector<qint16> mixed = pull(mix, 4);
    EXPECT_EQ(left(mixed, 0), int((kTrim + kInto) * kRate));
    EXPECT_EQ(left(mixed, 3), int((kTrim + kInto) * kRate) + 3);
}

TEST(SoundMix, GainAndTrimmedEndHold) {
    SoundMix mix;
    constexpr double kEnd = 0.1;  // s: trimmed before the sound's own end
    mix.play({{rampSound(), 0.0, kEnd, 0.0, 0.5}}, 0.0, 1.0);
    const std::vector<qint16> mixed = pull(mix, kRampFrames);
    EXPECT_EQ(left(mixed, 1000), 500);
    EXPECT_EQ(left(mixed, int(kEnd * kRate) - 2), (int(kEnd * kRate) - 2) / 2);  // an even frame: no half to round
    EXPECT_NE(left(mixed, int(kEnd * kRate) - 1), 0);
    EXPECT_EQ(left(mixed, int(kEnd * kRate)), 0);
    mix.setClips({{rampSound(), 0.0, kEnd, 0.0, 1.0}});  // the track's volume turned up: at once, the playhead going on
    EXPECT_EQ(left(pull(mix, 1), 0), 0) << "past its end";
}

TEST(SoundMix, FasterPlaysTheSoundFaster) {
    SoundMix mix;
    mix.play({{rampSound(), 0.0, 1.0, 0.0, 1.0}}, 0.0, 2.0);
    const std::vector<qint16> mixed = pull(mix, 100);
    EXPECT_EQ(left(mixed, 50), 100);
    mix.play({{rampSound(), 0.0, 1.0, 0.0, 1.0}}, 0.0, 0.5);
    EXPECT_EQ(left(pull(mix, 4), 3), 2) << "half-way between frames 1 and 2, rounded";
}

TEST(SoundMix, ClipsAddAndAreHeld) {
    SoundMix mix;
    QByteArray loud;
    for (int i = 0; i < kRate * kChannels / 10; ++i) {
        const qint16 s = std::numeric_limits<qint16>::max();
        loud.append(reinterpret_cast<const char*>(&s), sizeof s);
    }
    const auto sound = DecodedSound::fromSamples(loud);
    mix.play({{sound, 0.0, 1.0, 0.0, 1.0}, {rampSound(), 0.0, 1.0, 0.0, 1.0}}, 0.0, 1.0);
    const std::vector<qint16> mixed = pull(mix, 2000);
    EXPECT_EQ(left(mixed, 1000), std::numeric_limits<qint16>::max()) << "held to 16 bits";
    EXPECT_EQ(right(mixed, 1000), std::numeric_limits<qint16>::max() - 1000);
    mix.stop();
    EXPECT_EQ(left(pull(mix, 1), 0), 0);
}

namespace {

// ms: FFmpeg writing or decoding a second of sound, well under a second here.
constexpr int kSoundRunMs = 30000;

// A second of sound as `file`, its first half silent and its second a loud tone: in a format FFmpeg reads by its content.
bool writeHalfLoud(const FfmpegTools& tools, const QString& file, const QString& format) {
    return runProcess(tools.ffmpeg,
                      {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-y"), QStringLiteral("-f"), QStringLiteral("lavfi"),
                       QStringLiteral("-i"), QStringLiteral("aevalsrc=exprs='if(lt(t,0.5),0,0.9*sin(2*PI*440*t))':s=44100:d=1"),
                       QStringLiteral("-f"), format, mediaUrl(file)},
                      kSoundRunMs)
        .succeeded();
}

QByteArray bytesOf(const QString& file) {
    QFile f(file);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

}

// The clip's bytes become 48 kHz stereo samples, whatever its format, and its waveform is measured from them.
TEST(DecodedSound, AClipDecodesToSamples) {
    const auto& tools = test::systemFfmpeg();
    if (!tools)
        GTEST_SKIP() << "no FFmpeg on this machine";
    QTemporaryDir dir;
    // Peaks, of 255: silence 0; the mono tone 0.9 of full scale, made stereo by FFmpeg at -3 dB a side (as Export Video's mix
    // makes it), 162, and 154 to 164 back from the lossy formats.
    constexpr int kQuiet = 5;
    constexpr int kLoud = 120;
    // Add Sound's types, and sounds "All files" may have added to an earlier file's clips.
    for (const char* format : {"wav", "mp3", "flac", "ogg", "matroska", "aiff"}) {
        const QString file = dir.filePath(QStringLiteral("a.") + QLatin1String(format));
        ASSERT_TRUE(writeHalfLoud(*tools, file, QLatin1String(format)));
        const auto decoded = DecodedSound::decode(*tools, bytesOf(file), 1.0);
        ASSERT_TRUE(decoded.ok()) << format;
        const DecodedSound& sound = *decoded.value();
        EXPECT_NEAR(double(sound.frames()) / kRate, 1.0, 0.06) << format;  // MP3 and Ogg pad their frames
        EXPECT_LT(sound.peaks().loudest(0.1, 0.4), kQuiet) << format;
        EXPECT_GT(sound.peaks().loudest(0.6, 0.9), kLoud) << format;
    }
}

TEST(DecodedSound, DecodesNoMoreThanItsLength) {
    const auto& tools = test::systemFfmpeg();
    if (!tools)
        GTEST_SKIP() << "no FFmpeg on this machine";
    QTemporaryDir dir;
    const QString file = dir.filePath(QStringLiteral("a.wav"));
    ASSERT_TRUE(writeHalfLoud(*tools, file, QStringLiteral("wav")));
    const auto decoded = DecodedSound::decode(*tools, bytesOf(file), 0.25);
    ASSERT_TRUE(decoded.ok());
    EXPECT_EQ(decoded.value()->frames(), kRate / 4);
}

// A clip's bytes may be a playlist, and its name in the file "x.m3u8". It is decoded only as a sound, whatever it is called, so
// the files a playlist names are never read; FFmpeg's defaults read one named so.
TEST(DecodedSound, AnM3u8ClipIsNotAPlaylist) {
    const auto& tools = test::systemFfmpeg();
    if (!tools)
        GTEST_SKIP() << "no FFmpeg on this machine";
    QTemporaryDir dir;
    const QString segment = dir.filePath(QStringLiteral("part.ts"));
    ASSERT_TRUE(writeHalfLoud(*tools, segment, QStringLiteral("mpegts")));
    const QByteArray playlist = "#EXTM3U\n#EXT-X-TARGETDURATION:1\n#EXTINF:1,\n" + mediaUrl(segment).toUtf8() + "\n#EXT-X-ENDLIST\n";
    const QString named = dir.filePath(QStringLiteral("x.m3u8"));
    QFile f(named);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly) && f.write(playlist) == playlist.size());
    f.close();
    ASSERT_TRUE(runProcess(tools->ffmpeg,
                           {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-i"), mediaUrl(named), QStringLiteral("-f"),
                            QStringLiteral("null"), QStringLiteral("-")},
                           kSoundRunMs)
                    .succeeded())
        << "FFmpeg's defaults follow the playlist";

    EXPECT_FALSE(DecodedSound::decode(*tools, playlist, 1.0).ok());
}
