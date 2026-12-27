#pragma once

#include "core/animation/Animation.h"
#include "core/animation/AnimationVideo.h"
#include "core/ffmpeg/Ffmpeg.h"
#include "core/util/Result.h"

#include <QImage>
#include <QSize>
#include <QString>

#include <functional>
#include <memory>
#include <vector>

namespace doodlebold {

// ---- Opening a GIF (New from File, File › Open, Add Video): its pictures composed whole, as browsers show them, then made frames
// as a video's pictures are.

// What the dialog tells before a GIF's pictures become frames.
struct GifInfo {
    QSize size;
    std::vector<int> delaysMs;  // each picture's, as Qt reads them (0 and 1/100 s read as 100 ms, as browsers show them)
    int loopCount = 0;          // QImageReader::loopCount: -1 forever, 0 played once, n repeated n times more

    int pictureCount() const { return static_cast<int>(delaysMs.size()); }
    int totalMs() const;
    double seconds() const;
    bool loops() const { return loopCount != 0; }
};

// How many pictures the file at `path` has if it is a GIF (by its content, not its name), else 0. Reads no picture.
int gifPictureCount(const QString& path);
// Every picture read once, for its delay: what the dialog shows.
Result<GifInfo, QString> readGifInfo(const QString& path);

// The GIF's own rate: a beat as long as its shortest delay, within the timeline's rates. Where delays one hundredth longer than the
// shortest come too, they count as the same beat (a rate whose beat isn't whole hundredths alternates them): the beat is their
// mean, and a rate within a quarter of a whole one is taken as it.
double gifFrameRate(const GifInfo& info);
// The GIF at `fps`, as a video is read at a rate: its length kept, as many beats as fit in it (VideoReference::beatCount), each the
// picture showing at the beat's middle. Below the GIF's own rate pictures are skipped, above it they repeat.
std::vector<int> gifBeatPictures(const GifInfo& info, double fps);
// How many of the GIF's pictures no beat shows at `fps`.
int gifPicturesSkipped(const GifInfo& info, double fps);
// The frames the GIF makes at `fps`: a picture on several beats in a row (a long delay, or a rate above the GIF's own) is one frame
// held for them (decided 2026-12-15), split only past a hold's longest (AnimationFrame::kMaxHold).
struct GifFrame {
    int picture = 0;
    int hold = 1;
};
std::vector<GifFrame> gifFrames(const GifInfo& info, double fps);

// A GIF's pictures, whole: composed as browsers show them (an area cleared to the background, and what a partial first picture
// leaves, come out clear), or by Qt's reader alone where the file's blocks can't be followed. Read forward only, one at a time.
class GifPictureReader {
public:
    GifPictureReader(const QString& path, const GifInfo& info);
    ~GifPictureReader();
    GifPictureReader(const GifPictureReader&) = delete;
    GifPictureReader& operator=(const GifPictureReader&) = delete;
    // Picture `index` (from 0), at the GIF's size; null past the last. Indices are asked for in order, a repeat costing nothing.
    QImage picture(int index);

private:
    struct Reading;
    std::unique_ptr<Reading> m_reading;
};

// What a frame of the GIF's pictures takes on disk, at each of `scales` (percent, VideoReference::scale), fitted into `canvas`: as
// Add Video's estimate for a video (estimateFrameCosts), from a few of the GIF's own pictures; jpeg and lossless the same, as a
// GIF's pictures aren't cached. Blocking.
FrameCosts estimateGifFrameCosts(const QString& path, const GifInfo& info, const QSize& canvas, const std::vector<int>& scales);

// ---- Export GIF: the frames' pictures written as PNG files, a palette made from them, then the GIF, by FFmpeg.

enum class GifLoop {
    Forever,
    Once,
    Times,  // GifExportSettings::times plays in all
};

struct GifExportSettings {
    // The play counts Times offers: twice at least ("Once" has its own button), and as many as GIF's loop field holds.
    static constexpr int kLeastTimes = 2;
    static constexpr int kMostTimes = 65535;
    // Percent sizes Size offers: the canvas's, and smaller for a lighter file.
    static constexpr int kFullScale = 100;
    static constexpr int kScales[] = {kFullScale, 75, 50};
    // The rate offered besides the animation's: 12 fps, animation "on twos" at 24, the usual lighter GIF.
    static constexpr double kLighterFps = 12.0;
    // The highest rate Custom takes, fps: GIF delays are counted in 1/100 s, and browsers slow a delay under 2/100 s to 1/10 s, so
    // above 50 fps pictures would show slower, not faster.
    static constexpr double kMostFps = 50.0;

    bool playRange = false;  // only the play range, else the whole animation
    double fps = 12.0;       // the GIF's rate: the animation's beats sampled at it, the length kept
    int scale = kFullScale;  // percent of the canvas
    GifLoop loop = GifLoop::Forever;
    int times = kLeastTimes;
    bool dither = true;
    bool transparent = false;  // where the canvas is clear the GIF is too (pixels at least half clear), else on its paper
};

// A GIF picture: the beat whose picture it shows, and how long, in the GIF's 1/100 s.
struct GifPicture {
    int beat = 0;
    int hundredths = 0;
};
struct GifExportPlan {
    QSize size;
    std::vector<GifPicture> pictures;  // a run of beats showing the same frames is one picture, held longer
    int beats = 0;                     // the animation's beats exported
    double seconds = 0.0;
    Animation animation;  // what the beats show, for telling a picture that comes back from a new one (BeatLooks)
};
// The pictures of `animation`'s beats (all, or its play range) sampled at `settings.fps`: tick k of the GIF shows the beat
// playing at k / fps s, the last tick ending with the beats. Each picture's length in 1/100 s is its rounded end less its rounded
// start, so the delays add up to the length.
GifExportPlan planGifExport(const Animation& animation, const QSize& canvas, const GifExportSettings& settings);
// About how many bytes the GIF takes: the first picture's pixels and each later one's at a fitted share of a byte (the .cpp's
// kFirstPictureBytesPerPixel says how it was fitted), more for a transparent one. Rough: what changes between pictures decides.
double estimateGifBytes(const GifExportPlan& plan, const GifExportSettings& settings);
// The NETSCAPE loop count FFmpeg is told (its -loop): 0 forever, -1 none, n repeats after the first play.
int gifLoopArgument(const GifExportSettings& settings);

// The steps exportGif counts after its pictures: FFmpeg's palette, then its GIF.
inline constexpr int kGifFfmpegSteps = 2;
// Blocking: run it on a worker thread. `picture` gives a beat's picture at the canvas's size, premultiplied: on the paper, or
// over clear for a transparent GIF; it is asked for once for all the beats that look alike, wherever they come. `workFolder`
// holds the PNG files and the palette while it runs. `progress` counts each of the plan's pictures, written or used again, then
// FFmpeg's palette and its GIF as one step each.
AnimationExportResult exportGif(const FfmpegTools& tools, const GifExportPlan& plan, const GifExportSettings& settings,
                                const QString& output, const QString& workFolder, const std::function<QImage(int beat)>& picture,
                                const VideoProgress& progress);

}
