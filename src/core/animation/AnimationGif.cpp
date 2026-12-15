#include "core/animation/AnimationGif.h"

#include "core/io/FileError.h"
#include "core/io/FileLimits.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QImageWriter>
#include <QProcess>

#include <algorithm>
#include <cmath>
#include <numeric>

namespace doodlebold {

namespace {

const QByteArray kGifFormat = QByteArrayLiteral("gif");
constexpr double kMsPerSecond = 1000.0;
constexpr int kMsPerHundredth = 10;  // a GIF delay's unit
// fps: a GIF's rate read from its delays this near a whole rate is taken as it. A few delays rounded to hundredths can't say a
// rate closer: five pictures of a 24 fps GIF (40, 40, 50, 40, 40 ms) read as 23.8.
constexpr double kWholeRateWithinFps = 0.25;
// GIF delays are counted in 1/100 s: the time base the exported pictures' lengths are worked out in.
constexpr int kHundredthsPerSecond = 100;
// A tick of the GIF whose beat is worked out landing on a beat's start by arithmetic (24 fps sampled at 12) can come out a hair
// under it in floating point; this much is added so it isn't put a beat early. A beat lasts at least 1/60 s, far above it.
constexpr double kBeatSlack = 1e-9;

// The rough size of a GIF (Export GIF's "About …"), in bytes per pixel of the exported size. FFmpeg writes the first picture whole and
// each later one as only the part that changed, so the two are counted apart. Fitted to 480 × 360 drawn animations, 24 pictures at
// 12 fps exported by exportGif: a first picture of flat colours took 0.02 B/px and one with gradients 0.07 (a photograph 0.8); each
// later picture 0.012 to 0.034. The figures between them put those animations within 0.6 and 1.4 times their real size; an
// animation that changes little runs under (a ball gone off the canvas: a third), a photograph well over. Dither changed drawn
// pictures' size by under a tenth, so it isn't counted.
constexpr double kFirstPictureBytesPerPixel = 0.05;
constexpr double kLaterPictureBytesPerPixel = 0.02;
// A transparent GIF's pictures are written whole (gifArguments: no cropping), and took 1.2 to 1.5 times as much.
constexpr double kTransparentSizeFactor = 1.3;

// FFmpeg's paletteuse: a pixel at least this opaque (0 … 255) is solid in a transparent GIF, below it clear. Half: its default.
constexpr int kAlphaThreshold = 128;
// ms: how often a running FFmpeg is looked at for Cancel.
constexpr int kCancelPollMs = 50;
// ms: the longest FFmpeg's palette or its GIF may take, as Export Video's encoder finishing (FrameEncoder's).
constexpr int kFfmpegTimeoutMs = 30 * 60 * 1000;
// ms: how long a cancelled FFmpeg is given to end after it is killed.
constexpr int kKillWaitMs = 2000;

// Digits of the written pictures' numbers: 99,999 pictures, past the most frames a canvas holds (file_limits::kMaxLayers).
constexpr int kPictureNameDigits = 5;

QString pictureName(int i) {
    return QStringLiteral("p%1.png").arg(i, kPictureNameDigits, 10, QLatin1Char('0'));
}

QString lastLines(const QByteArray& err) {
    const QStringList lines = QString::fromUtf8(err).trimmed().split(QLatin1Char('\n'));
    return lines.mid(std::max<qsizetype>(0, lines.size() - 3)).join(QLatin1Char('\n'));
}

enum class Ran {
    Done,
    Failed,
    Cancelled
};

// FFmpeg to its end, looked at every kCancelPollMs; `keepGoing` false kills it.
Ran runFfmpeg(const FfmpegTools& tools, const QStringList& arguments, const std::function<bool()>& keepGoing, QString& error) {
    QProcess process;
    process.setProgram(tools.ffmpeg);
    process.setArguments(arguments);
    process.setStandardOutputFile(QProcess::nullDevice());
    process.start(QIODevice::ReadOnly);
    if (!process.waitForStarted(FfmpegLocator::kTimeoutMs)) {
        error = QCoreApplication::translate("AnimationGif", "FFmpeg could not be started.");
        return Ran::Failed;
    }
    for (int waited = 0; !process.waitForFinished(kCancelPollMs); waited += kCancelPollMs) {
        if (!keepGoing() || waited >= kFfmpegTimeoutMs) {
            process.kill();
            process.waitForFinished(kKillWaitMs);
            if (waited >= kFfmpegTimeoutMs) {
                error = QCoreApplication::translate("AnimationGif", "FFmpeg did not finish.");
                return Ran::Failed;
            }
            return Ran::Cancelled;
        }
    }
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        error = lastLines(process.readAllStandardError());
        return Ran::Failed;
    }
    return Ran::Done;
}

// The concat list FFmpeg reads the pictures through, each lasting its 1/100 s. Each file is read at 100 pictures a second, so
// its start isn't rounded to the image reader's own 1/25 s.
QString concatList(const GifExportPlan& plan) {
    QString list = QStringLiteral("ffconcat version 1.0\n");
    for (std::size_t i = 0; i < plan.pictures.size(); ++i)
        list += QStringLiteral("file '%1'\noption framerate %2\nduration %3\n")
                    .arg(pictureName(static_cast<int>(i)))
                    .arg(kHundredthsPerSecond)
                    .arg(QString::number(double(plan.pictures[i].hundredths) / kHundredthsPerSecond, 'f', 2));
    return list;
}

// The concat list as FFmpeg's input. Its "option" lines are refused in the demuxer's safe mode, so it is off: the list is the
// program's own, naming only the numbered files beside it.
QStringList listInput(const QString& list) {
    return {QStringLiteral("-f"), QStringLiteral("concat"), QStringLiteral("-safe"), QStringLiteral("0"), QStringLiteral("-i"), mediaUrl(list)};
}

QStringList paletteArguments(const QString& list, const QString& palette, bool transparent) {
    return QStringList{QStringLiteral("-hide_banner"), QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-y")} + listInput(list) +
           QStringList{QStringLiteral("-vf"),
                       QStringLiteral("palettegen=reserve_transparent=%1:stats_mode=full").arg(transparent ? 1 : 0), mediaUrl(palette)};
}

QStringList gifArguments(const QString& list, const QString& palette, const GifExportPlan& plan, const GifExportSettings& settings,
                         const QString& output) {
    QStringList args = QStringList{QStringLiteral("-hide_banner"), QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-y")} +
                       listInput(list);
    args << QStringLiteral("-i") << mediaUrl(palette) << QStringLiteral("-lavfi")
         << QStringLiteral("[0:v][1:v]paletteuse=dither=%1:alpha_threshold=%2")
                .arg(settings.dither ? QStringLiteral("sierra2_4a") : QStringLiteral("none"))
                .arg(kAlphaThreshold);
    // FFmpeg 8.1 crops a transparent picture to what it draws and loses a pixel at the picture's edge doing it; whole pictures
    // come out right. An opaque GIF's cropping is right and keeps it smaller.
    if (settings.transparent)
        args << QStringLiteral("-gifflags") << QStringLiteral("-offsetting");
    args << QStringLiteral("-loop") << QString::number(gifLoopArgument(settings)) << QStringLiteral("-final_delay")
         << QString::number(plan.pictures.empty() ? 0 : plan.pictures.back().hundredths) << QStringLiteral("-f") << QStringLiteral("gif")
         << mediaUrl(output);
    return args;
}

}

namespace {

// The GIF's logical screen, the whole picture every one is composed into: from its header, as the GIF89a description lays it out
// (the signature, then width and height, two little-endian bytes each). Qt's reader says the first picture's size, which can be a
// part of it.
constexpr qint64 kScreenSizeAt = 6;
constexpr qint64 kHeaderBytes = 10;

QSize logicalScreen(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    const QByteArray header = file.read(kHeaderBytes);
    if (header.size() < kHeaderBytes)
        return {};
    const auto u16 = [&](qint64 at) { return int(quint8(header[at])) | int(quint8(header[at + 1])) << 8; };
    return QSize(u16(kScreenSizeAt), u16(kScreenSizeAt + 2));
}

}

int GifInfo::totalMs() const {
    return std::accumulate(delaysMs.begin(), delaysMs.end(), 0);
}

int gifPictureCount(const QString& path) {
    QImageReader reader(path);
    reader.setDecideFormatFromContent(true);
    return reader.format() == kGifFormat ? std::max(0, reader.imageCount()) : 0;
}

Result<GifInfo, QString> readGifInfo(const QString& path) {
    using R = Result<GifInfo, QString>;
    QImageReader reader(path);
    reader.setDecideFormatFromContent(true);
    if (reader.format() != kGifFormat)
        return R::failure(QCoreApplication::translate("AnimationGif", "It isn't a GIF."));
    GifInfo info;
    info.size = logicalScreen(path);
    // Refused as a picture beyond the canvas limit is, before a picture is decoded. Not offered scaled down, as a still one is:
    // every frame would be scaled.
    if (info.size.width() > kMaxCanvasSide || info.size.height() > kMaxCanvasSide)
        return R::failure(FileError::canvasTooLarge(info.size, false).describe());
    info.loopCount = reader.loopCount();
    for (QImage picture = reader.read(); !picture.isNull(); picture = reader.read())
        info.delaysMs.push_back(reader.nextImageDelay());
    if (info.delaysMs.empty() || info.size.isEmpty())
        return R::failure(QCoreApplication::translate("AnimationGif", "Its pictures couldn't be read."));
    return info;
}

double gifFrameRate(const GifInfo& info) {
    const int shortest = info.delaysMs.empty() ? 0 : *std::ranges::min_element(info.delaysMs);
    if (shortest <= 0)
        return Animation::kMaxFps;
    // A rate whose beat isn't whole hundredths comes as two delays a hundredth apart (8 fps: 120 and 130 ms; 24: 40 and 50): its
    // beat is their mean. The last picture's delay is left out where there are others: a writer may set it apart (FFmpeg does).
    // Only then: a GIF whose delays are all one length (90 ms) keeps the rate they make (11.1 fps).
    const std::size_t counted = info.delaysMs.size() > 1 ? info.delaysMs.size() - 1 : info.delaysMs.size();
    double sum = 0.0;
    int shortOnes = 0;
    bool alternates = false;
    for (std::size_t i = 0; i < counted; ++i)
        if (const int d = info.delaysMs[i]; d == shortest || d == shortest + kMsPerHundredth) {
            sum += d;
            ++shortOnes;
            alternates = alternates || d != shortest;
        }
    if (!alternates)
        return std::clamp(kMsPerSecond / shortest, Animation::kMinFps, Animation::kMaxFps);
    double fps = kMsPerSecond / (sum / shortOnes);
    if (std::abs(fps - std::round(fps)) < kWholeRateWithinFps)
        fps = std::round(fps);
    return std::clamp(fps, Animation::kMinFps, Animation::kMaxFps);
}

std::vector<int> gifHolds(const GifInfo& info, GifTiming timing, double fps) {
    std::vector<int> holds;
    if (timing == GifTiming::OneFrameEach) {
        holds.assign(info.delaysMs.size(), 1);
        return holds;
    }
    double elapsedMs = 0.0;
    int endBeat = 0;
    for (const int delay : info.delaysMs) {
        elapsedMs += delay;
        const int end = std::max(endBeat + 1, static_cast<int>(std::lround(elapsedMs * fps / kMsPerSecond)));
        holds.push_back(std::min(end - endBeat, AnimationFrame::kMaxHold));
        endBeat = end;
    }
    return holds;
}

EditResult<DocumentContent> gifContent(const QString& path, const GifInfo& info, const GifOpenChoice& choice,
                                       const animation_ops::FrameProgress& progress) {
    using R = EditResult<DocumentContent>;
    DocumentContent content;
    content.state.layers = LayerStack(info.size);
    QImageReader reader(path);
    reader.setDecideFormatFromContent(true);
    // The pictures are asked for in order, one at a time: each read as its frame is made. One the reader fails on leaves its
    // frame empty.
    const auto picture = [&reader](int) { return reader.read(); };
    const double fps = std::clamp(choice.fps, Animation::kMinFps, Animation::kMaxFps);
    const QFileInfo file(path);
    const EditResult<> made = animation_ops::picturesAsOnlyTrack(content.state, file.completeBaseName(), file.fileName(),
                                                                 gifHolds(info, choice.timing, fps), picture, progress);
    if (!made)
        return R::failure(made.error());
    Animation& a = content.state.animation;
    a.fps = fps;
    a.loop = choice.loop;
    a.view.timelineShown = true;
    return content;
}

GifExportPlan planGifExport(const Animation& animation, const QSize& canvas, const GifExportSettings& settings) {
    GifExportPlan plan;
    plan.size = QSize(std::max(1, static_cast<int>(std::lround(canvas.width() * settings.scale / double(GifExportSettings::kFullScale)))),
                      std::max(1, static_cast<int>(std::lround(canvas.height() * settings.scale / double(GifExportSettings::kFullScale)))));
    const int first = settings.playRange ? animation.playFirst() : 0;
    const int last = settings.playRange ? animation.playLast() : std::max(0, animation.totalBeats() - 1);
    plan.beats = last - first + 1;
    plan.seconds = plan.beats / animation.fps;
    // The first beat of each run showing the same frames: a run's beats share one picture.
    const std::vector<int> shown = planAnimationExport(animation, canvas).beats;
    const double fps = std::clamp(settings.fps, Animation::kMinFps, GifExportSettings::kMostFps);
    // The last tick may be cut short, ending where the beats end, so the GIF lasts as long as they do.
    const int ticks = std::max(1, static_cast<int>(std::ceil(plan.seconds * fps - kBeatSlack)));
    const auto hundredthsAt = [&](int tick) {
        return static_cast<int>(std::lround(std::min(tick / fps, plan.seconds) * kHundredthsPerSecond));
    };
    for (int k = 0; k < ticks; ++k) {
        const int beat = first + std::min(plan.beats - 1, static_cast<int>(std::floor(k * animation.fps / fps + kBeatSlack)));
        const int picture = beat < static_cast<int>(shown.size()) ? shown[static_cast<std::size_t>(beat)] : beat;
        const int length = hundredthsAt(k + 1) - hundredthsAt(k);
        if (length == 0)
            continue;  // a last tick cut to under half a hundredth: no picture of no length (a GIF shows a 0 delay as 1/10 s)
        if (!plan.pictures.empty() && plan.pictures.back().beat == picture)
            plan.pictures.back().hundredths += length;
        else
            plan.pictures.push_back({picture, length});
    }
    return plan;
}

double estimateGifBytes(const GifExportPlan& plan, const GifExportSettings& settings) {
    const double pixels = double(plan.size.width()) * plan.size.height();
    const double later = double(std::max<std::size_t>(plan.pictures.size(), 1) - 1);
    const double bytes = pixels * (kFirstPictureBytesPerPixel + later * kLaterPictureBytesPerPixel);
    return settings.transparent ? bytes * kTransparentSizeFactor : bytes;
}

int gifLoopArgument(const GifExportSettings& settings) {
    switch (settings.loop) {
    case GifLoop::Forever: return 0;
    case GifLoop::Once: return -1;
    case GifLoop::Times: break;
    }
    return std::clamp(settings.times, GifExportSettings::kLeastTimes, GifExportSettings::kMostTimes) - 1;
}

AnimationExportResult exportGif(const FfmpegTools& tools, const GifExportPlan& plan, const GifExportSettings& settings,
                                const QString& output, const QString& workFolder, const std::function<QImage(int beat)>& picture,
                                const VideoProgress& progress) {
    AnimationExportResult result;
    const QDir dir(workFolder);
    const int pictures = static_cast<int>(plan.pictures.size());
    const int total = pictures + kGifFfmpegSteps;
    const auto keepGoing = [&](int done) { return !progress || progress(done, total); };
    for (int i = 0; i < pictures; ++i) {
        QImage image = picture(plan.pictures[static_cast<std::size_t>(i)].beat);
        if (image.size() != plan.size)
            image = image.scaled(plan.size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        // Qt's default compression: on a 1920 × 1080 drawing, lighter compression saved only a third of its 40 ms and wrote 20
        // times the bytes.
        QImageWriter writer(dir.filePath(pictureName(i)), "png");
        if (!writer.write(image.convertToFormat(QImage::Format_RGBA8888))) {
            result.error = writer.errorString();
            return result;
        }
        if (!keepGoing(i + 1)) {
            result.cancelled = true;
            return result;
        }
    }
    const QString list = dir.filePath(QStringLiteral("pictures.ffconcat"));
    const QString palette = dir.filePath(QStringLiteral("palette.png"));
    QFile listFile(list);
    if (!listFile.open(QIODevice::WriteOnly) || listFile.write(concatList(plan).toUtf8()) < 0) {
        result.error = listFile.errorString();
        return result;
    }
    listFile.close();
    const auto run = [&](const QStringList& arguments, int step) {
        const Ran ran = runFfmpeg(tools, arguments, [&] { return keepGoing(pictures + step - 1); }, result.error);
        result.cancelled = ran == Ran::Cancelled;
        return ran == Ran::Done;
    };
    if (!run(paletteArguments(list, palette, settings.transparent), 1))
        return result;
    if (!run(gifArguments(list, palette, plan, settings, output), 2)) {
        QFile::remove(output);
        return result;
    }
    keepGoing(total);
    result.ok = true;
    return result;
}

}
