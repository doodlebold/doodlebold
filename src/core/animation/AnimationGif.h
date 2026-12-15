#pragma once

#include "core/animation/Animation.h"
#include "core/animation/AnimationOps.h"
#include "core/animation/AnimationVideo.h"
#include "core/document/DocumentContent.h"
#include "core/document/EditError.h"
#include "core/ffmpeg/Ffmpeg.h"
#include "core/util/Result.h"

#include <QImage>
#include <QSize>
#include <QString>

#include <functional>
#include <vector>

namespace doodlebold {

// ---- Opening a GIF (Open GIF): read with Qt's GIF reader, each picture composed by it into a whole one.

// What Open GIF tells before its pictures become frames.
struct GifInfo {
    QSize size;
    std::vector<int> delaysMs;  // each picture's, as Qt reads them (0 and 1/100 s read as 100 ms, as browsers show them)
    int loopCount = 0;          // QImageReader::loopCount: -1 forever, 0 played once, n repeated n times more

    int pictureCount() const { return static_cast<int>(delaysMs.size()); }
    int totalMs() const;
    bool loops() const { return loopCount != 0; }
};

// How many pictures the file at `path` has if it is a GIF (by its content, not its name), else 0. Reads no picture.
int gifPictureCount(const QString& path);
// Every picture read once, for its delay: what the dialog shows.
Result<GifInfo, QString> readGifInfo(const QString& path);

enum class GifTiming {
    OwnDelays,     // the GIF's own: each picture held for as many beats as its delay lasts
    OneFrameEach,  // every picture one beat
};
// The GIF's own rate: a beat as long as its shortest delay, within the timeline's rates. Where delays one hundredth longer than the
// shortest come too, they count as the same beat (a rate whose beat isn't whole hundredths alternates them): the beat is their
// mean, and a rate within a quarter of a whole one is taken as it.
double gifFrameRate(const GifInfo& info);
// Each picture's hold in beats at `fps`. With the GIF's own timing a picture ends at the beat nearest its end in the GIF, so the
// holds' rounding never adds up along the animation; at least one beat each, at most a hand-set hold's longest.
std::vector<int> gifHolds(const GifInfo& info, GifTiming timing, double fps);

struct GifOpenChoice {
    GifTiming timing = GifTiming::OwnDelays;
    double fps = 12.0;
    bool loop = true;
};
// The canvas a GIF opens as: its size, one track named after the file, a frame for each picture holding it as its one raster
// layer, at `choice`'s rate and loop, the timeline shown. Each picture is read as its frame is made, never all at once. Cancelled
// if `progress` says stop; TooManyLayers past the file's layer limit.
EditResult<DocumentContent> gifContent(const QString& path, const GifInfo& info, const GifOpenChoice& choice,
                                       const animation_ops::FrameProgress& progress = {});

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
};
// The pictures of `animation`'s beats (all, or its play range) sampled at `settings.fps`: tick k of the GIF shows the beat playing at
// k / fps s, the last tick ending with the beats. Each picture's length in 1/100 s is its rounded end less its rounded start, so
// the delays add up to the length.
GifExportPlan planGifExport(const Animation& animation, const QSize& canvas, const GifExportSettings& settings);
// About how many bytes the GIF takes: the first picture's pixels and each later one's at a fitted share of a byte (the .cpp's
// kFirstPictureBytesPerPixel says how it was fitted), more for a transparent one. Rough: what changes between pictures decides.
double estimateGifBytes(const GifExportPlan& plan, const GifExportSettings& settings);
// The NETSCAPE loop count FFmpeg is told (its -loop): 0 forever, -1 none, n repeats after the first play.
int gifLoopArgument(const GifExportSettings& settings);

// The steps exportGif counts after its pictures: FFmpeg's palette, then its GIF.
inline constexpr int kGifFfmpegSteps = 2;
// Blocking: run it on a worker thread. `picture` gives a beat's picture at the canvas's size, premultiplied: on the paper, or over
// clear for a transparent GIF. `workFolder` holds the PNG files and the palette while it runs. `progress` counts each picture
// written, then FFmpeg's palette and its GIF as one step each.
AnimationExportResult exportGif(const FfmpegTools& tools, const GifExportPlan& plan, const GifExportSettings& settings,
                                const QString& output, const QString& workFolder, const std::function<QImage(int beat)>& picture,
                                const VideoProgress& progress);

}
