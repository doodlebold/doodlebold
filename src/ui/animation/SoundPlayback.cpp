#include "ui/animation/SoundPlayback.h"

#ifdef DOODLEBOLD_HAS_MULTIMEDIA
#include <QAudioDevice>
#include <QAudioFormat>
#include <QAudioSink>
#include <QMediaDevices>
#endif

#include <algorithm>

namespace doodlebold {

namespace {

#ifdef DOODLEBOLD_HAS_MULTIMEDIA
// Qt Multimedia loads its FFmpeg backend with the first sound output, and the backend looks for hardware video decoders and
// encoders as it starts: 520 to 550 ms on the window's thread here, against 68 ms without (a QAudioSink made both ways,
// 2026-12-20). Only raw samples are played through it, so it looks for none, unless they were asked for.
void startWithoutVideoHardware() {
    for (const char* name : {"QT_FFMPEG_DECODING_HW_DEVICE_TYPES", "QT_FFMPEG_ENCODING_HW_DEVICE_TYPES"})
        if (!qEnvironmentVariableIsSet(name))
            qputenv(name, ",");
}

// The system's default sound output, through Qt Multimedia's QAudioSink, playing raw samples: no file and no decoder.
class SystemOutput : public SoundOutput {
public:
    explicit SystemOutput(const QAudioDevice& device) : m_sink(device, format()) {}
    void start(QIODevice* mix) override { m_sink.start(mix); }
    void stop() override { m_sink.stop(); }

private:
    static QAudioFormat format() {
        QAudioFormat f;
        f.setSampleRate(DecodedSound::kRate);
        f.setChannelCount(DecodedSound::kChannels);
        f.setSampleFormat(QAudioFormat::Int16);
        return f;
    }
    QAudioSink m_sink;
};
#endif

// None where there is no sound output, or no Qt Multimedia.
std::unique_ptr<SoundOutput> systemOutput() {
#ifdef DOODLEBOLD_HAS_MULTIMEDIA
    const QAudioDevice device = QMediaDevices::defaultAudioOutput();
    if (!device.isNull())
        return std::make_unique<SystemOutput>(device);
#endif
    return nullptr;
}

}

SoundPlayback::SoundPlayback(SoundSource source) : m_source(std::move(source)), m_makeOutput(systemOutput) {
#ifdef DOODLEBOLD_HAS_MULTIMEDIA
    startWithoutVideoHardware();
#endif
}

SoundPlayback::~SoundPlayback() {
    stop();
}

bool SoundPlayback::isAvailable() {
#ifdef DOODLEBOLD_HAS_MULTIMEDIA
    return true;
#else
    return false;
#endif
}

void SoundPlayback::setOutputMaker(OutputMaker make) {
    m_makeOutput = std::move(make);
}

void SoundPlayback::prepare(const std::vector<SoundClip>& clips) {
    if (!m_playing.empty())
        return;  // Play gets ready what it plays
    if (clips.empty()) {
        m_output = nullptr;
        return;
    }
    bool decoded = false;
    for (const SoundClip& clip : clips)
        decoded = m_source(clip) != nullptr || decoded;
    if (decoded)
        openOutput();
}

// Only for a clip with samples: without FFmpeg no clip has any, and Qt Multimedia is never started.
void SoundPlayback::openOutput() {
    if (!m_output && (m_output = m_makeOutput()))
        ++m_outputsMade;
}

// Times: a clip's start and end are the animation's seconds; SoundMix runs them `speed` times as fast.
std::vector<SoundMix::Clip> SoundPlayback::mixed() const {
    std::vector<SoundMix::Clip> out;
    for (std::size_t i = 0; i < m_clips.size(); ++i) {
        const SoundClip& clip = m_clips[i];
        std::shared_ptr<const DecodedSound> sound = clip.data ? m_source(clip) : nullptr;
        if (!sound)
            continue;
        const double start = clip.startSeconds(m_fps);
        // A file may hold a clip of no length: it plays to its sound's end, as it did before clips were decoded.
        const double end =
            clip.seconds > 0.0 ? clip.endSeconds(m_fps) : start + double(sound->frames()) / DecodedSound::kRate - clip.trimStart;
        out.push_back({std::move(sound), start, end, clip.trimStart, i < m_gains.size() ? m_gains[i] : 1.0});
    }
    return out;
}

// Only once a clip has its sound: a play of clips still decoding, or never decodable, opens no stream. The mix starts where the
// animation is now, so a clip decoded after Play is heard in step with it.
void SoundPlayback::startOutput() {
    if (m_outputStarted)
        return;
    std::vector<SoundMix::Clip> clips = mixed();
    if (clips.empty())
        return;
    openOutput();
    if (!m_output)
        return;
    constexpr double kNsPerSecond = 1e9;
    m_mix.play(std::move(clips), m_from + m_speed * double(m_clock.nsecsElapsed()) / kNsPerSecond, m_speed);
    m_output->start(&m_mix);
    m_outputStarted = true;
}

void SoundPlayback::play(const std::vector<SoundClip>& clips, const std::vector<double>& gains, double fps, int fromBeat, double speed) {
    stop();
    m_clips = clips;
    m_gains = gains;
    m_fps = fps;
    m_from = fromBeat / fps;
    m_speed = speed;
    m_clock.start();
    for (const SoundClip& c : clips)
        m_playing.push_back(c.id);
    startOutput();
}

void SoundPlayback::setGains(const std::vector<SoundClip>& clips, const std::vector<double>& gains) {
    if (m_playing.empty())
        return;
    m_clips = clips;
    m_gains = gains;
    m_mix.setClips(mixed());
}

void SoundPlayback::soundsReady() {
    if (m_playing.empty()) {
        openOutput();  // ready ahead of Play
        return;
    }
    m_mix.setClips(mixed());
    startOutput();
}

// The output stays open for the next Play.
void SoundPlayback::stop() {
    m_playing.clear();
    m_clips.clear();
    m_gains.clear();
    m_mix.stop();
    if (m_outputStarted && m_output)
        m_output->stop();
    m_outputStarted = false;
}
}
