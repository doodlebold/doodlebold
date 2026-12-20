#pragma once

#include "core/animation/Animation.h"
#include "core/animation/SoundMix.h"

#include <QElapsedTimer>

#include <functional>
#include <memory>
#include <vector>

class QIODevice;

namespace doodlebold {

// Where the mix is played: the system's sound output, or a test's stand-in.
class SoundOutput {
public:
    virtual ~SoundOutput() = default;
    // Starts pulling from `mix` (DecodedSound's format), from the next sample it gives.
    virtual void start(QIODevice* mix) = 0;
    virtual void stop() = 0;
};

// Plays the sound clips with the animation, each from its place, mixed into one stream on the system's sound output (Qt
// Multimedia's QAudioSink). A clip plays from its samples as the external FFmpeg decoded them (DecodedSound), which `source`
// gives once ready: none of a clip is demuxed or decoded inside Doodlebold. A build without Qt Multimedia plays the animation
// silently; the clips are still saved and exported.
class SoundPlayback {
public:
    // A clip's decoded sound, or nullptr while it is decoded or when it can't be (asking starts its decoding).
    using SoundSource = std::function<std::shared_ptr<const DecodedSound>(const SoundClip& clip)>;
    using OutputMaker = std::function<std::unique_ptr<SoundOutput>()>;

    explicit SoundPlayback(SoundSource source);
    ~SoundPlayback();
    SoundPlayback(const SoundPlayback&) = delete;
    SoundPlayback& operator=(const SoundPlayback&) = delete;

    static bool isAvailable();
    // For tests: outputs made from now on come from `make` (nullptr: none).
    void setOutputMaker(OutputMaker make);
    // Gets the clips ready ahead of Play: each one's decoding started, and the output opened once one has samples (the first
    // output starts Qt Multimedia, which took half a second to a second on the window's thread at the first Play), so that Play
    // only starts it. With no clips the output goes.
    void prepare(const std::vector<SoundClip>& clips);
    // Starts every clip that is heard from `fromBeat` on, at its place, each as loud as its gain (0 … 1 of its file,
    // Animation::gainOf; the same count as the clips), `speed` times as fast as the animation's rate (TimelineView::speed; the
    // pitch follows). A clip still decoding comes in at its place once ready (soundsReady).
    void play(const std::vector<SoundClip>& clips, const std::vector<double>& gains, double fps, int fromBeat, double speed = 1.0);
    // A track's volume changed while playing: the clips follow at once.
    void setGains(const std::vector<SoundClip>& clips, const std::vector<double>& gains);
    // A clip's sound has been decoded: the output is opened ahead of Play, and while playing the clip comes in at its place.
    void soundsReady();
    void stop();
    // The clips the last play() was given, until stop() (with or without Qt Multimedia).
    const std::vector<int>& playing() const { return m_playing; }
    // How many outputs have been opened, for tests (none without Qt Multimedia, unless a test gives its own).
    int outputsMade() const { return m_outputsMade; }

private:
    std::vector<SoundMix::Clip> mixed() const;
    void openOutput();
    void startOutput();

    SoundSource m_source;
    OutputMaker m_makeOutput;
    SoundMix m_mix;
    std::unique_ptr<SoundOutput> m_output;
    bool m_outputStarted = false;
    int m_outputsMade = 0;
    std::vector<int> m_playing;
    // What the last play() was given, for setGains and soundsReady.
    std::vector<SoundClip> m_clips;
    std::vector<double> m_gains;
    double m_fps = 0.0;
    double m_from = 0.0;  // s of the animation at play()
    double m_speed = 1.0;
    QElapsedTimer m_clock;  // since play(): an output started later starts the mix where the animation is by then
};

}
