#pragma once

#include "core/animation/AnimationVideo.h"

#include <QIODevice>

#include <memory>
#include <mutex>
#include <vector>

namespace doodlebold {

// The sound clips playing with the animation, mixed into one stream in DecodedSound's format (16-bit, kRate, kChannels), which a
// sound output pulls as it plays. The output may pull on a thread of its own while the window's thread changes what plays, so
// every change and every pull holds a lock.
class SoundMix : public QIODevice {
public:
    struct Clip {
        std::shared_ptr<const DecodedSound> sound;
        double start = 0.0;      // s of the animation where its played part starts
        double end = 0.0;        // s of the animation where it stops (its trimmed end, or the sound's)
        double trimStart = 0.0;  // s into the sound where its played part starts
        double gain = 1.0;       // 0 … 1 of the sound
    };

    // Opened for reading, at rest (silent) until play().
    SoundMix();

    // Plays `clips` from `fromSeconds` of the animation, `speed` times as fast as it (its pitch with it): the next sample pulled is
    // the animation's at `fromSeconds`.
    void play(std::vector<Clip> clips, double fromSeconds, double speed);
    // What plays changes while the playhead goes on: a track's volume, a clip decoded since play().
    void setClips(std::vector<Clip> clips);
    void stop();
    bool isPlaying() const;

    bool isSequential() const override { return true; }
    qint64 bytesAvailable() const override;

protected:
    qint64 readData(char* data, qint64 maxSize) override;
    qint64 writeData(const char*, qint64) override { return -1; }

private:
    mutable std::mutex m_lock;
    std::vector<Clip> m_clips;
    bool m_playing = false;
    double m_from = 0.0;  // s of the animation at the first frame pulled since play()
    double m_speed = 1.0;
    qint64 m_pulled = 0;  // frames pulled since play()
};

}
