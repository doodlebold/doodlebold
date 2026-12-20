#include "core/animation/SoundMix.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace doodlebold {

namespace {

constexpr int kChannels = DecodedSound::kChannels;
constexpr qint64 kFrameBytes = qint64(sizeof(qint16)) * kChannels;
// Bytes the mix says it has ready: a second's worth. It never runs dry while it plays (silence where no clip plays), and an
// output asks for no more than its own buffer whatever this says.
constexpr qint64 kReadyBytes = qint64(DecodedSound::kRate) * kFrameBytes;

// The clip's sample on `channel` at frame `position` of its sound, between whole frames by a straight line (a speed other than 1
// lands between them); 0 past its end.
double sampleAt(const DecodedSound& sound, double position, int channel) {
    const qint64 frame = static_cast<qint64>(std::floor(position));
    if (frame < 0 || frame >= sound.frames())
        return 0.0;
    const std::span<const qint16> s = sound.samples();
    const double here = s[std::size_t(frame * kChannels + channel)];
    if (frame + 1 >= sound.frames())
        return here;
    const double next = s[std::size_t((frame + 1) * kChannels + channel)];
    return here + (next - here) * (position - double(frame));
}

}

SoundMix::SoundMix() {
    open(QIODevice::ReadOnly | QIODevice::Unbuffered);  // each pull mixes what plays now, with nothing read ahead
}

void SoundMix::play(std::vector<Clip> clips, double fromSeconds, double speed) {
    const std::lock_guard hold(m_lock);
    m_clips = std::move(clips);
    m_from = fromSeconds;
    m_speed = speed;
    m_pulled = 0;
    m_playing = true;
}

void SoundMix::setClips(std::vector<Clip> clips) {
    const std::lock_guard hold(m_lock);
    m_clips = std::move(clips);
}

void SoundMix::stop() {
    const std::lock_guard hold(m_lock);
    m_playing = false;
    m_clips.clear();
}

bool SoundMix::isPlaying() const {
    const std::lock_guard hold(m_lock);
    return m_playing;
}

qint64 SoundMix::bytesAvailable() const {
    return kReadyBytes + QIODevice::bytesAvailable();
}

// Frame k pulled since play() is the animation's at m_from + k × speed / kRate; each clip heard then adds its sound at that
// point, as loud as its gain, and the sum is held to 16 bits.
qint64 SoundMix::readData(char* data, qint64 maxSize) {
    const qint64 frames = maxSize / kFrameBytes;
    auto* out = reinterpret_cast<qint16*>(data);
    const std::lock_guard hold(m_lock);
    for (qint64 i = 0; i < frames; ++i) {
        double mixed[kChannels] = {};
        if (m_playing) {
            const double now = m_from + double(m_pulled + i) * m_speed / DecodedSound::kRate;
            for (const Clip& clip : m_clips) {
                if (!clip.sound || now < clip.start || now >= clip.end)
                    continue;
                const double position = (clip.trimStart + now - clip.start) * DecodedSound::kRate;
                for (int c = 0; c < kChannels; ++c)
                    mixed[c] += clip.gain * sampleAt(*clip.sound, position, c);
            }
        }
        for (int c = 0; c < kChannels; ++c)
            out[i * kChannels + c] = static_cast<qint16>(
                std::lround(std::clamp(mixed[c], double(std::numeric_limits<qint16>::min()), double(std::numeric_limits<qint16>::max()))));
    }
    if (m_playing)
        m_pulled += frames;
    return frames * kFrameBytes;
}

}
