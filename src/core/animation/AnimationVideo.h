#pragma once

#include "core/animation/Animation.h"
#include "core/ffmpeg/Ffmpeg.h"
#include "core/ffmpeg/FrameEncoder.h"
#include "core/util/Result.h"

#include <QFile>
#include <QImage>
#include <QSize>
#include <QString>
#include <QTemporaryDir>

#include <functional>
#include <list>
#include <memory>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

namespace doodlebold {

// What FFmpeg says about a video file.
struct VideoInfo {
    QSize size;
    double fps = 0.0;
    double seconds = 0.0;
    bool hasSound = false;
};
Result<VideoInfo, QString> probeVideo(const FfmpegTools& tools, const QString& file);
// The size a picture of `source` has fitted into `box`, keeping its shape.
QSize fittedSize(const QSize& source, const QSize& box);

// `done` of `total` steps; return false to cancel.
using VideoProgress = std::function<bool(int done, int total)>;

// A video's pictures at the timeline's rate, fitted into the canvas, cached on disk as JPEG (or PNG for "Lossless") in a
// folder of their own; only a few near the frame drawn on are kept in memory. The video file isn't changed.
class VideoFrames {
public:
    VideoFrames(VideoReference video, QSize canvas, QString cacheRoot);

    static QString defaultCacheRoot();
    QString folder() const;  // depends on the file, its time stamp, the rate, the canvas size and the picture format
    bool isCached() const;
    // Blocking: run it on a worker thread. Writes every picture into folder().
    Result<int, QString> extract(const FfmpegTools& tools, const VideoProgress& progress) const;
    // Picture `index` on a transparent canvas-sized image, or a null image when there is none (-1, or past the end).
    QImage picture(int index);
    QString picturePath(int index) const;
    const VideoReference& video() const { return m_video; }
    QSize canvas() const { return m_canvas; }

    static constexpr int kMemoryPictures = 8;

private:
    VideoReference m_video;
    QSize m_canvas;
    QString m_root;
    std::list<std::pair<int, QImage>> m_recent;  // most recently used first
};

// The size a video's pictures are read at: fitted into the canvas, at the video's `scale`.
QSize pictureSize(const VideoReference& video, const QSize& canvas);
// A picture as a frame holds it: on a transparent canvas-sized image, fitted into it and centred (scaled up, if it was read
// smaller).
QImage pictureOnCanvas(const QImage& picture, const QSize& canvas);

// What a frame of an imported video takes on disk, in bytes: packed in the frame store while the canvas is open, and in its
// saved file.
// The file's is at most that: tiles repeated from frame to frame (a still camera's background) are stored once (SameAs).
struct FrameCost {
    double storeBytes = 0;
    double fileBytes = 0;
};
// A frame's cost at each of the scales asked for, for each way the cache keeps the pictures.
struct FrameCosts {
    std::vector<FrameCost> jpeg;
    std::vector<FrameCost> lossless;
};
// Add Video's estimate, at each of `scales` (percent, VideoReference::scale): the mean over a few of the video's own pictures,
// spread over its length, read as its cache would hold them and packed as the store and a file pack them, a share of each
// picture's tiles spread over it. How small a picture packs depends on the video (a grainy one's take several times what a clean
// one's do) and on its size, so no one figure per pixel would do. Blocking, 1.8 s for a 1080p video and 2.7 s on a 4K canvas
// (FFmpeg reading the pictures, then packing them): Add Video runs it as its dialog opens.
// One picture's cost as a frame of `canvas`: on the canvas as a frame holds it, a share of its tiles packed as the store and a file
// pack them. What estimateFrameCosts measures each of a video's sampled pictures with (a GIF's too, estimateGifFrameCosts).
FrameCost pictureFrameCost(const QImage& picture, const QSize& canvas);
Result<FrameCosts, QString> estimateFrameCosts(const FfmpegTools& tools, const VideoReference& video, const QSize& canvas,
                                               const std::vector<int>& scales);
// The FFmpeg arguments that write a video's pictures at `fps` (every `step`-th of them), at pictureSize in `box`, as numbered
// files in `folder`; of its spliced part only, when it is spliced.
QStringList videoExtractArguments(const VideoReference& video, const QSize& box, const QString& folder);
// The video's sound as a 48 kHz stereo WAV file's bytes, to keep as a sound clip: of `video.path`, cut to its spliced part when it
// is spliced.
Result<QByteArray, QString> extractVideoSound(const FfmpegTools& tools, const VideoReference& video);

// A sound's loudness over time, for the timeline's waveform: the loudest sample of every 1/kPerSecond s, as 0 … 255.
struct SoundPeaks {
    static constexpr int kPerSecond = 100;
    std::vector<quint8> peaks;

    // The loudest of the peaks from `from` to `to` seconds into the file (at least the one at `from`); 0 past the end.
    quint8 loudest(double from, double to) const;
};
// From 16-bit mono samples at `rate` Hz (interleaved channels count as a rate that many times higher).
SoundPeaks peaksOf(const QByteArray& samples, int rate);

// A sound clip decoded once by the external FFmpeg, for its waveform and for playing it: 16-bit samples at kRate, kChannels
// interleaved. Nothing of a clip is demuxed or decoded inside Doodlebold. A decoded clip is kept in a file of its own in an
// owner-only temporary folder, mapped rather than read, so a long clip takes no heap.
class DecodedSound {
public:
    static constexpr int kRate = 48000;  // Hz: as extractVideoSound and Export Video's mix
    static constexpr int kChannels = 2;
    // s: the most of a clip decoded. A clip's length is its file's claim and a small file can decode to hours of samples; an hour
    // is 660 MiB of them, longer than any clip an animation plays.
    static constexpr double kLongestSeconds = 60.0 * 60.0;

    // The clip's bytes decoded as a sound (ffmpeg_input::kSoundFormats, the type found from the bytes, never from a name), its
    // first `seconds` (at most kLongestSeconds; that for a length that isn't a positive number, which a file may hold). Blocking:
    // run it on a worker thread.
    static Result<std::shared_ptr<const DecodedSound>, QString> decode(const FfmpegTools& tools, const QByteArray& data, double seconds);
    // Samples already in this format, held in memory: a test's.
    static std::shared_ptr<const DecodedSound> fromSamples(const QByteArray& samples);

    std::span<const qint16> samples() const { return m_samples; }
    qsizetype frames() const { return qsizetype(m_samples.size()) / kChannels; }
    const SoundPeaks& peaks() const { return m_peaks; }

private:
    DecodedSound() = default;
    void take(const uchar* bytes, qint64 size);

    std::unique_ptr<QTemporaryDir> m_dir;  // the decoded file's; outlives m_file
    std::unique_ptr<QFile> m_file;         // mapped while it lives
    QByteArray m_held;                     // fromSamples's
    std::span<const qint16> m_samples;
    SoundPeaks m_peaks;
};

// Export Video: every frame of the animation, each held for its beats, at the animation's rate; the sound clips mixed in at
// their places. `soundFolder` is where the clips' files are written for FFmpeg to read.
struct AnimationExportPlan {
    QSize size;
    FrameRate rate;
    std::vector<int> beats;  // for each beat, the beat whose picture it shows (the first of a run showing the same frames)
    // The same for the pictures composed (exportAnimation), whose runs are longer: beats that differ only in which empty frame of a
    // track they show look the same, so an empty track with a frame a beat over a held drawing composes nothing more. Apart from
    // `beats`, which a GIF's pictures are made from (planGifExport): there a longer run would change the file.
    std::vector<int> pictures;
    Animation animation;  // what the beats show, for telling a picture that comes back (a loop's copied frames) from a new one
    double seconds() const { return rate.fps() > 0 ? double(beats.size()) / rate.fps() : 0.0; }
};
AnimationExportPlan planAnimationExport(const Animation& animation, const QSize& canvas);

// Tells beats of an animation whose picture comes back (a loop's copied frames, a block's repeats) from new ones, for exports that
// use a picture again only where composing it would give the same bytes. The animation must outlive it: it holds the frames.
class BeatLooks {
public:
    explicit BeatLooks(const Animation& animation) : m_animation(animation) {}
    // The same number for beats that look alike, and seldom for others: from a few of their pixels, to find the ones to compare.
    std::uint64_t glanceAt(int beat);
    // Whether the two look alike: every layer they show compared whole.
    bool same(int a, int b) const;
    // Whether a frame it shows couldn't be read whole: a picture of it is not to be used again, as a later read may bring back what
    // is missing. Known once the beat has been composed.
    bool damaged(int beat) const;

private:
    std::uint64_t glanceOf(const FrameHandle& handle);

    const Animation& m_animation;
    // A frame's glance, worked out once: a loop shows it again and again, and the frame store may have let go of it since.
    std::unordered_map<const FrameLayers*, std::uint64_t> m_glances;
};
FrameRate frameRateOf(double fps);
// The mix of the clips, each delayed to its start, as loud as its gain (0 … 1 of its file, Animation::gainOf; the same count
// as the clips), and cut at the end of the animation. Writes the clips' files into folder.
AudioPlan soundClipsPlan(const std::vector<SoundClip>& clips, const std::vector<double>& gains, double fps, double seconds,
                         const QString& folder);

struct AnimationExportResult {
    bool ok = false;
    bool cancelled = false;
    QString error;
};
// Bytes of finished pictures an export keeps in case they come back (exportAnimation): 256 MB, 32 pictures at 1080p or 8 at 4K, so
// a loop of 20 to 30 drawings repeated by copying it is composed once at 1080p; of a longer one, that many are. 512 MB was tried:
// more memory, for loops that are rarely so long.
inline constexpr qint64 kKeptPictureBytes = qint64(256) << 20;
// Blocking: run it on a worker thread. `picture` gives frame i as the canvas shows it without onion skins, for beats in order. It is
// asked once for beats that look the same, one after another or, while `keptBytes` of pictures last, coming back later; every beat is
// still sent to FFmpeg.
AnimationExportResult exportAnimation(const FfmpegTools& tools, const AnimationExportPlan& plan, EncodeSettings settings,
                                      const AudioPlan& audio, const std::function<QImage(int frame)>& picture,
                                      const VideoProgress& progress, qint64 keptBytes = kKeptPictureBytes);

}
